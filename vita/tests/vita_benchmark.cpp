// Asset-free actual GXM benchmark. No original executable or media.
#include "vita_recomp/render_core.hpp"
#include "vita_recomp/screen.hpp"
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
    std::fprintf(log,"M58 BENCHMARK clocks_mhz arm=%d gpu=%d bus=%d xbar=%d memory_rc=%08x user=%u cdram=%u phycont=%u\n",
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
        }
        std::fprintf(log,"BENCHMARK BASELINE COMPLETE\n");
        if(FILE* pressure_csv=std::fopen("ux0:data/vita-recomp-bench/benchmark-pressure.csv","w")){
            std::setvbuf(pressure_csv,nullptr,_IOLBF,0);
            try{
                Pressure pressure;pressure.blocks.reserve(32);pressure.reserve(log);
                GxmBackend backend(framebuffer,false,log);
                backend.benchmark_native(pressure_csv);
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
