#include "vita_recomp/kernel_abi.hpp"
#include <chrono>
#include <algorithm>
#include <limits>

namespace vita_recomp {
namespace {
constexpr uint32_t page=GuestMemory::page_size,gran=65536;
constexpr uint32_t invalid=0xc000000d,no_memory=0xc0000017,not_allocated=0xc00000a0;
constexpr uint32_t commit=0x1000,reserve=0x2000,decommit=0x4000,release=0x8000,top_down=0x100000;
uint64_t round_up(uint64_t n,uint32_t a){return (n+a-1)&~uint64_t(a-1);}
uint64_t filetime(){
    using namespace std::chrono;
    constexpr uint64_t epoch=116444736000000000ull;
    return epoch+duration_cast<duration<int64_t,std::ratio<1,10000000>>>(system_clock::now().time_since_epoch()).count();
}
void range(uint32_t a,uint64_t n){
    if(uint64_t(a)+n>GuestMemory::address_limit)throw Fault(FaultCode::range,a,size_t(n));
}
}
KernelAbi::Thread KernelAbi::bootstrap(const XexLayout& l,uint32_t stack_base,uint32_t state_base){
    if(thread_.pcr)throw std::logic_error("bootstrap thread already initialized");
    const uint32_t slots=l.tls_slots?l.tls_slots:1024;
    const uint32_t stack_size=l.stack_size?l.stack_size:256*1024;
    uint64_t tls_bytes=uint64_t(slots)*4+l.tls_data_size;
    if(slots>1024||tls_bytes>1024*1024||l.tls_raw_size>l.tls_data_size||
       (l.tls_raw_size&& !l.tls_raw_address)||stack_size<page||stack_size%page)
        throw std::runtime_error("unsupported guest bootstrap layout");
    const uint32_t state_bytes=uint32_t(round_up(page*2+tls_bytes,page));
    if(uint64_t(state_base)+state_bytes>UINT32_MAX)throw std::runtime_error("invalid guest thread state range");
    std::vector<bool> slot_state(slots,false);
    auto stack=allocate_guest_stack(memory_,stack_base,stack_size);
    if(!memory_.commit(state_base,state_bytes)){
        memory_.unmap(stack.base,stack.size);throw std::runtime_error("cannot map guest thread state");
    }
    Thread t{stack,state_base,state_base+page,state_base+page*2,
             state_base+page*2+l.tls_data_size,slots};
    try {
        if(l.tls_raw_size) {
            auto raw=memory_.raw_read(l.tls_raw_address,l.tls_raw_size);
            memory_.write(t.tls,raw,l.tls_raw_size);
        }
        auto w=[&](uint32_t a,uint32_t off,uint32_t v){memory_.store<uint32_t>(a+off,v);};
        auto b=[&](uint32_t a,uint32_t off,uint8_t v){memory_.store<uint8_t>(a+off,v);};
        const uint32_t p=t.pcr,k=t.kthread,high=stack.base+stack.size,prcb=p+0x100;
        w(p,0,t.tls);memory_.store<uint64_t>(p+0x30,p);
        w(p,0x70,high);w(p,0x74,stack.base);w(p,0x100,k);w(p,0x110,1);w(p,0x2a8,prcb);
        b(k,0,6);w(k,0x10,k+0x10);w(k,0x14,k+0x10);
        w(k,0x5c,high);w(k,0x60,stack.base);w(k,0x64,high-240);w(k,0x68,t.dynamic_tls);
        b(k,0x72,1);b(k,0x73,1);w(k,0x9c,0xfdffd7ff);
        w(k,0xc0,prcb);w(k,0xc4,prcb);w(k,0xd0,high);
        for(uint32_t off:{0x74u,0x7cu,0x144u,0x154u}){w(k,off,k+off);w(k,off+4,k+off);}
        memory_.store<uint64_t>(k+0x130,filetime());
        w(k,0x14c,1);w(k,0x150,l.image.entry);w(k,0x17c,1);
        objects_.set_bootstrap_thread(t.kthread);
    } catch(...){memory_.unmap(state_base,state_bytes);memory_.unmap(stack.base,stack.size);throw;}
    tls_used_.swap(slot_state);thread_=t;return t;
}

uint32_t KernelAbi::allocate(uint32_t bp,uint32_t sp,uint32_t flags,uint32_t protect,uint32_t debug){
    if(!bp||!sp||bp==sp||debug||!(flags&(reserve|commit))||(flags&~(reserve|commit|top_down))||
       (protect!=2&&protect!=4))return invalid;
    // Verify both in/out words are writable before changing mappings.
    memory_.raw_write(bp,4,4);memory_.raw_write(sp,4,4);
    uint32_t base=memory_.load<uint32_t>(bp),size=memory_.load<uint32_t>(sp);
    if(!size)return invalid;
    const uint64_t magnitude=(size&0x80000000u)?0x100000000ull-uint64_t(size):size;
    const bool fresh=!base||(flags&reserve);
    uint32_t start=base&~((flags&reserve)?gran-1:page-1);
    uint64_t bytes=round_up(magnitude+(base-start),base?page:gran);
    if(!bytes||bytes>UINT32_MAX||uint64_t(start)+bytes>UINT32_MAX)return invalid;
    uint32_t address=start;
    if(fresh){address=arena_.reserve(uint32_t(bytes),start,flags&top_down,protect);if(!address)return no_memory;}
    if(flags&commit&&!arena_.commit(address,uint32_t(bytes),protect==4)){
        if(fresh)arena_.release(address);
        return no_memory;
    }
    memory_.store<uint32_t>(bp,address);memory_.store<uint32_t>(sp,uint32_t(bytes));
    return 0;
}
uint32_t KernelAbi::free(uint32_t bp,uint32_t sp,uint32_t flags,uint32_t debug){
    if(!bp||!sp||bp==sp||debug||(flags!=release&&flags!=decommit))return invalid;
    memory_.raw_write(bp,4,4);memory_.raw_write(sp,4,4);
    uint32_t base=memory_.load<uint32_t>(bp),size=memory_.load<uint32_t>(sp);
    // In/out pointers cannot be within the region being freed, or their
    // subsequent return-value stores would access unmapped memory.
    VirtualArena::Query q{};
    if(!base||!arena_.query(base,q))return not_allocated;
    if(flags==release){
        if(base!=q.allocation_base)return invalid;
        uint32_t extent=q.bytes;VirtualArena::Query next{};
        while(uint64_t(base)+extent<=UINT32_MAX&&arena_.query(base+extent,next)&&next.allocation_base==base)extent+=next.bytes;
        if((bp>=base&&bp-base<extent)||(sp>=base&&sp-base<extent))return invalid;
        if(!arena_.release(base))return not_allocated;
        size=extent;
    }else{
        uint32_t aligned=base&~(page-1);
        auto bytes=round_up(uint64_t(size)+(base-aligned),page);
        if(!size||bytes>UINT32_MAX||uint64_t(aligned)+bytes>UINT32_MAX||
           (bp>=aligned&&bp-aligned<bytes)||(sp>=aligned&&sp-aligned<bytes))return invalid;
        if(!arena_.decommit(aligned,uint32_t(bytes)))return not_allocated;
        base=aligned;size=uint32_t(bytes);
    }
    memory_.store<uint32_t>(bp,base);memory_.store<uint32_t>(sp,size);return 0;
}
bool KernelAbi::supports(uint16_t id) noexcept {
    switch(id){
#define VITA_KERNEL_IMPORT(ordinal,name) case ordinal: return true;
#include "vita_recomp/kernel_imports.def"
#undef VITA_KERNEL_IMPORT
        default:return false;
    }
}
bool KernelAbi::invoke(uint16_t id,const KernelArgs& a,Result& r){
    if(!supports(id))return false;
    if(!thread_.pcr)throw std::logic_error("kernel ABI requires initialized guest thread");
    r={};
    KernelObjects::Result object_result;
    if(objects_.invoke(id,a,object_result)||rtl_.invoke(id,a,object_result)){r={object_result.value,object_result.writes_r3};return true;}
    switch(id){
        case 0x12b:r.value=module_.header_field(a[0],a[1]);break;
        case 0x194:r.value=module_.privilege(a[0]);break;
        case 0x195:
            if(!a[1]){r.value=160;break;}
            {auto h=module_.module_handle(a[0]);memory_.store<uint32_t>(a[1],h);r.value=h?0:1168;break;}
        case 0x1ca:platform_.video_mode(a[0]);r.writes_r3=false;break;
        case 0xb:r.value=pool_.allocate(a[0],a[1],a[2]!=0);break;
        case 0xf:if(a[0]&&!pool_.release(a[0]))throw std::runtime_error("invalid pool free");r.writes_r3=false;break;
        case 0x5f:case 0x7d:{
            auto ptr=thread_.kthread+0xb0;
            // APC disable count is guest-visible; no APC is delivered yet.
            int32_t count=int32_t(memory_.load<uint32_t>(ptr));
            if(id==0x5f&&count==INT32_MIN)throw std::runtime_error("critical region overflow");
            if(id==0x7d&&count>=0)throw std::runtime_error("critical region underflow");
            memory_.store<uint32_t>(ptr,uint32_t(id==0x5f?count-1:count+1));
            r.writes_r3=false;break;}
        case 0x12e:case 0x12f:{
            uint32_t p=a[0];std::array<uint8_t,28> zero{};memory_.write(p,zero.data(),zero.size());
            memory_.store<uint8_t>(p,1);memory_.store<uint8_t>(p+1,uint8_t(id==0x12f?std::min<uint64_t>((uint64_t(a[1])+255)/256,255):0));
            memory_.store<uint32_t>(p+8,p+8);memory_.store<uint32_t>(p+12,p+8);
            memory_.store<uint32_t>(p+16,UINT32_MAX);r.writes_r3=id==0x12f;break;}
        case 0x125:case 0x141:case 0x130:{
            uint32_t p=a[0];memory_.raw_write(p,28,4);
            uint32_t owner=memory_.load<uint32_t>(p+24),depth=memory_.load<uint32_t>(p+20);
            if(id==0x130){
                if(owner!=thread_.kthread||!depth)throw std::runtime_error("critical section not owned");
                --depth;memory_.store<uint32_t>(p+20,depth);
                memory_.store<uint32_t>(p+16,depth-1);
                if(!depth)memory_.store<uint32_t>(p+24,0);
                r.writes_r3=false;break;
            }
            if(owner&&owner!=thread_.kthread){
                if(id==0x141){r.value=0;break;}
                throw std::runtime_error("contended critical section requires guest scheduler");
            }
            if(depth==UINT32_MAX||(!owner&&depth))throw std::runtime_error("invalid critical section state");
            ++depth;memory_.store<uint32_t>(p+16,depth-1);memory_.store<uint32_t>(p+20,depth);
            memory_.store<uint32_t>(p+24,thread_.kthread);r.value=1;r.writes_r3=id==0x141;break;}
        case 0x66:r.value=memory_.load<uint8_t>(thread_.kthread+0x73);break;
        case 0x83:r.value=50000000;break;
        case 0x84:if(a[0])memory_.store<uint64_t>(a[0],filetime());r.writes_r3=false;break;
        case 0xcc:r.value=allocate(a[0],a[1],a[2],a[3],a[4]);break;
        case 0xdc:r.value=free(a[0],a[1],a[2],a[3]);break;
        case 0xba:r.value=physical_.allocate(a[1],a[2],a[3],a[4],a[5]);break;
        case 0xbd:if(!physical_.release(a[1]))throw std::runtime_error("invalid physical free");r.writes_r3=false;break;
        case 0xbe:{auto p=physical_.physical_address(a[0]);r.value=p==UINT32_MAX?0:p;break;}
        case 0xc4:{
            VirtualArena::Query q{};
            if(arena_.query(a[0],q))r.value=q.state==VirtualArena::PageState::read_write?4:q.state==VirtualArena::PageState::read_only?2:0;
            else r.value=physical_.protection(a[0]);
            break;}
        case 0xc5:r.value=physical_.allocation_size(a[0]);if(!r.value)r.value=arena_.allocation_size(a[0]);break;
        case 0xee:{
            VirtualArena::Query q{};
            if(!a[1]||a[2]>2||!arena_.query(a[0],q)){r.value=invalid;break;}
            uint32_t protection=q.state==VirtualArena::PageState::read_write?4:q.state==VirtualArena::PageState::read_only?2:0;
            memory_.raw_write(a[1],28,4);
            uint32_t fields[]={q.base,q.allocation_base,q.allocation_protect,q.bytes,protection?commit:reserve,protection,0x20000};
            for(unsigned i=0;i<7;++i)memory_.store<uint32_t>(a[1]+i*4,fields[i]);
            break;}
        case 0x11a:
            range(a[0],a[2]);range(a[1],a[2]);
            for(uint32_t i=0;i<a[2];++i)r.value+=memory_.load<uint8_t>(a[0]+i)==memory_.load<uint8_t>(a[1]+i);
            break;
        case 0x11b:
            if((a[0]|a[1])&3)break;
            range(a[0],a[1]);
            for(uint32_t i=0;i<a[1];i+=4)r.value+=memory_.load<uint32_t>(a[0]+i)==a[2];
            break;
        case 0x126:
            // Fill in bounded blocks to avoid a large host allocation. A bad tail may
            // fault after earlier pages are written, as on a guest CPU.
            {uint32_t bytes=a[1]&~3u;range(a[0],bytes);
            std::array<uint8_t,256> pattern{};
            for(size_t i=0;i<pattern.size();i+=4)for(unsigned j=0;j<4;++j)pattern[i+j]=uint8_t(a[2]>>(24-8*j));
            for(uint32_t done=0;done<bytes;){
                uint32_t n=std::min(bytes-done,uint32_t(pattern.size()));
                memory_.write(a[0]+done,pattern.data(),n);done+=n;
            }r.writes_r3=false;break;}
        case 0x12c:case 0x12d:{
            uint32_t step=id==0x12d?2:1,n=0;
            if(a[1]){
                const uint32_t limit=0xffff-step;
                while(n<=limit){range(a[1],uint64_t(n)+step);
                    if(step==1?!memory_.load<uint8_t>(a[1]+n):!memory_.load<uint16_t>(a[1]+n))break;
                    n+=step;
                }
                if(n>limit)throw std::runtime_error("guest string too long");
            }
            memory_.raw_write(a[0],8,4);
            memory_.store<uint16_t>(a[0],uint16_t(n));
            memory_.store<uint16_t>(a[0]+2,uint16_t(a[1]?n+step:0));
            memory_.store<uint32_t>(a[0]+4,a[1]);r.writes_r3=false;break;}
        case 0x132:case 0x14a:{uint8_t c=uint8_t(a[0]);r.value=c;
            if(id==0x132&&c>='A'&&c<='Z')r.value=c+32;
            if(id==0x14a&&c>='a'&&c<='z')r.value=c-32;
            break;}
        case 0x152:r.value=UINT32_MAX;
            for(uint32_t i=0;i<tls_used_.size();++i)if(!tls_used_[i]){
                memory_.store<uint32_t>(thread_.dynamic_tls+4*i,0);tls_used_[i]=true;r.value=i;break;
            }break;
        case 0x153:if(a[0]<tls_used_.size()&&tls_used_[a[0]]){
                memory_.store<uint32_t>(thread_.dynamic_tls+4*a[0],0);tls_used_[a[0]]=false;r.value=1;
            }break;
        case 0x154:if(a[0]<tls_used_.size())r.value=memory_.load<uint32_t>(thread_.dynamic_tls+4*a[0]);break;
        case 0x155:if(a[0]<tls_used_.size()){memory_.store<uint32_t>(thread_.dynamic_tls+4*a[0],a[1]);r.value=1;}break;
        default:throw std::logic_error("registered export without implementation");
    }
    return true;
}
}
