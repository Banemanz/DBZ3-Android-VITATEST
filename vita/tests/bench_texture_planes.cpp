#include "vita_recomp/xenos_fetch.hpp"
#include "vita_recomp/kernel_memory.hpp"
#include <chrono>
#include <cstdio>
#include <vector>
using namespace vita_recomp;
using namespace vita_recomp::render;
int main(){
    GuestMemory m(4*1024*1024);PhysicalArena p(m);GpuRing r(m,p);
    uint32_t v=p.allocate(2*1024*1024,4,0,0xffffffff,4096),phys=p.physical_address(v);
    r.initialize(phys,5);
    for(auto format:{TextureFormat::r8,TextureFormat::rg8}){
        TextureFetch f{};f.physical=phys+0x10000;f.width=640;f.height=480;f.pitch=640;f.format=format;f.endian=2;f.tiled=true;f.swizzle=0xa88;
        std::vector<uint8_t> bytes(texture_extent(f));for(size_t i=0;i<bytes.size();++i)bytes[i]=uint8_t(i*171u+i/997u);
        m.write(v+0x10000,bytes.data(),bytes.size());
        uint32_t checksum=0;auto start=std::chrono::steady_clock::now();
        for(unsigned i=0;i<100;++i){auto t=read_texture(r,f);checksum+=t.rgba[(i*1937)%t.rgba.size()];}
        auto micros=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
        std::printf("format=%u avg_us=%.1f checksum=%08x\n",unsigned(format),micros/100.,checksum);
    }
}
