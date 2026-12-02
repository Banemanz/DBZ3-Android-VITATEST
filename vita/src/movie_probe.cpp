// Optional standalone owner-media diagnostic, not a guest player hook.
#include "vita_recomp/movie_codec.hpp"
#include "vita_recomp/movie_pixels.hpp"
#include "vita_recomp/movie_queue.hpp"
#include <thread>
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
    SceUID blocks[3]{-1,-1,-1};void* bases[3]{};
    bool allocated=true;
    for(unsigned n=0;n<3;++n){
        blocks[n]=sceKernelAllocMemBlock("native-movie",SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,3*1024*1024,nullptr);
        if(blocks[n]<0||sceKernelGetMemBlockBase(blocks[n],&bases[n])<0){allocated=false;break;}
    }
    uint64_t start=sceKernelGetProcessTimeWide(),decode=0,pixels=0;
    unsigned frames=0;uint64_t samples=0;int status=0;bool shown=false;
    // Unpaced video throughput probe. Decoder and color conversion are
    // isolated on a native producer; the display consumer alone handles
    // controls and vblank. No decoder-owned plane crosses its next call.
    if(allocated){
        MovieBufferQueue<3> queue;
        std::thread worker;
        try{
            worker=std::thread([&]{
                sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(),SCE_KERNEL_CPU_MASK_USER_ALL);
                try{
                    VitaMovieFrame frame{};
                    while(!queue.stopped()){
                        auto t=sceKernelGetProcessTimeWide();
                        status=vita_movie_next(decoder.get(),&frame);
                        decode+=sceKernelGetProcessTimeWide()-t;
                        if(status<=0)break;
                        if(frame.kind==2){samples+=frame.samples;continue;}
                        auto slot=queue.acquire();if(!slot)break;
                        t=sceKernelGetProcessTimeWide();
                        if(!movie_pixels(frame,static_cast<uint32_t*>(bases[*slot]),menu.pitch,menu.width,menu.height)){
                            status=-1;queue.abandon(*slot);break;
                        }
                        pixels+=sceKernelGetProcessTimeWide()-t;
                        if(!queue.publish(*slot))break;
                    }
                }catch(...){status=-1;}
                queue.finish();
            });
        }catch(...){allocated=false;status=-1;}
        std::optional<unsigned> front;
        bool display_error=false;
        if(worker.joinable()){
            for(;;){
                SceCtrlData pad{};sceCtrlPeekBufferPositive(0,&pad,1);
                if(pad.buttons&(SCE_CTRL_CIRCLE|SCE_CTRL_START))break;
                auto slot=queue.take();
                if(!slot){if(queue.drained())break;sceKernelDelayThread(2000);continue;}
                auto fb=menu;fb.base=bases[*slot];
                if(sceDisplaySetFrameBuf(&fb,SCE_DISPLAY_SETBUF_NEXTFRAME)<0){display_error=true;break;}
                shown=true;
                if(sceDisplayWaitVblankStart()<0){display_error=true;break;}
                // Both old and new buffers stay held across the vblank.
                // Check the real active framebuffer before returning the old.
                SceDisplayFrameBuf active{};active.size=sizeof(active);
                if(sceDisplayGetFrameBuf(&active,SCE_DISPLAY_SETBUF_IMMEDIATE)<0||active.base!=fb.base){display_error=true;break;}
                if(front)queue.release(*front);
                front=slot;++frames;
            }
            queue.stop();worker.join();
            if(display_error)status=-1;
        }
    }
    if(log)std::fprintf(log,"NATIVE MOVIE video=%u audio_samples=%llu decode_us=%llu convert_us=%llu wall_us=%llu status=%d allocated=%d (three-buffer overlapped decode/present, unpaced/no audio output)\n",
        frames,(unsigned long long)samples,(unsigned long long)decode,(unsigned long long)pixels,
        (unsigned long long)(sceKernelGetProcessTimeWide()-start),status,int(allocated));
    // Never free a buffer still being scanned out. A failed handoff retains
    // the three blocks until process exit instead of risking a dangling display.
    bool safe=!shown;
    if(shown&&sceDisplaySetFrameBuf(&menu,SCE_DISPLAY_SETBUF_NEXTFRAME)>=0&&sceDisplayWaitVblankStart()>=0){
        SceDisplayFrameBuf active{};active.size=sizeof(active);
        safe=sceDisplayGetFrameBuf(&active,SCE_DISPLAY_SETBUF_IMMEDIATE)>=0&&active.base==menu.base;
    }
    if(safe){for(auto b:blocks)if(b>=0)sceKernelFreeMemBlock(b);}
    else if(log)std::fprintf(log,"NATIVE MOVIE display handoff not verified; retaining buffers\n");
}
}
