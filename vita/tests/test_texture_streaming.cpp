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
            check(linear_plane_cacheable(f)&&linear_plane_matches(f,raw,extent,t),"canonical plane initial equality");
            check(!linear_plane_matches(f,raw,extent-1,t),"canonical plane extent guard");
            auto p=compact_profile(f);
            std::shared_ptr<const Texture> compact;
            if(p){
                certify_compact_profiles(1u<<unsigned(*p));compact=read_texture_for_gpu(ring,f);
                check(!compact->cpu_resident(),"compact delayed CPU storage");
                check(linear_plane_matches(f,raw,extent,*compact)&&!compact->cpu_resident(),"packed canonical no materialization");
                certify_compact_profiles(0);
            }
            auto match=[&](bool want){
                check(linear_plane_matches(f,raw,extent,t)==want,"canonical plane mutation parity");
                if(compact)check(linear_plane_matches(f,raw,extent,*compact)==want,"compact canonical mutation parity");
            };
            constexpr unsigned xors[]={0,1,3,2};
            for(unsigned j=0;j<unit;++j){
                bool visible=false;
                for(unsigned c=0;c<4;++c){
                    const unsigned lane=(swizzle>>(3*c))&7;
                    visible|=lane<4&&(unit==2&&lane!=0?1u:0u)==j;
                }
                const auto at=((h+oy-1)*stride+(w+ox-1)*unit+j)^xors[endian];
                raw[at]^=1;match(!visible);raw[at]^=1;
            }
            if(h>1){
                // A full aligned padding word is not any logical plane lane.
                const auto pad=((w+ox)*unit+3)&~3u;
                if(pad<stride){raw[oy*stride+pad]^=1;match(true);raw[oy*stride+pad]^=1;}
            }
            if(compact){
                check(!compact->cpu_resident(),"canonical checks preserved compact owner");
                check(compact->pixels()==t.pixels(),"compact full materialization parity");
                check(linear_plane_matches(f,raw,extent,*compact),"materialized compact canonical equality");
            }
            // Compare raw content using the new row path against an
            // independently enumerated endian-byte oracle.
            std::vector<uint8_t> copy(raw,raw+extent);
            check(texture_bytes_equal(f,raw,copy.data(),extent),"linear raw equality");
            for(unsigned j=0;j<unit;++j){
                const auto at=((h+oy-1)*stride+(w+ox-1)*unit+j)^xors[endian];
                copy[at]^=1;check(!texture_bytes_equal(f,raw,copy.data(),extent),"linear raw visible mutation");copy[at]^=1;
            }
            if(h>1){
                const auto pad=((w+ox)*unit+3)&~3u;
                if(pad<stride){copy[oy*stride+pad]^=1;check(texture_bytes_equal(f,raw,copy.data(),extent),"linear raw padding");}
            }
            ++tests;
        }
    }
    std::printf("M75 planar transport: %u layouts, %zu independently checked pixels, packed compact materialization PASS\n",tests,pixels);
}
void plane_cache_pressure(){
    constexpr unsigned frames=24,requests=4;
    for(bool packed:{false,true}){
        GuestMemory mem(8*1024*1024);PhysicalArena arena(mem);GpuRing ring(mem,arena);
        auto base=arena.allocate(2*1024*1024,0x20000004,0,0x1fffffff,4096);
        check(base!=0,"movie cache arena");
        XenosDrawBridge bridge;
        std::array<TextureFetch,3> planes{};
        std::array<uint32_t,3> extents{};
        auto physical=arena.physical_address(base);
        for(unsigned i=0;i<3;++i){
            auto& f=planes[i];f.width=i?480:960;f.height=i?360:720;f.pitch=f.width;
            f.physical=physical;f.format=TextureFormat::r8;f.swizzle=0xa00;
            extents[i]=texture_extent(f);physical+=(extents[i]+4095)&~4095u;
        }
        auto profile=compact_profile(planes[0]);check(bool(profile),"movie compact profile");
        certify_compact_profiles(packed?1u<<unsigned(*profile):0);
        std::array<std::shared_ptr<const Texture>,3> first;
        size_t saved=0;
        for(unsigned frame=0;frame<frames;++frame)for(unsigned i=0;i<3;++i){
            auto* raw=ring.physical_write(planes[i].physical,extents[i]);
            std::memset(raw,frame*7+i,extents[i]);
            auto image=bridge.scanout(ring,planes[i]);
            if(!frame)first[i]=image;
            check(image->cpu_resident()!=packed,"movie cache native representation");
            for(unsigned n=1;n<requests;++n){
                // Real guest pitch has unused bytes to the right of each row.
                raw[planes[i].width]^=uint8_t(n);
                check(bridge.scanout(ring,planes[i])==image,"changing movie frame repeated binds remain exact");
            }
            const uint32_t v=frame*7+i,want=0xff000000u|v|(v<<8)|(v<<16);
            if(!packed)check(image->pixels().back()==want,"movie cache final pixel");
            saved+=extents[i];
        }
        check(bridge.texture_decodes()==frames*3&&bridge.canonical_texture_hits()==frames*3*(requests-1),"movie frame decode count");
        check(bridge.canonical_texture_bytes_saved()==saved,"movie duplicate bytes eliminated");
        for(unsigned i=0;i<3;++i){
            const uint32_t want=0xff000000u|i|(i<<8)|(i<<16);
            check(first[i]->pixels().front()==want&&first[i]->pixels().back()==want,"retained movie generation immutable");
        }
        certify_compact_profiles(0);
        std::printf("M76 MOVIE CACHE %s: %u decodes / %u exact repeat hits, %zu duplicate guest bytes not copied\n",
            packed?"packed":"expanded",frames*3,frames*3*(requests-1),saved);
    }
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
int main(){parity();plane_parity();plane_cache_pressure();pressure();}
