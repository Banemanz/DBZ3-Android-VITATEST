#include "self_test.hpp"
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <cstdio>
#include <cstdint>

// Asset-free hardware probe; not a game executable. Green shows successful
// runtime tests, red failure, amber failure to save the diagnostic log.
int main() {
    static_assert(sizeof(void*)==4,"Vita probe must use a 32-bit ABI");
    sceIoMkdir("ux0:data/vita-recomp-probe",0777);
    FILE* log=std::fopen("ux0:data/vita-recomp-probe/probe.log","w");
    const int failed=run_vita_self_tests(log?log:stdout);
    bool saved=false;
    if(log) saved=std::fclose(log)==0;
    // 960x544 RGBA framebuffer, rounded to CDRAM allocation granularity.
    constexpr unsigned width=960,height=544;
    const SceUID block=sceKernelAllocMemBlock("probe-fb",SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,2*1024*1024,nullptr);
    void* address=nullptr;
    if(block>=0 && sceKernelGetMemBlockBase(block,&address)>=0) {
        auto* pixels=static_cast<uint32_t*>(address);
        const uint32_t color=failed?0xff4040b0u:!saved?0xff2080d0u:0xff45902cu;
        for(unsigned y=0;y<height;++y)
            for(unsigned x=0;x<width;++x)
                pixels[y*width+x]=(x>24&&x<width-24&&y>24&&y<height-24)?color:0xff171717u;
        SceDisplayFrameBuf fb{};
        fb.size=sizeof(fb);fb.base=address;fb.pitch=width;
        fb.pixelformat=SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;fb.width=width;fb.height=height;
        if(sceDisplaySetFrameBuf(&fb,SCE_DISPLAY_SETBUF_NEXTFRAME)>=0) {
            // Remain visible for up to 20 seconds. CROSS or START exits.
            for(unsigned i=0;i<1200;++i) {
                SceCtrlData pad{};
                sceCtrlPeekBufferPositive(0,&pad,1);
                if(pad.buttons&(SCE_CTRL_CROSS|SCE_CTRL_START)) break;
                sceDisplayWaitVblankStart();
            }
        }
        // Let the OS reclaim the still-presented buffer during process exit.
    }
    sceKernelExitProcess(failed?1:0);
    return failed?1:0;
}
