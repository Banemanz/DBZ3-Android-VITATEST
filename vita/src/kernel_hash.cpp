#include "vita_recomp/kernel_hash.hpp"
#include <algorithm>
#include <array>
#include <cstring>
namespace vita_recomp {
namespace {
class Sha1 {
    std::array<uint32_t,5> h_{{0x67452301,0xefcdab89,0x98badcfe,0x10325476,0xc3d2e1f0}};
    std::array<uint8_t,64> block_{};
    uint64_t bytes_=0;
    unsigned used_=0;
    static uint32_t rol(uint32_t x,unsigned n){return (x<<n)|(x>>(32-n));}
    void compress(){
        uint32_t w[16];
        for(unsigned i=0;i<16;++i){
            auto p=block_.data()+4*i;
            w[i]=(uint32_t(p[0])<<24)|(uint32_t(p[1])<<16)|(uint32_t(p[2])<<8)|p[3];
        }
        auto a=h_[0],b=h_[1],c=h_[2],d=h_[3],e=h_[4];
        for(unsigned i=0;i<80;++i){
            if(i>=16)w[i&15]=rol(w[(i-3)&15]^w[(i-8)&15]^w[(i-14)&15]^w[i&15],1);
            uint32_t f,k;
            if(i<20){f=(b&c)|(~b&d);k=0x5a827999;}
            else if(i<40){f=b^c^d;k=0x6ed9eba1;}
            else if(i<60){f=(b&c)|(b&d)|(c&d);k=0x8f1bbcdc;}
            else {f=b^c^d;k=0xca62c1d6;}
            auto next=rol(a,5)+f+e+k+w[i&15];e=d;d=c;c=rol(b,30);b=a;a=next;
        }
        h_[0]+=a;h_[1]+=b;h_[2]+=c;h_[3]+=d;h_[4]+=e;
    }
public:
    void update(const uint8_t* ptr,size_t n){
        bytes_+=n;
        while(n){
            unsigned take=unsigned(std::min<size_t>(n,64-used_));
            std::memcpy(block_.data()+used_,ptr,take);used_+=take;ptr+=take;n-=take;
            if(used_==64){compress();used_=0;}
        }
    }
    std::array<uint8_t,20> finish(){
        uint64_t bits=bytes_*8;
        uint8_t pad[64]={0x80};update(pad,used_<56?56-used_:120-used_);
        uint8_t length[8];for(unsigned i=0;i<8;++i)length[i]=uint8_t(bits>>(56-8*i));
        update(length,8);
        std::array<uint8_t,20> out{};
        for(unsigned i=0;i<20;++i)out[i]=uint8_t(h_[i/4]>>(24-(i%4)*8));
        return out;
    }
};
}
void guest_sha1(GuestMemory& m,const KernelArgs& a){
    auto outbytes=std::min(20u,a[7]);
    if(outbytes&&!a[6])throw Fault(FaultCode::unmapped,0,outbytes);
    Sha1 sha;
    // Feed guest spans pagewise: no allocation proportional to input size
    // and no assumptions about host-contiguous mappings across pages.
    for(unsigned i=0;i<6;i+=2){
        if(!a[i]||!a[i+1])continue;
        uint64_t p=a[i],n=a[i+1];
        if(p+n>GuestMemory::address_limit)throw Fault(FaultCode::range,uint32_t(p),size_t(n));
        while(n){
            auto bytes=std::min<uint64_t>(n,GuestMemory::page_size-(p&(GuestMemory::page_size-1)));
            sha.update(m.raw_read(uint32_t(p),size_t(bytes),1),size_t(bytes));
            p+=bytes;n-=bytes;
        }
    }
    auto digest=sha.finish();
    if(outbytes)m.write(a[6],digest.data(),outbytes);
}
}
