// Optional standalone owner-media diagnostic, not a guest player hook.
#include "vita_recomp/movie_codec.hpp"
#include "vita_recomp/movie_pixels.hpp"
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <cstdio>
#include <memory>
namespace vita_recomp {
void run_movie_probe(const char* path,const SceDisplayFrameBuf& menu,FILE* log){
    std::unique_ptr<void,decltype(&vita_movie_close)> decoder(vita_movie_open(path),vita_movie_close);
    if(!decoder){if(log)std::fprintf(log,"NATIVE MOVIE open failed\n");return;}
    SceUID blocks[2]{-1,-1};void* bases[2]{};
    bool allocated=true;
    for(unsigned n=0;n<2;++n){
        blocks[n]=sceKernelAllocMemBlock("native-movie",SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,3*1024*1024,nullptr);
        if(blocks[n]<0||sceKernelGetMemBlockBase(blocks[n],&bases[n])<0){allocated=false;break;}
    }
    uint64_t start=sceKernelGetProcessTimeWide(),decode=0,pixels=0;
    unsigned frames=0;uint64_t samples=0;int status=0;bool shown=false;
    // Unpaced, deliberately video-only performance probe. No claims about
    // A/V synchronization or guest completion callbacks.
    if(allocated){
        VitaMovieFrame frame{};
        for(;;){
            SceCtrlData pad{};sceCtrlPeekBufferPositive(0,&pad,1);
            if(pad.buttons&(SCE_CTRL_CIRCLE|SCE_CTRL_START))break;
            auto t=sceKernelGetProcessTimeWide();
            status=vita_movie_next(decoder.get(),&frame);
            decode+=sceKernelGetProcessTimeWide()-t;
            if(status<=0)break;
            if(frame.kind==2){samples+=frame.samples;continue;}
            auto n=frames&1u;t=sceKernelGetProcessTimeWide();
            if(!movie_pixels(frame,static_cast<uint32_t*>(bases[n]),menu.pitch,menu.width,menu.height)){status=-1;break;}
            pixels+=sceKernelGetProcessTimeWide()-t;
            auto fb=menu;fb.base=bases[n];
            if(sceDisplaySetFrameBuf(&fb,SCE_DISPLAY_SETBUF_NEXTFRAME)<0){status=-1;break;}
            shown=true;
            if(sceDisplayWaitVblankStart()<0){status=-1;break;}
            ++frames;
        }
    }
    if(log)std::fprintf(log,"NATIVE MOVIE video=%u audio_samples=%llu decode_us=%llu convert_us=%llu wall_us=%llu status=%d allocated=%d (unpaced/no audio output)\n",
        frames,(unsigned long long)samples,(unsigned long long)decode,(unsigned long long)pixels,
        (unsigned long long)(sceKernelGetProcessTimeWide()-start),status,int(allocated));
    // Never free a buffer still being scanned out. A failed handoff retains
    // the two blocks until process exit instead of risking a dangling display.
    bool safe=!shown;
    if(shown&&sceDisplaySetFrameBuf(&menu,SCE_DISPLAY_SETBUF_NEXTFRAME)>=0&&sceDisplayWaitVblankStart()>=0){
        SceDisplayFrameBuf active{};active.size=sizeof(active);
        safe=sceDisplayGetFrameBuf(&active,SCE_DISPLAY_SETBUF_IMMEDIATE)>=0&&active.base==menu.base;
    }
    if(safe){for(auto b:blocks)if(b>=0)sceKernelFreeMemBlock(b);}
    else if(log)std::fprintf(log,"NATIVE MOVIE display handoff not verified; retaining buffers\n");
}
}
