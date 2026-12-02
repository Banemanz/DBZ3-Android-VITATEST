#include "vita_recomp/xenos_draw.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>
#include <stdexcept>
using namespace vita_recomp;
using namespace vita_recomp::render;
namespace {
void check(bool v,const char* what){if(!v)throw std::runtime_error(what);}
uint32_t independent(const uint8_t* p,unsigned endian,uint16_t swizzle){
    constexpr unsigned xors[]={0,1,3,2};
    uint32_t x=0;
    for(unsigned c=0;c<4;++c){
        unsigned s=(swizzle>>(3*c))&7;
        x|=uint32_t(s<4?p[s^xors[endian]]:s==5?255:0)<<(8*c);
    }
    return x;
}
void parity(){
    GuestMemory mem(4*1024*1024);PhysicalArena arena(mem);GpuRing ring(mem,arena);
    auto address=arena.allocate(2*1024*1024,0x20000004,0,0x1fffffff,4096);
    check(address!=0,"fixture arena");
    auto physical=arena.physical_address(address);
    std::mt19937 rng(0x6011);
    unsigned trials=0;size_t pixels=0;
    for(unsigned width:{1u,7u,15u,16u,17u,31u,32u,63u,64u,127u,128u,256u})for(unsigned height:{1u,7u,17u,33u}){
        for(unsigned endian=0;endian<4;++endian)for(unsigned swizzle:{0x688u,0x60au,0xa88u,0xa0au,0xb21u,0x000u,0x924u,0x2d3u}){
            TextureFetch f{};f.physical=physical;f.width=width;f.height=height;f.pitch=width+32;f.endian=endian;f.swizzle=swizzle;
            f.packed=(width<=16||height<=16)&&bool(trials&1);
            const unsigned row=((f.pitch+31)&~31u)*4;
            const unsigned stride=(row+255)&~255u;
            // Independently model the Xenos base-level packed-tail origin.
            auto ceil_log=[](unsigned n){unsigned p=0;for(unsigned v=1;v<n;v*=2)++p;return p;};
            unsigned ox=0,oy=0;
            if(f.packed){if(ceil_log(width)>ceil_log(height))oy=16;else ox=16;}
            const auto extent=texture_extent(f);
            check(extent==(height+oy-1)*stride+(width+ox)*4,"linear extent");
            auto* raw=ring.physical_write(physical,extent);
            for(unsigned n=0;n<extent;++n)raw[n]=uint8_t(rng());
            auto t=read_texture(ring,f);
            for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x){
                const auto want=independent(raw+(y+oy)*stride+(x+ox)*4,endian,uint16_t(swizzle));
                check(want==t.rgba[size_t(y)*width+x],"linear RGBA oracle");
                ++pixels;
            }
            check(linear_rgba_matches(f,raw,extent,t),"canonical initial match");
            check(!linear_rgba_matches(f,raw,extent-1,t),"canonical extent guard");
            // Read only visible texels: padding writes don't invalidate.
            if(height>1&&(width+ox)*4<stride){raw[(width+ox)*4]^=255;check(linear_rgba_matches(f,raw,extent,t),"padding ignored");}
            const auto last=(height+oy-1)*stride+(width+ox-1)*4;
            unsigned c=0;for(;c<4&&((swizzle>>(3*c))&7)>=4;++c){}
            if(c<4){
                const unsigned xors[]={0,1,3,2};
                raw[last+(((swizzle>>(3*c))&7)^xors[endian])]^=1;
                check(!linear_rgba_matches(f,raw,extent,t),"last visible pixel mutation detected");
            }
            ++trials;
        }
    }
    // Real mapped-pool preflight for compact probe-sized payload. A
    // reserve changes allocation capacity and not logical image bytes.
    RenderBuffer<uint8_t> small;small.reserve(64*1024);small.resize(1024);
    void* base=nullptr;size_t capacity=0;
    check(render_storage_range(small.data(),small.size(),base,capacity)&&capacity>=64*1024,"compact gate mapped storage");
    std::printf("M61 linear RGBA: %u layouts, %zu independently checked pixels; padded rows, tails, mutations and pool probe PASS\n",trials,pixels);
}
void plane_parity(){
    GuestMemory mem(8*1024*1024);PhysicalArena arena(mem);GpuRing ring(mem,arena);
    auto address=arena.allocate(2*1024*1024,0x20000004,0,0x1fffffff,4096);
    check(address!=0,"plane arena");
    std::mt19937 rng(0x7501);size_t pixels=0;unsigned tests=0;
    for(unsigned unit:{1u,2u})for(unsigned w:{1u,15u,16u,17u,31u,65u,480u,960u}){
        unsigned h=w>=480?(w==960?720:360):3;
        for(unsigned endian=0;endian<(w>=480?1u:4u);++endian)
        for(unsigned swizzle:{0xa00u,0x688u,0x924u,0xb21u,0x209u,0x000u,0xa08u,0x2d3u}){
            TextureFetch f{};f.physical=arena.physical_address(address);
            f.width=w;f.height=h;f.pitch=w+32;f.endian=endian;f.swizzle=swizzle;
            f.format=unit==1?TextureFormat::r8:TextureFormat::rg8;
            f.packed=w<=16&&bool(tests&1);
            const unsigned ox=f.packed&&w<=h?16:0,oy=f.packed&&w>h?16:0;
            const unsigned stride=((((f.pitch+31)&~31u)*unit)+255)&~255u;
            size_t extent=texture_extent(f);
            auto* raw=ring.physical_write(f.physical,extent);
            for(size_t i=0;i<extent;++i)raw[i]=uint8_t(rng());
            auto t=read_texture(ring,f);
            for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x){
                constexpr unsigned xors[]={0,1,3,2};
                size_t at=size_t(y+oy)*stride+(x+ox)*unit;
                uint32_t want=0;
                for(unsigned c=0;c<4;++c){
                    unsigned lane=(swizzle>>(3*c))&7;
                    unsigned off=unit==2&&lane!=0?1:0;
                    want|=uint32_t(lane<4?raw[(at+off)^xors[endian]]:lane==5?255:0)<<(c*8);
                }
                check(t.rgba[size_t(y)*w+x]==want,"R8/RG8 plane oracle");++pixels;
            }
            auto p=compact_profile(f);
            if(p){
                certify_compact_profiles(1u<<unsigned(*p));auto compact=read_texture_for_gpu(ring,f);
                check(!compact->cpu_resident(),"compact delayed CPU storage");
                check(compact->pixels()==t.pixels(),"compact full materialization parity");
                certify_compact_profiles(0);
            }
            ++tests;
        }
    }
    std::printf("M75 planar transport: %u layouts, %zu independently checked pixels, packed compact materialization PASS\n",tests,pixels);
}
void pressure(){
    // 24 x 512x256 32-bit textures: 12 MiB decoded, 24 MiB with raw
    // duplicates. Replay 30 full cycles, resembling late-load churn.
    constexpr unsigned count=24,w=512,h=256,frames=30,bytes=w*h*4;
    GuestMemory mem(24*1024*1024);PhysicalArena arena(mem);GpuRing ring(mem,arena);
    auto addr=arena.allocate(count*bytes,0x20000004,0,0x1fffffff,4096);
    check(addr!=0,"streaming arena");const auto base=arena.physical_address(addr);
    std::array<TextureFetch,count> desc{};
    for(unsigned i=0;i<count;++i){
        auto& f=desc[i];f.physical=base+i*bytes;f.width=w;f.height=h;f.pitch=w;f.endian=2;f.swizzle=0x60a;
        auto* p=ring.physical_write(f.physical,bytes);
        for(unsigned n=0;n<bytes;++n)p[n]=uint8_t(n*13+(n/19)*7+i*31);
    }
    // The exact legacy cache algorithm (same conversion, double storage).
    // Run separately: no synthetic cache cap altered for the new bridge.
    auto old=[&](){
        struct Entry{unsigned id;RenderBuffer<uint8_t> bytes;Texture image;};
        std::vector<Entry> entries;unsigned decodes=0;
        auto begin=std::chrono::steady_clock::now();
        for(unsigned frame=0;frame<frames;++frame)for(unsigned i=0;i<count;++i){
            const auto* raw=ring.physical_read(desc[i].physical,bytes);
            auto it=std::find_if(entries.begin(),entries.end(),[&](auto& v){return v.id==i&&!std::memcmp(v.bytes.data(),raw,bytes);});
            if(it!=entries.end()){auto x=std::move(*it);entries.erase(it);entries.push_back(std::move(x));}
            else{
                while((entries.size()+1)*bytes*2>20*1024*1024)entries.erase(entries.begin());
                entries.push_back({i,RenderBuffer<uint8_t>(raw,raw+bytes),read_texture(ring,desc[i])});++decodes;
            }
            check(entries.back().image.rgba.back()==independent(raw+bytes-4,2,0x60a),"legacy pressure pixel");
        }
        return std::pair{decodes,std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-begin).count()};
    };
    auto baseline=old();
    XenosDrawBridge bridge;
    auto begin=std::chrono::steady_clock::now();
    std::array<std::weak_ptr<const Texture>,count> identities;
    for(unsigned frame=0;frame<frames;++frame)for(unsigned i=0;i<count;++i){
        auto image=bridge.scanout(ring,desc[i]);
        auto raw=ring.physical_read(desc[i].physical,bytes);
        check(image->pixels().back()==independent(raw+bytes-4,2,0x60a),"canonical pressure pixel");
        if(frame)check(identities[i].lock()==image,"canonical cache identity and flight safety");
        else identities[i]=image;
    }
    auto elapsed=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-begin).count();
    check(baseline.first==count*frames&&bridge.texture_decodes()==count&&bridge.canonical_texture_hits()==count*(frames-1),"streaming reuse count");
    check(bridge.cached_texture_count()==count&&bridge.cached_texture_bytes()==count*bytes&&!bridge.texture_evictions(),"canonical byte budget");
    auto original=bridge.scanout(ring,desc[0]);auto old_pixel=original->pixels().front();
    auto* raw=ring.physical_write(desc[0].physical,bytes);raw[1]^=255;
    auto changed=bridge.scanout(ring,desc[0]);
    check(changed!=original&&changed->pixels().front()!=old_pixel&&original->pixels().front()==old_pixel,"immutable old generation remains exact");
    raw[1]^=255;
    check(bridge.scanout(ring,desc[0])==original,"two versions of same address restore identity");
    std::printf("M61 texture stream %u cycles x %u: legacy decodes=%u canonical decodes=%u, hits=%u, bytes=%zu, raw bytes avoided=%zu; Linux legacy_us=%lld canonical_us=%lld (no Vita FPS claim)\n",
        frames,count,baseline.first,count,count*(frames-1),size_t(count)*bytes,bridge.canonical_texture_bytes_saved(),(long long)baseline.second,(long long)elapsed);
}
}
int main(){parity();plane_parity();pressure();}
