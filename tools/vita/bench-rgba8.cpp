#include "vita_recomp/xenos_fetch.hpp"
#include <chrono>
#include <iostream>
#include <vector>
int main(){
    using namespace vita_recomp;
    using namespace vita_recomp::render;
    GuestMemory m(4*1024*1024);
    PhysicalArena a(m);GpuRing ring(m,a);
    uint32_t v=a.allocate(3*1024*1024,4,0,0xffffffff,4096);
    if(!v)return 1;
    uint32_t p=a.physical_address(v);
    TextureFetch f{};f.physical=p+4096;f.width=960;f.height=544;f.pitch=960;f.endian=2;f.swizzle=0x688;f.tiled=true;
    auto span=texture_extent(f);
    std::vector<uint8_t> storage(span);
    for(uint32_t y=0;y<f.height;++y)for(uint32_t x=0;x<f.width;++x){
        uint32_t at=xenos_tiled_offset(x,y,f.pitch,4);
        storage[at]=255;storage[at+1]=uint8_t(x^y);storage[at+2]=uint8_t(y);storage[at+3]=uint8_t(x);
    }
    m.write(v+4096,storage.data(),storage.size());
    uint64_t checksum=0;
    constexpr int N=64;
    auto start=std::chrono::steady_clock::now();
    for(int i=0;i<N;++i){
        auto t=read_texture(ring,f);
        checksum+=t.rgba[(i*8081)%t.rgba.size()];
    }
    double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
    std::cout<<ms/N<<" ms/image, "<<checksum<<" checksum\n";
}
