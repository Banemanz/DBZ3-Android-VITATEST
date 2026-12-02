#include "vita_recomp/gpu_ring.hpp"
#include "vita_recomp/render_core.hpp"
#include "vita_recomp/pm4_ingest.hpp"
#include <algorithm>
#include <stdexcept>
#include <cstdio>
#include <cstring>

namespace vita_recomp {
namespace {
constexpr uint32_t scratch_mask=0x01dc,scratch_addr=0x01dd,scratch_first=0x0578,scratch_last=0x057f;
constexpr uint32_t coher_size=0x0a2f,coher_base=0x0a30,coher_status=0x0a31;
uint32_t bswap(uint32_t v){return (v>>24)|((v>>8)&0xff00)|((v<<8)&0xff0000)|(v<<24);}
uint32_t gpu_swap(uint32_t v,uint32_t mode){
    switch(mode){case 1:return ((v&0x00ff00ff)<<8)|((v&0xff00ff00)>>8);
        case 2:return bswap(v);case 3:return v<<16|v>>16;default:return v;}
}
bool compare(uint32_t op,uint32_t value,uint32_t ref){
    switch(op){case 0:return false;case 1:return value<ref;case 2:return value<=ref;
        case 3:return value==ref;case 4:return value!=ref;case 5:return value>=ref;
        case 6:return value>ref;default:return true;}
}
// Validate the physical allocation identity separately from the guest span.
uint32_t physical_alias(const PhysicalArena& physical,uint32_t p,uint32_t bytes,uint32_t alignment){
    if(!bytes||(p&(alignment-1))||uint64_t(p)+bytes>0x20000000||physical.physical_address(0xa0000000+p)!=p)
        throw std::invalid_argument("GPU physical range");
    return 0xa0000000+p;
}
}
uint32_t GpuRing::mapped(uint32_t p,uint32_t bytes,bool writable,uint32_t alignment)const{
    const auto address=physical_alias(physical_,p,bytes,alignment);
    if(writable)(void)memory_.raw_write(address,bytes,alignment);
    else (void)memory_.raw_read(address,bytes,alignment);
    return address;
}
bool GpuRing::valid_scaler(const Scaler& s)noexcept{
    const auto lo=[](uint32_t v){return v&0xffffu;};
    const auto hi=[](uint32_t v){return v>>16;};
    if(!render::bounded_surface(lo(s.front_wh),hi(s.front_wh))||
       !render::bounded_surface(lo(s.source_wh),hi(s.source_wh))||
       !render::bounded_surface(lo(s.output_wh),hi(s.output_wh)))return false;
    return lo(s.source_xy)+lo(s.source_wh)<=lo(s.front_wh)&&
           hi(s.source_xy)+hi(s.source_wh)<=hi(s.front_wh)&&
           lo(s.output_xy)+lo(s.output_wh)<=2048&&hi(s.output_xy)+hi(s.output_wh)<=2048;
}
std::array<uint32_t,64> GpuRing::swap_commands(std::array<uint32_t,6> f,uint32_t guest_base,
                                                       uint32_t format,uint32_t colorspace,uint32_t w,uint32_t h)const{
    if(!active()||format!=6||colorspace||!render::bounded_surface(w,h)||
       (f[0]&3)!=2||(f[1]&63)!=format||(f[1]&0xfffff000u)!=guest_base||
       (f[2]&8191)+1!=w||((f[2]>>13)&8191)+1!=h||((f[5]>>9)&3)!=1)
        throw std::invalid_argument("unsupported swap frontbuffer descriptor");
    uint32_t p=physical_.physical_address(guest_base);
    if(p==UINT32_MAX||!p||(p&4095))throw std::invalid_argument("invalid swap physical address");
    // The swap builder checks residency, not pixel contents. A deferred
    // frontbuffer is already represented by its verified A/C/E mappings.
    // Reading a single word here would eagerly project the entire image.
    // PhysicalArena checks allocation identity; the sink validates the
    // complete fetch/extent when the ordered swap packet executes.
    if(!memory_.mapped_readable(0xa0000000u+p,4))throw Fault(FaultCode::unmapped,0xa0000000u+p,4);
    f[1]=(f[1]&4095)|p;
    std::array<uint32_t,64> out;out.fill(0x80000000);
    out[0]=(5u<<16)|0x4800;
    std::copy(f.begin(),f.end(),out.begin()+1);
    out[7]=0xc0036400;out[8]=swap_signature;out[9]=p;out[10]=w;out[11]=h;
    return out;
}
void GpuRing::set_display_clock(std::function<uint64_t()> clock){
    display_clock_=std::move(clock);
    display_epoch_=display_clock_?display_clock_():0;
    timed_vblank_=false;vblank_counter_=0;
}
void GpuRing::refresh_display_clock(){
    if(!display_clock_)return;
    const uint64_t now=display_clock_();
    const uint64_t elapsed=now>=display_epoch_?now-display_epoch_:0;
    // A 60 Hz virtual display, separate from guest ISR delivery. Polling
    // remains observable even with IRQs masked or no registered callback.
    // The 1.5ms blank window is a compatibility timing approximation.
    constexpr uint64_t period=16667,blank=1500;
    vblank_counter_=uint32_t(elapsed/period);
    timed_vblank_=elapsed>=period&&elapsed%period<blank;
}
void GpuRing::shutdown(){
    if(pending()||(sink_&&!sink_->complete()))throw std::runtime_error("GPU shutdown with pending work");
    memory_.flush_deferred_physical();
    if(installed_){memory_.set_mmio({});installed_=false;}
    vblank_=timed_vblank_=false;vblank_counter_=0;wait_status_={};scaler_={};regs_.reset();indirect_.clear();me_init_.clear();shaders_={};shader_cache_={};
    address_=capacity_=read_=write_=writeback_=frequency_=since_writeback_=0;
    bin_mask_=bin_select_=0xffffffffull;
}
void GpuRing::initialize(uint32_t physical,uint32_t log2){
    if(log2<3||log2>17)throw std::invalid_argument("GPU ring size");
    uint32_t bytes=1u<<(log2+3);
    uint32_t address=mapped(physical,bytes,false);
    if(pending()||(sink_&&!sink_->complete()))throw std::runtime_error("GPU ring reinitialize with pending work");
    auto regs=std::make_unique<Registers>();
    auto init=[&](uint32_t i,uint32_t v){regs->value[i]=v;regs->valid[i]=true;};
    // The host CP does not execute Xenos microcode, so its hardware PC is zero.
    init(0x044b,0);
    // Virtual power-management registers are shadow-only: RMWs never alter
    // Vita clocks. The native backend does not expose Xenos power state.
    init(0x2293,0); // visibility query reset (disabled)
    init(0x0080,0);init(0x0081,0);init(0x0082,0);init(0x0086,0);
    init(scratch_mask,0);init(scratch_addr,0);
    for(uint32_t i=scratch_first;i<=scratch_last;++i)init(i,0);
    init(coher_size,0);init(coher_base,0);init(coher_status,0);
    vblank_=timed_vblank_=false;vblank_counter_=0;wait_status_={};scaler_={};
    display_epoch_=display_clock_?display_clock_():0;
    init(reg_base,physical);init(reg_control,log2);init(reg_read,0);init(reg_write,0);init(reg_readback,0);
    regs_=std::move(regs);address_=address;capacity_=bytes/4;read_=write_=writeback_=frequency_=since_writeback_=0;
    indirect_.clear();me_init_.clear();shaders_={};shader_cache_={};
    bin_mask_=bin_select_=0xffffffffull;
}
void GpuRing::enable_writeback(uint32_t physical,uint32_t block){
    if(!active()||block<2||block>19)throw std::invalid_argument("GPU read pointer writeback");
    if(physical){
        auto address=mapped(physical,4,true);
        if(address>=address_&&address<address_+capacity_*4)throw std::invalid_argument("GPU writeback overlaps ring");
        for(const auto& s:indirect_)if(address>=s.address&&uint64_t(address)<uint64_t(s.address)+s.words*4)
            throw std::invalid_argument("GPU writeback overlaps indirect buffer");
        memory_.store<uint32_t>(address,read_);
    }
    writeback_=physical;frequency_=1u<<(block-2);since_writeback_=0;store_register(reg_readback,physical);
}
void GpuRing::submit(uint32_t wptr){
    if(!active()||wptr>=capacity_)throw std::invalid_argument("GPU ring write pointer");
    uint32_t old=(write_+capacity_-read_)%capacity_;
    uint32_t add=(wptr+capacity_-write_)%capacity_;
    if(add>capacity_-1-old)throw std::invalid_argument("GPU ring producer overrun");
    write_=wptr;store_register(reg_write,wptr);
}
bool GpuRing::valid_shadow(uint32_t i){
    // Writes to ring control require the explicit transport APIs.
    return i<register_count&&!(i>=reg_base&&i<=0x1c7);
}
void GpuRing::store_register(uint32_t i,uint32_t v){regs_->value[i]=v;regs_->valid[i]=true;}
template<typename Index,typename Value>
GpuRing::State GpuRing::register_writes(uint32_t count,Index index,Value value){
    // Two passes: first validate all writes, including the scratch address
    // and mask if changed earlier in this packet. No partial mutation on a
    // blocked/invalid command. Scratch values act as ordered GPU fences.
    uint32_t mask=regs_->value[scratch_mask],base=regs_->value[scratch_addr];
    bool ordered=false;
    for(uint32_t i=0;i<count;++i){
        auto reg=index(i);
        if(!valid_shadow(reg))return State::unsupported;
        if(reg==scratch_mask)mask=value(i);
        else if(reg==scratch_addr)base=value(i);
        else if(reg>=scratch_first&&reg<=scratch_last&&(mask&(1u<<(reg-scratch_first)))){
            uint64_t addr=uint64_t(base)+4*(reg-scratch_first);
            if(addr>=0x20000000u||!base||(addr&3))return State::unsupported;
            auto dst=mapped(uint32_t(addr),4,true);
            if(!safe_write(dst,4))return State::unsupported;
            ordered=true;
        }
    }
    if(ordered&&(!sink_||!sink_->synchronize()))return sink_?State::blocked:State::unsupported;
    for(uint32_t i=0;i<count;++i){
        auto reg=index(i),v=value(i);
        if(reg==coher_status)v|=0x80000000u;
        store_register(reg,v);
        if(reg>=scratch_first&&reg<=scratch_last&&(regs_->value[scratch_mask]&(1u<<(reg-scratch_first)))){
            auto p=regs_->value[scratch_addr]+4*(reg-scratch_first);
            // GPU scratch writeback uses guest big endian, unlike the
            // explicit packet memory endian selector.
            memory_.store<uint32_t>(mapped(p,4,true),v);
        }
    }
    return State::idle;
}
GpuRing::State GpuRing::cohere(){
    if(!(regs_->value[coher_status]&0x80000000u))return State::idle;
    if(!sink_)return State::unsupported;
    // Pending draws own their input snapshots. Retirement is sufficient
    // for the CPU reference and GXM cache (content checked on every fetch).
    if(!sink_->coherence_event())return State::blocked;
    store_register(coher_status,0);
    return State::idle;
}
bool GpuRing::read_register(uint32_t i,uint32_t& v)const{
    if(!active()||i>=register_count)return false;
    // Expose either the timed hardware blank or a serialized guest ISR.
    // Native scanout dimensions define the viewport.
    if(i==0x1951){v=(vblank_||timed_vblank_)?1:0;return true;}
    if(i==0x194c){v=544;return true;} // virtual display scanline at vblank
    if(i==0x0f00){v=0x08100748;return true;} // virtual Xenos EDRAM profile
    if(i==0x0f01){v=0x0000200e;return true;}
    if(i==0x1961){v=(960u<<16)|544;return true;}
    if(!regs_->valid[i])return false;
    v=regs_->value[i];return true;
}
void GpuRing::copy_shader_registers(uint32_t first,uint32_t n,void* dst)const{
    const uint64_t end=uint64_t(first)+n;
    if(!dst||!((first>=0x4000&&end<=0x4800)||(first>=0x4900&&end<=0x4908)))
        throw std::invalid_argument("shader register snapshot range");
    if(!active())std::memset(dst,0,size_t(n)*4);
    else std::memcpy(dst,regs_->value.data()+first,size_t(n)*4);
}
bool GpuRing::read_cp_register(uint32_t i,uint32_t& v)const{
    if(!active()||i>=register_count)return false;
    if(read_register(i,v))return true;
    // ReXGlue RegisterFile is zero initialized, including unnamed slots.
    // A valid CP register address is not an unsupported read merely
    // because the guest has not written that register since reset.
    v=regs_->value[i];
    return true;
}
bool GpuRing::write_register(uint32_t i,uint32_t v){
    if(!active())return false;
    if(i==reg_write){submit(v);return true;}
    return register_writes(1,[&](uint32_t){return i;},[&](uint32_t){return v;})==State::idle;
}
uint32_t GpuRing::available()const{
    return indirect_.empty()?(write_+capacity_-read_)%capacity_:indirect_.back().words-indirect_.back().cursor;
}
uint32_t GpuRing::word(uint32_t i)const{
    if(i>=available())throw std::logic_error("GPU packet bounds");
    if(indirect_.empty())return memory_.load<uint32_t>(address_+((read_+i)%capacity_)*4);
    const auto& s=indirect_.back();return memory_.load<uint32_t>(s.address+(s.cursor+i)*4);
}
const uint8_t* GpuRing::physical_read(uint32_t p,uint32_t bytes)const{
    return memory_.raw_read(physical_alias(physical_,p,bytes,4),bytes,4);
}
uint8_t* GpuRing::physical_write(uint32_t p,uint32_t bytes)const{
    const auto a=physical_alias(physical_,p,bytes,4);
    auto* raw=memory_.raw_write(a,bytes,4);
    if(!safe_write(a,bytes))throw std::invalid_argument("GPU write overlaps command memory");
    return raw;
}
bool GpuRing::can_defer_physical_write(uint32_t p,uint32_t bytes)const{
    if(!bytes||p>=0x20000000u||uint64_t(p)+bytes>0x20000000u||
       physical_.physical_address(0xa0000000u+p)!=p||!safe_write(0xa0000000u+p,bytes))return false;
    return memory_.can_defer_physical(p,bytes);
}
bool GpuRing::defer_physical_write(uint32_t p,uint32_t bytes,uint64_t key,
        std::shared_ptr<const void> payload,GuestMemory::DeferredWriter writer)const{
    if(!bytes||p>=0x20000000u||uint64_t(p)+bytes>0x20000000u||
       physical_.physical_address(0xa0000000u+p)!=p||!safe_write(0xa0000000u+p,bytes))return false;
    return memory_.defer_physical(p,bytes,key,std::move(payload),writer);
}
bool GpuRing::register_range(uint32_t offset,uint32_t count,bool typed,uint32_t& first)const{
    if(!count)return false;
    if(typed){
        constexpr uint32_t bases[]={0x4000,0x4800,0x4900,0x4908,0x2000};
        constexpr uint32_t sizes[]={2048,192,8,32,2048};
        uint32_t type=(offset>>16)&255,index=offset&0x7ff;
        if(type>=5||(offset&0xff00f800u)||index>=sizes[type]||count>sizes[type]-index)return false;
        first=bases[type]+index;
    }else{
        if(offset>0x7fff||count>register_count-offset)return false;
        first=offset;
    }
    for(uint32_t i=0;i<count;++i)if(!valid_shadow(first+i))return false;
    return true;
}
bool GpuRing::safe_write(uint32_t dst,uint32_t bytes)const{
    auto overlaps=[&](uint32_t a,uint32_t n){return uint64_t(dst)<uint64_t(a)+n&&uint64_t(a)<uint64_t(dst)+bytes;};
    if(overlaps(address_,capacity_*4)||(writeback_&&overlaps(0xa0000000+writeback_,4)))return false;
    for(auto& s:indirect_)if(overlaps(s.address,s.words*4))return false;
    return true;
}
std::vector<uint32_t> GpuRing::indices(const DrawPacket& d)const{
    if(!d.count||d.count>65535||(d.index_bytes!=2&&d.index_bytes!=4)||d.endian>3)
        throw std::invalid_argument("GPU index descriptor");
    std::vector<uint32_t> out(d.count);
    const uint8_t* p=nullptr;
    if(d.source==0){
        // U16 streams in a mesh may begin at either halfword of a dword.
        // Only the legacy cross-dword endian modes require dword alignment
        // and padding. Ordinary BE U16 (8-in-16) reads exactly count*2 bytes.
        const bool cross_word=d.index_bytes==2&&d.endian>=2;
        const uint32_t size=cross_word?(d.count*2+3)&~3u:d.count*d.index_bytes;
        if(d.dma_words<d.count||uint64_t(d.dma_words)*d.index_bytes>0x20000000||
           (d.address&((cross_word?4u:d.index_bytes)-1)))
            throw std::invalid_argument("GPU index DMA range");
        // Cross-word modes round up even for odd U16 index counts; byte
        // exchange can read the adjacent halfword of the final dword.
        const uint32_t alignment=cross_word?4u:d.index_bytes;
        p=memory_.raw_read(physical_alias(physical_,d.address,size,alignment),size,alignment);
    }else if(d.source!=2)throw std::invalid_argument("GPU unsupported index source");
    // Xenos index offset wraps at 24 bits, then clamps to hardware bounds.
    uint32_t offset=0,lo=0,hi=0xffffff;
    (void)read_register(0x2102,offset);(void)read_register(0x2101,lo);(void)read_register(0x2100,hi);
    lo&=0xffffff;hi&=0xffffff;
    if(lo>hi)throw std::invalid_argument("GPU invalid index clamp");
    pm4_ingest::indices(p,out.data(),d.count,d.index_bytes,d.endian,offset,lo,hi);
    return out;
}
bool GpuRing::accept_draw(uint32_t op,uint32_t count){
    draw_error_="draw packet descriptor";
    uint32_t at=1;
    if(op==0x22){if(count<2||word(at++))return false;}
    if(at>count)return false;
    DrawPacket d{};d.initiator=word(at++);
    d.primitive=d.initiator&63;d.source=(d.initiator>>6)&3;
    d.index_bytes=(d.initiator&(1u<<11))?4:2;d.count=d.initiator>>16;
    if(!d.count||d.initiator&0xf700u||(d.source!=0&&d.source!=2))return false;
    if(d.source==0){
        if(count-at+1!=2)return false;
        d.address=word(at++);uint32_t dma=word(at++);
        if(dma&0x3f000000u)return false;
        d.dma_words=dma&0xffffff;d.endian=dma>>30;
        const bool cross_word=d.index_bytes==2&&d.endian>=2;
        if(d.dma_words<d.count||uint64_t(d.dma_words)*d.index_bytes>0x20000000||
           (d.address&((cross_word?4u:d.index_bytes)-1))){draw_error_="index DMA descriptor/alignment";return false;}
        (void)mapped(d.address,cross_word?(d.count*2+3)&~3u:d.count*d.index_bytes,false,cross_word?4u:d.index_bytes);
    }
    uint32_t mode=0;
    (void)read_register(0x2208,mode);
    if(at!=count+1||!sink_||(mode!=6&&(!shaders_[0]||(mode!=5&&mode!=0&&!shaders_[1]))))return false;
    draw_error_=nullptr;
    if(!sink_->draw(*this,d))return false;
    store_register(0x21fc,d.initiator);
    if(d.source==0){
        store_register(0x21fa,d.address);
        store_register(0x21fb,d.dma_words|(d.endian<<30));
    }
    return true;
}
void GpuRing::advance(uint32_t n){
    if(indirect_.empty()){
        read_=(read_+n)%capacity_;store_register(reg_read,read_);
        since_writeback_+=n;
    }else indirect_.back().cursor+=n;
}
void GpuRing::writeback(bool force){
    if(writeback_&&(force||since_writeback_>=frequency_)){
        memory_.store<uint32_t>(mapped(writeback_,4,true),read_);
        since_writeback_=0;
    }
}
std::string GpuRing::pending_packet()const{
    if(!pending())return "none";
    std::string info;char buf[32];
    const auto n=std::min(available(),9u);
    for(uint32_t i=0;i<n;++i){
        std::snprintf(buf,sizeof(buf),"%s%08x",i?" ":"",unsigned(word(i)));info+=buf;
    }
    // Only on an actual rejected draw, include the state at that cursor,
    // not later register writes in the command stream. This replaces
    // repeated speculative emulator builds with a useful minimal capture.
    if(draw_failed_){
        info+="\nGPU DRAW REJECT";
        if(draw_error_){info+=" ";info+=draw_error_;}
        else if(sink_&&*sink_->failure_detail()){info+=" ";info+=sink_->failure_detail();}
        info+="\nGPU STATE";
        constexpr uint32_t regs[]={0x2000,0x2001,0x2002,0x200e,0x200f,0x2080,0x2081,0x2082,
            0x2100,0x2101,0x2102,0x2104,0x210c,0x210d,0x210f,0x2110,0x2111,0x2112,0x2113,0x2114,
            0x2180,0x2200,0x2201,0x2202,0x2204,0x2205,0x2206,0x2208,0x2293,0x2302,0x2318,0x2319,
            0x231a,0x231b,0x231d,0x231e,0x231f,0x4800,0x4801};
        for(auto reg:regs){
            uint32_t value;
            if(read_register(reg,value)){std::snprintf(buf,sizeof(buf)," %04x=%08x",unsigned(reg),unsigned(value));info+=buf;}
        }
        std::snprintf(buf,sizeof(buf)," vs=%u ps=%u",unsigned(shaders_[0]?shaders_[0]->size():0),unsigned(shaders_[1]?shaders_[1]->size():0));
        info+=buf;
        // Include every complete nonzero fetch group, including invalid
        // type and vertex overlaps. The decoder pinpoints the failing slot.
        for(unsigned slot=0;slot<32;++slot){
            uint32_t desc[6]{};
            bool complete=true;
            for(unsigned j=0;j<6;++j)complete&=read_register(0x4800+slot*6+j,desc[j]);
            if(!complete||std::all_of(desc,desc+6,[](uint32_t w){return !w;}))continue;
            std::snprintf(buf,sizeof(buf),"\nGPU TEX %u",slot);info+=buf;
            for(auto w:desc){std::snprintf(buf,sizeof(buf)," %08x",unsigned(w));info+=buf;}
        }
        // Compact live microcode needed to distinguish unsupported
        // instruction forms. Large shaders are represented by lengths.
        if(sink_&&std::string(sink_->failure_detail())=="shader specialization")
            for(unsigned stage=0;stage<2;++stage)if(shaders_[stage]&&shaders_[stage]->size()<=64){
                info+=stage?"\nGPU PS":"\nGPU VS";
                for(auto w:*shaders_[stage]){std::snprintf(buf,sizeof(buf)," %08x",unsigned(w));info+=buf;}
            }
    }
    return info;
}
GpuRing::Progress GpuRing::pump(uint32_t budget){
    if(!active())return {State::idle,0,0};
    wait_status_={};refresh_display_clock();
    if(!budget||budget>262144)throw std::invalid_argument("GPU pump budget");
    // Validate the entire registered primary/indirect span and writeback,
    // including physical backing lifetime, before the serialized pump.
    (void)mapped(address_-0xa0000000,capacity_*4,false);
    if(writeback_)(void)mapped(writeback_,4,true);
    for(const auto& s:indirect_)(void)mapped(s.address-0xa0000000,s.words*4,false);
    uint32_t consumed=0;
    while(true){
        // Parent indirect packet remains unacknowledged until child finishes.
        while(!indirect_.empty()&&!available()){indirect_.pop_back();advance(3);writeback(false);}
        if(!available()){writeback(true);wait_status_={};return {State::idle,consumed,0};}
        draw_failed_=false;
        auto header=word(0),type=header>>30;
        // ReXGlue/Xenia treat a literal zero header as one padding dword.
        // Do not consume the following command as a type-0 register value.
        uint32_t count=type==1?2:type==2||!header?0:((header>>16)&0x3fff)+1,total=count+1;
        if(total>available()){
            if(!indirect_.empty())throw std::invalid_argument("truncated GPU indirect packet");
            writeback(true);wait_status_={header,0,available(),total,0,0,State::incomplete};return {State::incomplete,consumed,header};
        }
        if(total>budget-consumed){writeback(true);wait_status_={header,0,consumed,total,0,budget,State::budget};return {State::budget,consumed,header};}
        // Bulk ingestion only for complete, validated packet payloads.
        // Do not keep guest pointers across callbacks or synchronization.
        auto copy_words=[&](uint32_t offset,uint32_t n,uint32_t* dst){
            if(uint64_t(offset)+n>total)throw std::logic_error("GPU packet copy bounds");
            if(!n)return;
            auto copy=[&](uint32_t base,uint32_t index,uint32_t count,uint32_t* out){
                const uint32_t at=base+index*4;
                // A prior callback may have changed the backing layout.
                // If no longer contiguous, preserve ordered scalar reads.
                const uint8_t* raw=nullptr;
                try{raw=memory_.raw_read(at,count*4,4);}
                catch(const Fault&){
                    for(uint32_t i=0;i<count;++i)out[i]=memory_.load<uint32_t>(at+i*4);
                    return;
                }
                pm4_ingest::be_words(raw,out,count);
            };
            if(!indirect_.empty()){
                const auto& stream=indirect_.back();
                copy(stream.address,stream.cursor+offset,n,dst);
            }else pm4_ingest::ring_words(capacity_,read_,offset,n,dst,[&](uint32_t i,uint32_t count,uint32_t* out){
                copy(address_,i,count,out);
            });
        };
        auto mark_bank=[&](uint32_t first,uint32_t n){
            for(uint32_t i=0;i<n;++i)regs_->valid[first+i]=true;
        };
        auto unsupported=[&]{writeback(false);wait_status_={header,0,0,0,0,0,State::unsupported};return Progress{State::unsupported,consumed,header};};
        auto blocked=[&]{writeback(true);wait_status_={header,0,0,0,0,0,State::blocked};return Progress{State::blocked,consumed,header};};
        if(!header){ /* zero padding */ }
        else if(type==0){
            uint32_t first=header&0x7fff;bool same=(header&0x8000)!=0;
            if(!same&&pm4_ingest::shader_bank(first,count)){
                copy_words(1,count,regs_->value.data()+first);mark_bank(first,count);
            }else{
                auto state=register_writes(count,[&](uint32_t i){return first+(same?0:i);},[&](uint32_t i){return word(i+1);});
                if(state==State::unsupported)return unsupported();
                if(state==State::blocked)return blocked();
            }
        }else if(type==1){
            uint32_t a=header&0x7ff,b=(header>>11)&0x7ff;
            auto state=register_writes(2,[&](uint32_t i){return i?b:a;},[&](uint32_t i){return word(i+1);});
            if(state==State::unsupported)return unsupported();
            if(state==State::blocked)return blocked();
        }else if(type==3){
            uint32_t op=(header>>8)&0x7f;
            // ReXGlue/Xenia bin predicates apply only to type 3 packets.
            // A false predicate retires the entire framed packet without
            // executing any of its side effects, even inside indirect lists.
            // The virtual XE_SWAP extension is never executed predicated.
            if((header&1)&&(!(bin_select_&bin_mask_)||op==0x64||op==0x65)){
                advance(total);consumed+=total;writeback(false);continue;
            }
            if(op==0x60||op==0x61||op==0x62||op==0x63){
                if(count!=1)return unsupported();
                auto& bits=op<0x62?bin_mask_:bin_select_;
                uint64_t value=word(1);
                if(op&1)bits=(bits&0xffffffffull)|(value<<32);
                else bits=(bits&0xffffffff00000000ull)|value;
            }else if(op==0x50||op==0x51){
                if(count!=2)return unsupported();
                auto& bits=op==0x50?bin_mask_:bin_select_;
                bits=(uint64_t(word(1))<<32)|word(2);
            }else if(op==0x5e){ // CONTEXT_UPDATE: zero is the supported context.
                if(count!=1||word(1)||!sink_)return unsupported();
                // The only supported context is zero. There is no native
                // context switch or guest-visible completion here: later
                // fence/resolve/swap packets still retire every prior draw.
            }else if(op==0x46){ // address-free EVENT_WRITE (no completion address)
                if(count!=1||!sink_)return unsupported();
                const auto event=word(1);
                // ReXGlue CommandProcessor::ExecutePacketType3_EVENT_WRITE
                // shadows initiator only for count==1. No memory result.
                // Do not treat query/timestamp/counter events likewise.
                switch(event){
                    case 0:case 1:case 5:case 6:case 9:case 15:case 22:break;
                    default:return unsupported();
                }
                if(!sink_->address_free_event(event)){return blocked();}
                store_register(0x21f9,event);
            }else if(op==0x10){ /* documented NOP payload */ }
            else if(op==0x3b){ // INVALIDATE_STATE: no hardware state pointers.
                // State-pointer invalidation has no GPU-visible pointer
                // cache in this implementation. Each draw owns immutable
                // register/shader/vertex/texture inputs; guest cache hits
                // revalidate content. No actual completion is published.
                // Scratch writebacks, memory events, WAIT_FOR_IDLE and
                // explicit resolve/present retain their ordered fences.
                if(count!=1||!sink_)return unsupported();
            }
            else if(op==0x48){ // ME_INIT: retain virtual CP configuration.
                if(!sink_)return unsupported();
                if(!sink_->synchronize()){return blocked();}
                std::vector<uint32_t> init(count);
                copy_words(1,count,init.data());
                me_init_=std::move(init);
            }
            else if(op==0x3f||op==0x37){
                if(count!=2||indirect_.size()>=8)return unsupported();
                uint32_t p=word(1),n=word(2);
                if(!n||n>65536)return unsupported();
                // Guest GPU-address aliases use the low 29 physical bits.
                if(p>=0xa0000000)p=physical_.physical_address(p);
                uint32_t address=mapped(p,n*4,false);
                auto overlaps=[](uint32_t a,uint32_t an,uint32_t b,uint32_t bn){
                    return uint64_t(a)<uint64_t(b)+bn&&uint64_t(b)<uint64_t(a)+an;
                };
                if(overlaps(address,n*4,address_,capacity_*4)||(writeback_&&overlaps(address,n*4,0xa0000000+writeback_,4)))return unsupported();
                for(auto& s:indirect_)if(overlaps(address,n*4,s.address,s.words*4))return unsupported();
                indirect_.push_back({address,n,0});consumed+=total;continue;
            }else if(op==0x2d||op==0x55||op==0x56||op==0x2f){
                uint32_t first=0,n=count-1;
                if(op==0x2f){
                    if(count!=3)return unsupported();
                    n=word(3)&0xfff;
                    if(!register_range(word(2),n,true,first))return unsupported();
                    auto p=mapped(word(1)&0x3fffffffu,n*4,false);
                    if(pm4_ingest::shader_bank(first,n)){
                        pm4_ingest::be_words(memory_.raw_read(p,n*4,4),regs_->value.data()+first,n);
                        mark_bank(first,n);
                    }else{
                        auto state=register_writes(n,[&](uint32_t i){return first+i;},[&](uint32_t i){return memory_.load<uint32_t>(p+i*4);});
                        if(state==State::unsupported)return unsupported();
                        if(state==State::blocked)return blocked();
                    }
                }else{
                    if(!register_range(word(1),n,op==0x2d,first))return unsupported();
                    if(pm4_ingest::shader_bank(first,n)){
                        copy_words(2,n,regs_->value.data()+first);mark_bank(first,n);
                    }else{
                        auto state=register_writes(n,[&](uint32_t i){return first+i;},[&](uint32_t i){return word(i+2);});
                        if(state==State::unsupported)return unsupported();
                        if(state==State::blocked)return blocked();
                    }
                }
            }else if(op==0x27||op==0x2b){
                if(count<2)return unsupported();
                uint32_t type=op==0x27?word(1)&3:word(1);
                uint32_t size=word(2);
                if(type>1||!size||size>4096||size%3)return unsupported();
                if((op==0x27&&count!=2)||(op==0x2b&&count!=size+2))return unsupported();
                auto* code=regs_->shader_scratch.data();
                if(op==0x27){
                    pm4_ingest::be_words(physical_read(word(1)&~3u,size*4),code,size);
                }else copy_words(3,size,code);
                auto same=[&](const Shader& shader){
                    return shader&&shader->size()==size&&std::equal(code,code+size,shader->begin());
                };
                if(!same(shaders_[type])){
                    auto& cache=shader_cache_[type];
                    auto it=std::find_if(cache.begin(),cache.end(),same);
                    if(it!=cache.end()){shaders_[type]=*it;cache.erase(it);}
                    else shaders_[type]=std::make_shared<const std::vector<uint32_t>>(code,code+size);
                    if(cache.size()>=32)cache.erase(cache.begin());
                    cache.push_back(shaders_[type]);
                }
            }else if(op==0x22||op==0x36){
                if(!accept_draw(op,count)){draw_failed_=true;return unsupported();}
            }else if(op==0x58){ // ordered shader/cache/fetch-complete memory event
                if(count!=3||!sink_)return unsupported();
                auto event=word(1)&0x7fffffffu;
                // Xenos VGT_EVENT_INITIATOR timestamp-capable events.
                // All represent preceding work completion on our serial
                // backend; retain the actual packet data / vblank counter.
                if(event!=2&&event!=3&&event!=4&&event!=20&&event!=27)return unsupported();
                uint32_t p=word(2),dst=mapped(p&~3u,4,true);
                if(!safe_write(dst,4))return unsupported();
                if(!sink_->synchronize()){return blocked();}
                refresh_display_clock();
                const uint32_t data=(word(1)&0x80000000u)?vblank_counter_:word(3);
                memory_.store<uint32_t>(dst,bswap(gpu_swap(data,p&3)));
                store_register(0x21f9,event);
            }else if(op==0x54){ // ordered GPU interrupt request
                if(count!=1||(word(1)&~63u)||!irq_||!sink_)return unsupported();
                if(!sink_->synchronize()||!irq_(word(1))){return blocked();}
            }else if(op==0x65){ // private ordered display scaler configuration
                if(count!=6||word(1)!=scaler_signature||!sink_)return unsupported();
                Scaler next{word(2),word(3),word(4),word(5),word(6)};
                if(!valid_scaler(next))return unsupported();
                if(!sink_->synchronize())return blocked();
                scaler_=next;
            }else if(op==0x64){ // ordered guest frontbuffer presentation (XE_SWAP)
                if(count!=4||word(1)!=swap_signature||!sink_||!word(2)||(word(2)&4095)||
                   !render::bounded_surface(word(3),word(4)))return unsupported();
                if(!sink_->prepare_present()){return blocked();}
                if(!sink_->present(*this,word(2),word(3),word(4)))return unsupported();
                ++presented_frames_;
            }else if(op==0x26){ // WAIT_FOR_IDLE
                if(count!=1||!sink_)return unsupported();
                if(!sink_->synchronize()){return blocked();}
            }else if(op==0x45){ // conditional write
                if(count!=6)return unsupported();
                uint32_t info=word(1),p=word(2),ref=word(3),mask=word(4),dst=word(5),v=0;
                if(info&~0x117u)return unsupported();
                if(info&16)v=gpu_swap(bswap(memory_.load<uint32_t>(mapped(p&~3u,4,false))),p&3);
                else if(!read_cp_register(p,v))return unsupported();
                if(compare(info&7,v&mask,ref)){
                    if(info&0x100u){
                        auto a=mapped(dst&~3u,4,true);
                        if(!safe_write(a,4))return unsupported();
                        if(sink_&&!sink_->synchronize())return blocked();
                        memory_.store<uint32_t>(a,bswap(gpu_swap(word(6),dst&3)));
                    }else{
                        auto state=register_writes(1,[&](uint32_t){return dst;},[&](uint32_t){return word(6);});
                        if(state==State::unsupported)return unsupported();
                        if(state==State::blocked)return blocked();
                    }
                }
            }else if(op==0x21){ // REG_RMW
                if(count!=3)return unsupported();
                uint32_t info=word(1),a=word(2),o=word(3),n=info&0x1fff,v=0;
                if(!valid_shadow(n)||!read_cp_register(n,v))return unsupported();
                if((info>>31)&&!read_cp_register(a&0x1fff,a))return unsupported();
                if((info&(1u<<30))&&!read_cp_register(o&0x1fff,o))return unsupported();
                auto state=register_writes(1,[&](uint32_t){return n;},[&](uint32_t){return (v&a)|o;});
                if(state==State::unsupported)return unsupported();
                if(state==State::blocked)return blocked();
            }else if(op==0x3c){ // WAIT_REG_MEM: scheduler yields rather than spinning
                if(count!=5)return unsupported();
                uint32_t info=word(1),p=word(2),ref=word(3),mask=word(4),v=0;
                if(info&~0x17u)return unsupported();
                if(p==0x1951&&!(info&16))refresh_display_clock();
                if(info&16)v=gpu_swap(bswap(memory_.load<uint32_t>(mapped(p&~3u,4,false))),p&3);
                else{
                    if(p==coher_status){
                        auto state=cohere();
                        if(state==State::unsupported)return unsupported();
                        if(state==State::blocked){
                            auto result=blocked();read_register(p,v);
                            wait_status_={header,p,v,ref,mask,info,State::blocked};return result;
                        }
                    }
                    if(!read_cp_register(p,v))return unsupported();
                }
                if(!compare(info&7,v&mask,ref)){
                    auto result=blocked();wait_status_={header,p,v,ref,mask,info,State::blocked};return result;
                }
            }else if(op==0x3e||op==0x3d){ // REG_TO_MEM / MEM_WRITE
                uint32_t p=0,n=0,v=0;
                if(op==0x3e){
                    if(count!=2||!read_cp_register(word(1),v))return unsupported();
                    p=word(2);n=1;
                }else{
                    if(count<2)return unsupported();
                    p=word(1);n=count-1;
                }
                uint32_t dst=mapped(p&~3u,n*4,true);
                // Do not let a packet overwrite its command stream or RPTR.
                if(!safe_write(dst,n*4))return unsupported();
                if(sink_&&!sink_->synchronize())return blocked();
                for(uint32_t i=0;i<n;++i){
                    uint32_t data=op==0x3e?v:word(i+2);
                    memory_.store<uint32_t>(dst+4*i,bswap(gpu_swap(data,p&3)));
                }
            }else return unsupported();
        }
        advance(total);consumed+=total;writeback(false);
    }
}
bool GpuRing::mm_read(void* p,uint32_t addr,unsigned size,uint64_t& value){
    if(size!=4||addr<mmio_base||addr>=mmio_base+0x10000||(addr&3))return false;
    auto& ring=*static_cast<GpuRing*>(p);
    const uint32_t index=(addr-mmio_base)/4;
    if(index==0x1951)ring.refresh_display_clock();
    uint32_t v=0;if(!ring.read_cp_register(index,v))return false;
    value=v;return true;
}
bool GpuRing::mm_write(void* p,uint32_t addr,unsigned size,uint64_t value){
    if(size!=4||addr<mmio_base||addr>=mmio_base+0x10000||(addr&3))return false;
    auto& ring=*static_cast<GpuRing*>(p);
    auto reg=(addr-mmio_base)/4;
    if(!ring.write_register(reg,uint32_t(value)))return false;
    if(reg==reg_write){
        auto r=ring.pump();if(r.state==State::unsupported)throw std::runtime_error("unsupported GPU packet "+ring.pending_packet());
    }
    return true;
}
void GpuRing::install_mmio(){
    if(!active())throw std::logic_error("GPU transport not initialized");
    memory_.set_mmio({this,mm_read,mm_write});installed_=true;
}
}
