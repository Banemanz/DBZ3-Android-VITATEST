// Native AVC/AAC testing route for owner-prepared MPEG-4 media.
// No guest player lifecycle or original asset substitution is assumed.
#include "vita_recomp/render_core.hpp"
#include "vita_recomp/movie_pixels.hpp"
#include <psp2/avplayer.h>
#include <psp2/audioout.h>
#include <psp2/ctrl.h>
#include <psp2/gxm.h>
#include <psp2/sysmodule.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <algorithm>
#include <stdexcept>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <mutex>
#include <thread>
#include <array>
#include <cstdio>
namespace vita_recomp {
namespace {
struct MovieMemory {
    struct Buffer {void* data=nullptr;SceUID uid=-1;size_t bytes=0;};
    std::mutex lock;
    std::array<Buffer,16> buffers{};
    static void* allocate(void*,uint32_t alignment,uint32_t bytes){
        if(!bytes||bytes>16u*1024*1024||!alignment||(alignment&(alignment-1)))return nullptr;
        return memalign(std::max<uint32_t>(alignment,sizeof(void*)),bytes);
    }
    static void deallocate(void*,void* p){std::free(p);}
    static void* frame(void* arg,uint32_t alignment,uint32_t size){
        auto& self=*static_cast<MovieMemory*>(arg);
        if(!size||size>8u*1024*1024||alignment>256u*1024)return nullptr;
        std::lock_guard guard(self.lock);
        for(auto& b:self.buffers)if(!b.data){
            const uint32_t bytes=(size+262143u)&~262143u;
            const auto uid=sceKernelAllocMemBlock("native-avc",SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,bytes,nullptr);
            if(uid<0)return nullptr;
            void* data=nullptr;
            if(sceKernelGetMemBlockBase(uid,&data)<0||sceGxmMapMemory(data,bytes,SCE_GXM_MEMORY_ATTRIB_READ)<0){
                sceKernelFreeMemBlock(uid);return nullptr;
            }
            b={data,uid,bytes};return data;
        }
        return nullptr;
    }
    static void unframe(void* arg,void* data){
        auto& self=*static_cast<MovieMemory*>(arg);
        std::lock_guard guard(self.lock);
        for(auto& b:self.buffers)if(b.data&&b.data==data){
            sceGxmUnmapMemory(b.data);sceKernelFreeMemBlock(b.uid);b={};return;
        }
    }
    bool contains(const void* p,size_t bytes){
        std::lock_guard guard(lock);
        const uintptr_t ptr=reinterpret_cast<uintptr_t>(p);
        for(const auto& b:buffers)if(b.data){
            const uintptr_t base=reinterpret_cast<uintptr_t>(b.data);
            if(ptr>=base&&ptr-base<=b.bytes&&bytes<=b.bytes-(ptr-base))return true;
        }
        return false;
    }
    ~MovieMemory(){for(auto& b:buffers)if(b.data){sceGxmUnmapMemory(b.data);sceKernelFreeMemBlock(b.uid);}}
};
}
bool run_hardware_movie_on(const char* path,render::GxmBackend& graphics,FILE* log){
    // Renderer owns synchronous GXM presentation. The native decoder's
    // borrowed frame is never sampled after the next getVideoData call.
    const int module=sceSysmoduleLoadModule(SCE_SYSMODULE_AVPLAYER);
    if(module<0){if(log)std::fprintf(log,"AVPLAYER module failed %08x\n",unsigned(module));return false;}
    bool success=false;
    try {
        graphics.wait_gpu();
        MovieMemory memory;
        SceAvPlayerInitData config{};
        config.memoryReplacement={&memory,MovieMemory::allocate,MovieMemory::deallocate,MovieMemory::frame,MovieMemory::unframe};
        config.basePriority=0xa0;config.numOutputVideoFrameBuffers=3;config.autoStart=SCE_TRUE;
        const auto player=sceAvPlayerInit(&config);
        if(player<0)throw std::runtime_error("sceAvPlayerInit");
        struct PlayerClose{SceAvPlayerHandle p;~PlayerClose(){sceAvPlayerStop(p);sceAvPlayerClose(p);}} close{player};
        if(sceAvPlayerAddSource(player,path)<0)throw std::runtime_error("sceAvPlayerAddSource");
        sceAvPlayerSetLooping(player,SCE_FALSE);
        std::atomic<bool> stop{false};std::atomic<unsigned> audio_frames{0},audio_errors{0};
        std::mutex api;
        // Audio calls are serialized with native video frame acquisition;
        // blocking PCM output uses a private copied block off the render core.
        std::thread audio([&]{
            int port=-1,frames=0,channels=0;
            std::array<int16_t,8192> pcm{};
            while(!stop.load(std::memory_order_acquire)){
                SceAvPlayerFrameInfo frame{};
                bool valid=false,invalid=false;
                int count=0,ch=0;
                {
                    std::lock_guard guard(api);
                    if(sceAvPlayerGetAudioData(player,&frame)){
                        const auto& a=frame.details.audio;
                        if((a.channelCount==1||a.channelCount==2)&&a.sampleRate==48000&&frame.pData&&
                           a.size&&a.size<=sizeof(pcm)&&a.size%(a.channelCount*2)==0){
                            count=int(a.size/(a.channelCount*2));ch=a.channelCount;
                            if(count<=4096&&count%64==0){std::memcpy(pcm.data(),frame.pData,a.size);valid=true;}
                        }
                        invalid=!valid;
                    }
                }
                if(invalid){++audio_errors;break;}
                if(!valid){sceKernelDelayThread(2000);continue;}
                if(port<0||frames!=count||channels!=ch){
                    if(port>=0)sceAudioOutReleasePort(port);
                    port=sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN,count,48000,
                        ch==1?SCE_AUDIO_OUT_MODE_MONO:SCE_AUDIO_OUT_MODE_STEREO);
                    frames=count;channels=ch;
                    if(port<0){++audio_errors;break;}
                }
                if(sceAudioOutOutput(port,pcm.data())<0){++audio_errors;break;}
                ++audio_frames;
            }
            if(port>=0)sceAudioOutReleasePort(port);
        });
        struct Join {std::atomic<bool>& stop;std::thread& audio;~Join(){stop.store(true,std::memory_order_release);if(audio.joinable())audio.join();}} join{stop,audio};
        uint32_t previous=0;
        unsigned video=0;bool cancelled=false,completed=false;uint64_t start=sceKernelGetSystemTimeWide(),last_frame=start,pts=0;
        for(;;){
            SceCtrlData pad{};sceCtrlPeekBufferPositive(0,&pad,1);
            if((pad.buttons&~previous)&(SCE_CTRL_CIRCLE|SCE_CTRL_START)){cancelled=true;break;}
            previous=pad.buttons;
            bool got=false,active=false;
            {
                std::lock_guard guard(api);
                active=sceAvPlayerIsActive(player);
                SceAvPlayerFrameInfo frame{};
                if(sceAvPlayerGetVideoData(player,&frame)){
                    const auto& v=frame.details.video;
                    if(v.width!=640||v.height!=480||!memory.contains(frame.pData,640u*480u*3u/2u))
                        throw std::runtime_error("unexpected AVPlayer NV12 layout; prepare 640x480 media");
                    // Avoid device-specific multi-plane GXM stride/CSC
                    // interpretation. AvPlayer's verified 640x480 NV12 has
                    // tightly packed interleaved chroma after its luma plane.
                    const auto* yy=static_cast<const uint8_t*>(frame.pData);
                    const auto* uv=yy+size_t(v.width)*v.height;
                    std::vector<uint8_t> u(size_t(v.width)*v.height/4),q(u.size());
                    for(size_t i=0;i<u.size();++i){u[i]=uv[2*i];q[i]=uv[2*i+1];}
                    VitaMovieFrame f{};f.kind=1;f.width=v.width;f.height=v.height;
                    f.plane[0]=yy;f.plane[1]=u.data();f.plane[2]=q.data();
                    f.stride[0]=v.width;f.stride[1]=f.stride[2]=v.width/2;
                    render::RenderPixels rgb(480*272);
                    if(!movie_pixels(f,rgb.data(),480,480,272))throw std::runtime_error("native AVC RGB conversion");
                    graphics.present_native_movie_color(std::make_shared<const render::Texture>(480,272,std::move(rgb)));
                    pts=frame.timeStamp;++video;got=true;last_frame=sceKernelGetSystemTimeWide();
                }
            }
            if(!got){
                const auto now=sceKernelGetSystemTimeWide();
                if(video&&!active){completed=true;break;}
                if(now-last_frame>5000000)break;
                sceKernelDelayThread(2000);
            }
        }
        stop.store(true,std::memory_order_release);
        if(audio.joinable())audio.join();
        success=cancelled||(video>0&&completed&&audio_errors.load()==0);
        if(log)std::fprintf(log,"AVPLAYER AVC/NV12 frames=%u pcm_blocks=%u audio_errors=%u pts_ms=%llu wall_us=%llu result=%u\n",video,audio_frames.load(),audio_errors.load(),
            (unsigned long long)pts,(unsigned long long)(sceKernelGetSystemTimeWide()-start),unsigned(success));
    }catch(const std::exception& e){if(log)std::fprintf(log,"AVPLAYER FAILED %s\n",e.what());}
    sceSysmoduleUnloadModule(SCE_SYSMODULE_AVPLAYER);
    return success;
}
bool run_hardware_movie(const char* path,void* menu,FILE* log){
    render::GxmBackend graphics(menu,false,log);graphics.prepare_native_movie();
    return run_hardware_movie_on(path,graphics,log);
}

}
