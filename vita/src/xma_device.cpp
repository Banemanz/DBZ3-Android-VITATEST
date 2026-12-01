#include "vita_recomp/xma_device.hpp"
#include "vita_recomp/xma_bitcopy.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <stdexcept>
#ifdef VITA_RECOMP_XMA_CODEC
extern "C" {
bool vita_xma_available();
void vita_xma_destroy(void*);
void* vita_xma_create(unsigned,unsigned);
int vita_xma_decode(void*,const uint8_t*,unsigned,unsigned,uint8_t*);
}
#endif

namespace vita_recomp {
namespace {
std::atomic<uint32_t> work_calls{},decode_calls{},decode_us{},work_us{};
using XmaClock=std::chrono::steady_clock;
struct XmaTimer {
    std::atomic<uint32_t>& total;
    XmaClock::time_point start=XmaClock::now();
    ~XmaTimer(){total.fetch_add(uint32_t(std::chrono::duration_cast<std::chrono::microseconds>(XmaClock::now()-start).count()),std::memory_order_relaxed);}
};
constexpr uint32_t input_valid=0x00300000,output_valid=0x80000000;
#ifdef VITA_RECOMP_XMA_CODEC
constexpr uint32_t bit_offset_mask=0x03ffffff,packet_bits=16384,packet_bytes=2048,block_bytes=256;
#endif
uint32_t swap32(uint32_t v){return __builtin_bswap32(v);}
#ifdef VITA_RECOMP_XMA_CODEC
unsigned first_frame(const uint8_t* p){return 32+((p[0]&3u)<<13)+(unsigned(p[1])<<5)+(p[2]>>3);}
unsigned bit(const uint8_t* p,unsigned pos){return (p[pos/8]>>(7-pos%8))&1;}
#endif
}
struct XmaDevice::Decoder {
#ifdef VITA_RECOMP_XMA_CODEC
    void* ctx=nullptr;
    unsigned rate=0,channels=0;
    ~Decoder(){vita_xma_destroy(ctx);}
    // FFmpeg's frame decoder returns planar float PCM and has a 192-sample
    // alignment delay. Keep the tail until the following frame arrives.
    std::array<uint8_t,2048> carry{},pcm{};
    unsigned pending_offset=0,pending_bytes=0;
    bool carry_valid=false;
    bool open(unsigned r,unsigned c){
        if(ctx&&rate==r&&channels==c)return true;
        vita_xma_destroy(ctx);carry_valid=false;pending_bytes=0;
        ctx=vita_xma_create(r,c);rate=r;channels=c;
        return ctx!=nullptr;
    }
    bool decode(const uint8_t* raw,unsigned bits,unsigned channels){
        std::array<uint8_t,2048> decoded{};
        int status;
        {
            decode_calls.fetch_add(1,std::memory_order_relaxed);
            XmaTimer timer{decode_us};
            status=vita_xma_decode(ctx,raw,bits,channels,decoded.data());
        }
        if(status<0)return false;
        if(!status){carry_valid=false;return true;}
        unsigned head=192*channels*2,tail=320*channels*2;
        if(carry_valid){
            std::memcpy(pcm.data(),carry.data(),tail);
            std::memcpy(pcm.data()+tail,decoded.data(),head);
            pending_offset=0;pending_bytes=512*channels*2;
        }
        std::memcpy(carry.data(),decoded.data()+head,tail);carry_valid=true;
        return true;
    }
#endif
};
XmaDevice::XmaDevice(GuestMemory& m,PhysicalArena& p):memory_(m),physical_(p){}
XmaDevice::~XmaDevice(){if(base_)physical_.release(base_);}
XmaDevice::Stats XmaDevice::stats() noexcept{
    return {work_calls.load(std::memory_order_relaxed),decode_calls.load(std::memory_order_relaxed),
        decode_us.load(std::memory_order_relaxed),work_us.load(std::memory_order_relaxed)};
}
bool XmaDevice::codec_available()const noexcept{
#ifdef VITA_RECOMP_XMA_CODEC
    return vita_xma_available();
#else
    return false;
#endif
}
bool XmaDevice::ensure_pool(){
    if(!base_)base_=physical_.allocate(count*context_size,0x404,0,0xffffffff,256);
    return base_!=0;
}
int XmaDevice::index(uint32_t guest)const{
    if(!base_)return -1;
    uint32_t p=physical_.physical_address(guest),first=physical_.physical_address(base_);
    if(p<first||uint64_t(p)>=uint64_t(first)+count*context_size||(p-first)%context_size)return -1;
    return int((p-first)/context_size);
}
uint32_t XmaDevice::allocate(){
    if(!ensure_pool())return 0;
    for(unsigned i=0;i<count;++i)if(!allocated_[i]){
        uint32_t address=base_+i*context_size;
        std::memset(memory_.raw_write(address,context_size,4),0,context_size);
        allocated_.set(i);return address;
    }
    return 0;
}
bool XmaDevice::release(uint32_t guest){
    int i=index(guest);
    if(i<0||!allocated_[i])return false;
    pending_.reset(i);allocated_.reset(i);decoders_[i].reset();
    std::memset(memory_.raw_write(base_+i*context_size,context_size,4),0,context_size);
    return true;
}
uint32_t XmaDevice::map_context(uint32_t p,uint32_t length)const{
    if(length!=context_size)return 0;
    uint32_t address=p<0x20000000?0xa0000000+p:p;
    int i=index(address);
    return i>=0&&allocated_[i]?address:0;
}
void XmaDevice::clear(unsigned id){
    if(!allocated_[id])return;
    pending_.reset(id);decoders_[id].reset();
    auto a=base_+id*context_size;
    auto zero=[&](unsigned offset,uint32_t mask,uint32_t bits){
        memory_.store<uint32_t>(a+offset,(memory_.load<uint32_t>(a+offset)&~mask)|bits);
    };
    zero(0,input_valid|0xf8000000,0);zero(4,output_valid,0);
    zero(8,UINT32_MAX,32);zero(12,0xfc000000,0);zero(36,31,0);
}
void XmaDevice::drain(){
    if(control_==2)return;
    for(unsigned i=0;i<count;++i)if(pending_[i]){
        pending_.reset(i);current_=i;next_=(i+1)%count;work(i);
    }
}
bool XmaDevice::read(uint32_t address,unsigned size,uint64_t& result){
    if(size!=4||address<mmio_base||address>=mmio_base+0x10000||(address&3))return false;
    uint32_t value=0,off=address-mmio_base;
    switch(off){
    case 0x1800:if(!ensure_pool())return false;value=physical_.physical_address(base_);break;
    case 0x1804:value=control_;break;
    case 0x1818:current_=next_;next_=(next_+1)%count;value=current_;break;
    case 0x181c:value=next_;break;
    default:
        // Commands are edge-triggered; pending bitmap reflects queued kicks.
        if(off<0x1940||off>=0x1968)return false;
        for(unsigned i=0;i<32;++i)if(pending_[(off-0x1940)/4*32+i])value|=1u<<i;
        break;
    }
    result=swap32(value);return true;
}
bool XmaDevice::write(uint32_t address,unsigned size,uint64_t value){
    if(size!=4||address<mmio_base||address>=mmio_base+0x10000||(address&3))return false;
    uint32_t off=address-mmio_base,v=swap32(uint32_t(value));
    if(off==0x1804){
        if(v!=2&&v!=3)return false;
        control_=v;drain();return true;
    }
    unsigned group=0;
    if(off>=0x1940&&off<0x1968)group=0x1940;
    else if(off>=0x1a40&&off<0x1a68)group=0x1a40;
    else if(off>=0x1a80&&off<0x1aa8)group=0x1a80;
    else return false;
    unsigned first=(off-group)/4*32;
    for(unsigned i=0;i<32;++i)if(v&(1u<<i)){
        unsigned id=first+i;
        if(group==0x1940){if(allocated_[id])pending_.set(id);}
        else if(group==0x1a40)pending_.reset(id);
        else clear(id);
    }
    drain();return true;
}
const uint8_t* XmaDevice::physical_read(uint32_t p,uint32_t bytes)const{
    if(!bytes||uint64_t(p)+bytes>0x20000000||physical_.physical_address(0xa0000000+p)!=p||
       physical_.physical_address(0xa0000000+p+bytes-1)!=p+bytes-1)
        throw std::invalid_argument("invalid XMA physical input");
    return memory_.raw_read(0xa0000000+p,bytes,1);
}
uint8_t* XmaDevice::physical_write(uint32_t p,uint32_t bytes){
    (void)physical_read(p,bytes);
    return memory_.raw_write(0xa0000000+p,bytes,1);
}
void XmaDevice::work(unsigned id){
    if(!allocated_[id])return;
    const uint32_t address=base_+id*context_size;
    std::array<uint32_t,10> w{};
    for(unsigned i=0;i<w.size();++i)w[i]=memory_.load<uint32_t>(address+4*i);
    if(!(w[1]&output_valid))return;
    if(!(w[0]&input_valid)&&!decoders_[id])return;
    if(!codec_available())throw std::runtime_error("XMA compressed audio requires xmaframes decoder");
    work_calls.fetch_add(1,std::memory_order_relaxed);XmaTimer timer{work_us};
#ifndef VITA_RECOMP_XMA_CODEC
    return;
#else
    // No fake PCM or success on unsupported loop semantics.
    if(w[0]&0xff000)throw std::runtime_error("XMA looped stream not implemented");
    unsigned capacity=(w[0]>>22)&31,write=w[0]>>27,read=w[9]&31;
    unsigned channels=(w[1]&(1u<<29))?2:1;
    static constexpr unsigned rates[]={24000,32000,44100,48000};
    unsigned rate=rates[(w[1]>>27)&3],padding=(w[1]>>24)&7;
    auto fail=[&](){w[2]=(w[2]&bit_offset_mask)|(4u<<26)|0x80000000u;};
    if(!capacity||read>=capacity||write>=capacity){fail();memory_.store<uint32_t>(address+8,w[2]);return;}
    auto output=physical_write(w[7],capacity*block_bytes);
    auto& decoder=decoders_[id];
    if(!decoder)decoder=std::make_unique<Decoder>();
    if(!decoder->open(rate,channels))throw std::runtime_error("XMA decoder open failed");
    unsigned free=(read+capacity-write)%capacity;
    if(free==0)free=capacity;
    // Keep one block empty so read==write has an unambiguous meaning.
    --free;
    auto valid=[&](unsigned b){return (w[0]&(1u<<(20+b)))!=0;};
    auto count_packets=[&](unsigned b){return (b?w[1]:w[0])&0xfffu;};
    auto packet=[&](unsigned b,unsigned n)->const uint8_t*{
        if(!valid(b)||n>=count_packets(b))return nullptr;
        uint64_t p=uint64_t(w[5+b])+uint64_t(n)*packet_bytes;
        if(p>=0x20000000)return nullptr;
        return physical_read(uint32_t(p),packet_bytes);
    };
    auto switch_buffer=[&](unsigned b){
        w[0]&=~(1u<<(20+b));w[4]^=0x80000000u;w[2]=(w[2]&~bit_offset_mask)|32;
    };
    for(unsigned budget=0;budget<32&&free; ++budget){
        if(decoder->pending_bytes){
            unsigned blocks=decoder->pending_bytes/block_bytes;
            unsigned n=std::min({blocks,free,std::max(1u,(w[1]>>20)&15)});
            if(n==blocks&&n+padding>free)break;
            unsigned tail=std::min(n,capacity-write);
            std::memcpy(output+write*block_bytes,decoder->pcm.data()+decoder->pending_offset,tail*block_bytes);
            if(tail<n)std::memcpy(output,decoder->pcm.data()+decoder->pending_offset+tail*block_bytes,(n-tail)*block_bytes);
            decoder->pending_offset+=n*block_bytes;decoder->pending_bytes-=n*block_bytes;
            write=(write+n)%capacity;
            free-=n;if(!decoder->pending_bytes)free-=padding;
            continue;
        }
        unsigned b=w[4]>>31;
        if(!valid(b)){if(!valid(b^1))break;switch_buffer(b);b^=1;}
        unsigned offset=std::max(32u,w[2]&bit_offset_mask),n=offset/packet_bits,pos=offset%packet_bits;
        auto p=packet(b,n);
        if(!p){fail();break;}
        unsigned first=first_frame(p);
        if(first>=packet_bits||p[3]==255){
            if(n+1<count_packets(b))w[2]=(w[2]&~bit_offset_mask)|((n+1)*packet_bits+32);
            else switch_buffer(b);
            continue;
        }
        pos=std::max(pos,first);
        // Assemble a single frame across packet boundaries. Follow skip
        // counts and never consume or mutate unavailable input buffers.
        unsigned next=n+p[3]+1,nb=b;
        if(next>=count_packets(b)){nb=b^1;next-=count_packets(b);}
        const uint8_t* next_ptr=nullptr;
        bool next_checked=false;
        auto next_p=[&](){
            if(!next_checked){next_ptr=packet(nb,next);next_checked=true;}
            return next_ptr;
        };
        auto read_bit=[&](unsigned i)->int{
            unsigned q=pos+i;
            if(q<packet_bits)return int(bit(p,q));
            q=q-packet_bits+32;
            if(q>=packet_bits)return -1;
            auto ptr=next_p();return ptr?int(bit(ptr,q)):-1;
        };
        unsigned bits=0;bool missing=false;
        for(unsigned j=0;j<15;++j){int v=read_bit(j);if(v<0){missing=true;break;}bits=(bits<<1)|unsigned(v);}
        if(missing)break;
        if(bits<16||bits==0x7fff||bits>2*(packet_bits-32)){fail();break;}
        const unsigned first_bits=std::min(bits,packet_bits-pos),second_bits=bits-first_bits;
        // Prevalidate the whole continuation once; no partial consumption.
        if(second_bits>packet_bits-32)break;
        const uint8_t* continuation=second_bits?next_p():nullptr;
        if(second_bits&&!continuation)break;
        std::array<uint8_t,4096> frame{};
        xma_copy_bits(frame.data(),p,pos,first_bits,0);
        if(second_bits)xma_copy_bits(frame.data(),continuation,32,second_bits,first_bits);
        if(!decoder->decode(frame.data(),bits,channels)){fail();break;}
        unsigned end=pos+bits;
        bool more=bit(frame.data(),bits-1)!=0;
        if(more&&end<packet_bits)w[2]=(w[2]&~bit_offset_mask)|(n*packet_bits+end);
        else {
            if(nb!=b)switch_buffer(b);
            if(valid(nb)){
                auto q=packet(nb,next);
                if(q)w[2]=(w[2]&~bit_offset_mask)|(next*packet_bits+std::min(first_frame(q),packet_bits-1));
                else switch_buffer(nb);
            }
        }
    }
    w[0]=(w[0]&0x07ffffff)|(write<<27);
    if(write==read)w[1]&=~output_valid;
    for(unsigned i:{0u,1u,2u,4u})memory_.store<uint32_t>(address+4*i,w[i]);
#endif
}
}
