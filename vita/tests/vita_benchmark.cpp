// Asset-free actual GXM benchmark. No original executable or media.
#include "vita_recomp/render_core.hpp"
#include "vita_recomp/screen.hpp"
#include "vita_recomp/xenos_draw.hpp"
#include <chrono>
#include <stdexcept>
#include <psp2/display.h>
#include <psp2/power.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <cstdio>
#include <exception>
#include <algorithm>
#include <vector>
extern "C" { unsigned int _newlib_heap_size_user = 48u*1024u*1024u; }
namespace {
// Asset-free late-load workload exercises the real guest texture cache,
// native upload/pool bindings, scene submission and readback on Vita.
// Compare every pixel against an independently generated point oracle.
void streaming_benchmark(vita_recomp::render::GxmBackend& backend,FILE* csv,FILE* log){
    using namespace vita_recomp;
    using namespace vita_recomp::render;
    constexpr unsigned count=24,w=512,h=256,cycles=4,bytes=w*h*4,dim=32;
    GuestMemory memory(24*1024*1024);PhysicalArena arena(memory);GpuRing ring(memory,arena);
    const auto addr=arena.allocate(count*bytes,0x20000004,0,0x1fffffff,4096);
    if(!addr)throw std::runtime_error("M61 streaming benchmark guest backing");
    const auto phys=arena.physical_address(addr);
    std::array<TextureFetch,count> fetch{};
    auto pattern=[](unsigned i,unsigned x,unsigned y){
        const unsigned a=x/64,b=y/32;
        return 0xff000000u|((i*17+a*31+b*11)&255u)|(((i*23+a*19+b*37)&255u)<<8)|(((i*39+a*13+b*29)&255u)<<16);
    };
    for(unsigned i=0;i<count;++i){
        auto& f=fetch[i];f.physical=phys+i*bytes;f.width=w;f.height=h;f.pitch=w;f.endian=2;f.swizzle=0x60a;
        auto* raw=ring.physical_write(f.physical,bytes);
        for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x){
            auto c=pattern(i,x,y);auto* p=raw+4*(y*w+x);
            p[0]=uint8_t(c>>24);p[1]=uint8_t(c);p[2]=uint8_t(c>>8);p[3]=uint8_t(c>>16);
        }
    }
    XenosDrawBridge bridge;const TargetSpec target{0,1024,dim,dim,dim,0};
    uint64_t ingest_us=0,draw_us=0,wait_us=0;unsigned mismatches=0;
    std::array<uint64_t,cycles*count> durations{},waits{};
    using Clock=std::chrono::steady_clock;
    auto us=[](auto start,auto end){return std::chrono::duration_cast<std::chrono::microseconds>(end-start).count();};
    try{
        for(unsigned k=0;k<cycles;++k)for(unsigned i=0;i<count;++i){
            auto t0=Clock::now();auto image=bridge.scanout(ring,fetch[i]);auto t1=Clock::now();
            backend.submit(target,texture_frame(image),false);auto t2=Clock::now();backend.wait_gpu();auto t3=Clock::now();
            ingest_us+=us(t0,t1);draw_us+=us(t1,t2);wait_us+=us(t2,t3);
            durations[k*count+i]=us(t0,t3);waits[k*count+i]=us(t2,t3);
            const auto reference=backend.snapshot(target);
            for(unsigned y=0;y<dim;++y)for(unsigned x=0;x<dim;++x)
                mismatches+=reference.rgba[y*dim+x]!=pattern(i,(2*x+1)*w/(2*dim),(2*y+1)*h/(2*dim));
        }
    }catch(...){backend.wait_gpu();backend.discard(target);throw;}
    backend.discard(target);
    const bool pass=!mismatches&&bridge.texture_decodes()==count&&bridge.canonical_texture_hits()==count*(cycles-1);
    std::fprintf(log,"M61 STREAM cycles=%u textures=%u decodes=%u hits=%u resident=%u bytes=%u mismatches=%u ingest_us=%llu draw_us=%llu wait_us=%llu pass=%u\n",
        cycles,count,unsigned(bridge.texture_decodes()),unsigned(bridge.canonical_texture_hits()),unsigned(bridge.cached_texture_count()),
        unsigned(bridge.cached_texture_bytes()),mismatches,(unsigned long long)ingest_us,(unsigned long long)draw_us,(unsigned long long)wait_us,unsigned(pass));
    std::sort(durations.begin(),durations.end());std::sort(waits.begin(),waits.end());
    std::fprintf(csv,"rgba_stream_24,%u,%u,%u,1,%llu,%llu,%llu,NA,0,%s\n",w,h,cycles*count,
        (unsigned long long)durations[durations.size()/2],(unsigned long long)durations[(durations.size()*95+99)/100-1],
        (unsigned long long)waits[waits.size()/2],pass?"PASS":"FAIL");
}
// Keep real kernel allocations alive, not synthetic malloc counters.
// Stop at measured M57 headroom or an explicit safe reservation cap.
struct Pressure {
    std::vector<SceUID> blocks;
    ~Pressure(){for(auto id:blocks)sceKernelFreeMemBlock(id);}
    void reserve(FILE* log){
        constexpr unsigned MiB=1024*1024;
        for(bool cdram:{false,true}){
            const unsigned wanted=cdram?68*MiB:62*MiB,cap=cdram?48*MiB:128*MiB;
            unsigned held=0;
            while(held<cap){
                SceKernelFreeMemorySizeInfo mem{};mem.size=sizeof(mem);
                if(sceKernelGetFreeMemorySize(&mem)<0)break;
                unsigned free=cdram?mem.size_cdram:mem.size_user;
                if(free<=wanted+MiB)break;
                unsigned size=std::min({free-wanted,cap-held,8*MiB})&~(MiB-1);
                if(!size)break;
                auto id=sceKernelAllocMemBlock("m58-bench-pressure",cdram?SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW:SCE_KERNEL_MEMBLOCK_TYPE_USER_RW,size,nullptr);
                if(id<0)break;
                blocks.push_back(id);held+=size;
            }
            std::fprintf(log,"BENCH PRESSURE pool=%s reserved=%u target_free=%u\n",cdram?"cdram":"user",held,wanted);
        }
        SceKernelFreeMemorySizeInfo mem{};mem.size=sizeof(mem);
        if(sceKernelGetFreeMemorySize(&mem)>=0)std::fprintf(log,"BENCH PRESSURE remaining user=%u cdram=%u\n",unsigned(mem.size_user),unsigned(mem.size_cdram));
    }
};
}
int main(){
    using namespace vita_recomp;
    using namespace vita_recomp::render;
    sceIoMkdir("ux0:data/vita-recomp-bench",0777);
    FILE* csv=std::fopen("ux0:data/vita-recomp-bench/benchmark.csv","w");
    FILE* log=std::fopen("ux0:data/vita-recomp-bench/gxm.log","w");
    if(!csv||!log){if(csv)std::fclose(csv);if(log)std::fclose(log);return 1;}
    std::setvbuf(csv,nullptr,_IOLBF,0);std::setvbuf(log,nullptr,_IOLBF,0);
    SceKernelFreeMemorySizeInfo mem{};mem.size=sizeof(mem);
    const int memrc=sceKernelGetFreeMemorySize(&mem);
    std::fprintf(log,"M61 BENCHMARK clocks_mhz arm=%d gpu=%d bus=%d xbar=%d memory_rc=%08x user=%u cdram=%u phycont=%u\n",
        scePowerGetArmClockFrequency(),scePowerGetGpuClockFrequency(),scePowerGetBusClockFrequency(),
        scePowerGetGpuXbarClockFrequency(),unsigned(memrc),unsigned(mem.size_user),unsigned(mem.size_cdram),unsigned(mem.size_phycont));
    void* framebuffer=nullptr;
    const auto id=sceKernelAllocMemBlock("benchmark-display",SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,3*1024*1024,nullptr);
    if(id<0||sceKernelGetMemBlockBase(id,&framebuffer)<0){std::fprintf(log,"FAIL display allocation\n");return 1;}
    SceDisplayFrameBuf fb{};fb.size=sizeof(fb);fb.base=framebuffer;fb.pitch=display_pitch;
    fb.width=width;fb.height=height;fb.pixelformat=SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    Screen screen(static_cast<uint32_t*>(framebuffer),display_pitch,width,height);
    screen.message("NATIVE GXM BENCHMARK","RUNNING GPU PARITY AND TIMING","OFFSCREEN ONLY - NO GAME DATA","RESULTS: UX0:DATA/VITA-RECOMP-BENCH");
    sceDisplaySetFrameBuf(&fb,SCE_DISPLAY_SETBUF_NEXTFRAME);sceDisplayWaitVblankStart();
    int rc=0;
    try{
        {
            GxmBackend backend(framebuffer,false,log);
            backend.benchmark_native(csv);
            streaming_benchmark(backend,csv,log);
        }
        std::fprintf(log,"BENCHMARK BASELINE COMPLETE\n");
        if(FILE* pressure_csv=std::fopen("ux0:data/vita-recomp-bench/benchmark-pressure.csv","w")){
            std::setvbuf(pressure_csv,nullptr,_IOLBF,0);
            try{
                Pressure pressure;pressure.blocks.reserve(32);pressure.reserve(log);
                GxmBackend backend(framebuffer,false,log);
                backend.benchmark_native(pressure_csv);
                streaming_benchmark(backend,pressure_csv,log);
                std::fprintf(log,"BENCHMARK PRESSURE COMPLETE\n");
            }catch(const std::exception& e){
                std::fprintf(log,"BENCHMARK PRESSURE FAILED %s\n",e.what());
            }
            std::fclose(pressure_csv);
        }
        std::fprintf(log,"BENCHMARK COMPLETE\n");
    }catch(const std::exception& e){std::fprintf(log,"BENCHMARK FAILED %s\n",e.what());rc=1;}
    std::fclose(csv);std::fclose(log);
    screen.message(rc?"BENCHMARK FAILED":"BENCHMARK COMPLETE","ACTUAL GXM COMMANDS AND FENCES",
        "CSV AND GXM.LOG IN VITA-RECOMP-BENCH","EXITING");
    sceDisplayWaitVblankStart();
    sceKernelDelayThread(2000000);
    sceDisplaySetFrameBuf(nullptr,SCE_DISPLAY_SETBUF_NEXTFRAME);sceDisplayWaitVblankStart();
    sceKernelFreeMemBlock(id);return rc;
}
