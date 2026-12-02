// Native fallback for unmodified MPEG/ADX files in the existing install.
// Decoder and PCM operate outside the presentation thread. No title assets,
// guest lifecycle hooks, or user-required transcode.
#include "vita_recomp/movie_pipeline.hpp"
#include "vita_recomp/movie_pixels.hpp"
#include "vita_recomp/movie_queue.hpp"
#include "vita_recomp/render_core.hpp"
#include <psp2/audioout.h>
#include <psp2/ctrl.h>
#include <psp2/gxm.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <array>
#include <atomic>
#include <cstdio>
#include <memory>
#include <thread>
namespace vita_recomp {
namespace {
constexpr unsigned block_frames=1024;
struct MovieVideo {
    SceUID uid=-1;uint8_t* data=nullptr;bool mapped=false;
    unsigned w=0,h=0;bool rgba=false;int64_t pts=0;
    static constexpr unsigned capacity=4*1024*1024;
    bool allocate(){
        uid=sceKernelAllocMemBlock("sfd-yuv",SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,capacity,nullptr);
        void* ptr=nullptr;
        if(uid<0||sceKernelGetMemBlockBase(uid,&ptr)<0)return false;
        data=static_cast<uint8_t*>(ptr);
        mapped=sceGxmMapMemory(data,capacity,SCE_GXM_MEMORY_ATTRIB_READ)>=0;
        return mapped;
    }
    void unmap(){if(mapped&&sceGxmUnmapMemory(data)>=0)mapped=false;}
    ~MovieVideo(){if(mapped)sceGxmUnmapMemory(data);if(uid>=0)sceKernelFreeMemBlock(uid);}
};
struct MovieAudio { std::array<int16_t,block_frames*2> pcm{};unsigned rate=0;int64_t pts=0; };
bool wait_until(uint64_t start,int64_t pts,const std::atomic<bool>& stop){
    const uint64_t due=start+uint64_t(std::max<int64_t>(0,pts));
    while(!stop.load(std::memory_order_acquire)){
        auto now=uint64_t(sceKernelGetSystemTimeWide());if(now>=due)return true;
        sceKernelDelayThread(unsigned(std::min<uint64_t>(due-now,4000)));
    }
    return false;
}
}
bool run_native_sfd(const char* path,void* framebuffer,FILE* log){
    std::unique_ptr<void,decltype(&vita_movie_close)> decoder(vita_movie_open(path),vita_movie_close);
    if(!decoder){if(log)std::fprintf(log,"SFD NATIVE open failed: %s\n",vita_movie_last_error());return false;}
    try{
        std::array<MovieVideo,3> video;
        render::GxmBackend graphics(framebuffer,false,log);
        graphics.prepare_native_movie();
        for(auto& v:video)if(!v.allocate())return false;
        std::array<MovieAudio,16> audio{};
        MovieBufferQueue<3> vq;
        MovieBufferQueue<16> aq;
        std::atomic<bool> stop{false};
        std::atomic<int> status{0};
        std::atomic<bool> eof{false};
        std::atomic<unsigned> audio_written{0},audio_errors{0};
        std::thread producer,sink;
        struct Join {
            std::atomic<bool>& stop;MovieBufferQueue<3>& vq;MovieBufferQueue<16>& aq;
            std::thread& p;std::thread& a;
            ~Join(){stop.store(true,std::memory_order_release);vq.stop();aq.stop();if(p.joinable())p.join();if(a.joinable())a.join();}
        } join{stop,vq,aq,producer,sink};
        // Give the two independent workers a short bounded prebuffer.
        const auto start=uint64_t(sceKernelGetSystemTimeWide())+150000;
        unsigned decoded=0,nv12=0,rgba=0;uint64_t decode_us=0,pack_us=0;
        producer=std::thread([&]{
            sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(),SCE_KERNEL_CPU_MASK_USER_ALL);
            MovieTimeline timeline;int64_t last_video=0,last_audio=0;unsigned used=0,rate=0;
            MovieAudio pending{};
            auto publish_audio=[&]{
                auto slot=aq.acquire();if(!slot)return false;
                audio[*slot]=pending;
                bool ok=aq.publish(*slot);used=0;pending={};return ok;
            };
            try{
                while(!stop.load(std::memory_order_acquire)){
                    VitaMovieFrame f{};auto t=sceKernelGetSystemTimeWide();
                    int r=vita_movie_next(decoder.get(),&f);decode_us+=sceKernelGetSystemTimeWide()-t;
                    if(r<=0){status=r;eof=(r==0);break;}
                    if(f.kind==2){
                        if(!native_movie_audio_rate(f.rate)||(rate&&rate!=f.rate)){++audio_errors;status=-1;break;}
                        rate=f.rate;
                        unsigned offset=0;
                        while(offset<f.samples&&!stop.load(std::memory_order_acquire)){
                            if(!used){pending.rate=rate;pending.pts=timeline.relative(
                                offset?INT64_MIN:f.pts_us,last_audio,last_audio?int64_t(block_frames)*1000000/rate:0);}
                            unsigned n=std::min(block_frames-used,f.samples-offset);
                            if(!movie_pcm_stereo(f,offset,n,pending.pcm.data()+2*used)){status=-1;stop=true;break;}
                            offset+=n;used+=n;
                            if(used==block_frames){last_audio=pending.pts;if(!publish_audio()){status=-1;stop=true;break;}}
                        }
                        continue;
                    }
                    if(f.kind!=1){status=-1;break;}
                    auto slot=vq.acquire();if(!slot)break;
                    auto& v=video[*slot];t=sceKernelGetSystemTimeWide();
                    if(pack_nv12(f,v.data,v.capacity)){v.w=f.width;v.h=f.height;v.rgba=false;++nv12;}
                    else if(movie_pixels(f,reinterpret_cast<uint32_t*>(v.data),960,960,544)){v.w=960;v.h=544;v.rgba=true;++rgba;}
                    else{vq.abandon(*slot);status=-1;break;}
                    pack_us+=sceKernelGetSystemTimeWide()-t;
                    v.pts=timeline.relative(f.pts_us,last_video,decoded?(f.duration_us>0?f.duration_us:33333):0);
                    last_video=v.pts;++decoded;
                    if(!vq.publish(*slot))break;
                }
                if(used&&!stop.load()){last_audio=pending.pts;(void)publish_audio();}
            }catch(...){status=-1;}
            vq.finish();aq.finish();
        });
        sink=std::thread([&]{
            sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(),SCE_KERNEL_CPU_MASK_USER_ALL);
            int port=-1;bool first=true;
            while(!stop.load(std::memory_order_acquire)){
                auto slot=aq.take();
                if(!slot){if(aq.drained())break;sceKernelDelayThread(2000);continue;}
                const auto& sample=audio[*slot];
                if(first){
                    port=sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM,block_frames,sample.rate,SCE_AUDIO_OUT_MODE_STEREO);
                    first=false;
                    if(port<0){++audio_errors;aq.release(*slot);aq.stop();break;}
                    if(!wait_until(start,sample.pts,stop)){aq.release(*slot);break;}
                }
                if(sceAudioOutOutput(port,sample.pcm.data())<0){++audio_errors;aq.release(*slot);aq.stop();break;}
                ++audio_written;aq.release(*slot);
            }
            if(port>=0)sceAudioOutReleasePort(port);
        });
        unsigned shown=0;bool cancelled=false;
        while(!stop.load(std::memory_order_acquire)){
            SceCtrlData pad{};sceCtrlPeekBufferPositive(0,&pad,1);
            if(pad.buttons&(SCE_CTRL_CIRCLE|SCE_CTRL_START)){cancelled=true;break;}
            auto slot=vq.take();
            if(!slot){if(vq.drained())break;sceKernelDelayThread(2000);continue;}
            const auto& v=video[*slot];
            // Wait in small chunks so cancellation remains responsive.
            while(uint64_t(sceKernelGetSystemTimeWide())<start+uint64_t(v.pts)&&!stop.load()){
                sceCtrlPeekBufferPositive(0,&pad,1);
                if(pad.buttons&(SCE_CTRL_CIRCLE|SCE_CTRL_START)){cancelled=true;break;}
                sceKernelDelayThread(2000);
            }
            if(cancelled||stop.load()){vq.release(*slot);break;}
            if(v.rgba)graphics.present_native_movie_rgba(v.data,v.w,v.h);
            else graphics.present_native_movie(v.data,v.w,v.h);
            graphics.wait_gpu();
            vq.release(*slot);++shown;
        }
        // EOF drains audio naturally; user cancellation aborts both.
        if(cancelled||status<0||stop.load()){stop=true;vq.stop();aq.stop();}
        if(producer.joinable())producer.join();
        if(sink.joinable())sink.join();
        graphics.wait_gpu();for(auto& v:video)v.unmap();
        if(log)std::fprintf(log,"SFD NATIVE frames=%u decoded=%u nv12=%u rgba=%u pcm=%u errors=%u decode_us=%llu pack_us=%llu status=%d cancel=%u\n",
            shown,decoded,nv12,rgba,audio_written.load(),audio_errors.load(),
            (unsigned long long)decode_us,(unsigned long long)pack_us,status.load(),unsigned(cancelled));
        return cancelled||(shown>0&&eof.load()&&status==0&&audio_errors.load()==0&&vq.drained()&&aq.drained());
    }catch(const std::exception& e){if(log)std::fprintf(log,"SFD NATIVE failed %s\n",e.what());return false;}
}
}
