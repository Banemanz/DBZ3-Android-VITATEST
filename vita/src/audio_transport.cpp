#include "vita_recomp/audio_transport.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#ifdef __vita__
#include <psp2/audioout.h>
#endif

namespace vita_recomp {
namespace {
// A single checked page-wise read supports fragmented guest allocations.
// Quantization is round-to-nearest, ties away from zero (old lround).
[[maybe_unused]] int16_t quantize(float x){
    const float scaled=std::clamp(x,-1.f,1.f)*32767.f;
    int32_t n=int32_t(scaled);
    const float fraction=scaled-float(n);
    return int16_t(n+(fraction>=0.5f)-(fraction<=-0.5f));
}
#if defined(__ARM_NEON)
float32x4_t plane(const uint32_t* p){
    auto bits=vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_u32(vld1q_u32(p))));
    auto bad=vceqq_u32(vandq_u32(bits,vdupq_n_u32(0x7f800000)),vdupq_n_u32(0x7f800000));
    auto f=vreinterpretq_f32_u32(vbicq_u32(bits,bad));
    return vmaxq_f32(vdupq_n_f32(-1),vminq_f32(vdupq_n_f32(1),f));
}
int16x4_t quantize4(float32x4_t x){
    x=vmulq_n_f32(vmaxq_f32(vdupq_n_f32(-1),vminq_f32(vdupq_n_f32(1),x)),32767.f);
    auto n=vcvtq_s32_f32(x);
    auto f=vsubq_f32(x,vcvtq_f32_s32(n));
    // Comparisons yield all-ones masks; subtract positive tie mask,
    // add negative tie mask. No approximate reciprocal or fast math.
    n=vsubq_s32(n,vreinterpretq_s32_u32(vcgeq_f32(f,vdupq_n_f32(.5f))));
    n=vaddq_s32(n,vreinterpretq_s32_u32(vcleq_f32(f,vdupq_n_f32(-.5f))));
    return vmovn_s32(n);
}
#endif
}
AudioTransport::Frame AudioTransport::decode(const GuestMemory& m,uint32_t p){
    alignas(16) std::array<uint32_t,6*samples> raw;
    m.check_read(p,sizeof(raw),4);
    m.read(p,raw.data(),sizeof(raw));
    Frame out{};
    // A large fraction of startup/movie blocks contain signed zeros.
    // The guest stores float bits big-endian; only the five mixed planes
    // matter. Preserve the independent oracle for all other values.
    bool silent=true;
    for(unsigned ch:{0u,1u,2u,4u,5u}){
        const auto* p=raw.data()+ch*samples;
        for(unsigned i=0;i<samples;++i)if(__builtin_bswap32(p[i])&0x7fffffffu){silent=false;break;}
        if(!silent)break;
    }
    if(silent)return out;
#if defined(__ARM_NEON)
    for(unsigned i=0;i<samples;i+=4){
        auto center=vmulq_n_f32(plane(raw.data()+2*samples+i),0.70710678f);
        auto left=vaddq_f32(vaddq_f32(plane(raw.data()+i),center),vmulq_n_f32(plane(raw.data()+4*samples+i),0.70710678f));
        auto right=vaddq_f32(vaddq_f32(plane(raw.data()+samples+i),center),vmulq_n_f32(plane(raw.data()+5*samples+i),0.70710678f));
        int16x4x2_t stereo{{quantize4(vmulq_n_f32(left,0.58578644f)),quantize4(vmulq_n_f32(right,0.58578644f))}};
        vst2_s16(out.data()+i*2,stereo);
    }
#else
    auto sample=[&](unsigned channel,unsigned i){
        uint32_t bits=__builtin_bswap32(raw[channel*samples+i]);
        float f;std::memcpy(&f,&bits,4);
        return std::isfinite(f)?std::clamp(f,-1.0f,1.0f):0.0f;
    };
    for(unsigned i=0;i<samples;++i){
        const auto center=sample(2,i)*0.70710678f;
        out[i*2]=quantize((sample(0,i)+center+sample(4,i)*0.70710678f)*0.58578644f);
        out[i*2+1]=quantize((sample(1,i)+center+sample(5,i)*0.70710678f)*0.58578644f);
    }
#endif
    return out;
}
bool AudioTransport::enable_manual_output(){
    if(running_.load()||output_.joinable())return false;
    manual_=true;return true;
}
bool AudioTransport::start(){
    if(running_.load())return true;
    if(output_.joinable())return false; // failed native sink, explicit failure
    if(manual_){running_.store(true);return true;}
#ifdef __vita__
    port_=sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN,samples*output_batch,48000,SCE_AUDIO_OUT_MODE_STEREO);
    if(port_<0)return false;
    int volume[2]={SCE_AUDIO_VOLUME_0DB,SCE_AUDIO_VOLUME_0DB};
    if(sceAudioOutSetVolume(port_,SceAudioOutChannelFlag(SCE_AUDIO_VOLUME_FLAG_L_CH|SCE_AUDIO_VOLUME_FLAG_R_CH),volume)<0){
        sceAudioOutReleasePort(port_);port_=-1;return false;
    }
    running_.store(true);
    try{output_=std::thread([this]{output_loop();});}
    catch(...){running_.store(false);sceAudioOutReleasePort(port_);port_=-1;return false;}
    return true;
#else
    return false;
#endif
}
void AudioTransport::stop() noexcept {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        running_.store(false);
    }
    submitted_event_.notify_all();
    if(output_.joinable())output_.join();
#ifdef __vita__
    if(port_>=0)sceAudioOutReleasePort(port_);
#endif
    port_=-1;
    std::lock_guard<std::mutex> lock(mutex_);clients_.clear();
}
uint32_t AudioTransport::add_client(){
    std::lock_guard<std::mutex> lock(mutex_);
    if(!running_.load()||clients_.size()>=client_limit||next_>UINT16_MAX)return 0;
    auto handle=0x41550000u|next_++;
    clients_.try_emplace(handle);
    return handle;
}
bool AudioTransport::remove_client(uint32_t h){
    std::lock_guard<std::mutex> lock(mutex_);return clients_.erase(h)!=0;
}
bool AudioTransport::registered(uint32_t h)const{
    std::lock_guard<std::mutex> lock(mutex_);return clients_.count(h)!=0;
}
bool AudioTransport::ready(uint32_t h)const{
    std::lock_guard<std::mutex> lock(mutex_);auto i=clients_.find(h);
    return running_.load()&&i!=clients_.end()&&i->second.size()<queue_limit;
}
size_t AudioTransport::queued(uint32_t h)const{
    std::lock_guard<std::mutex> lock(mutex_);auto i=clients_.find(h);
    return i==clients_.end()?0:i->second.size();
}
uint32_t AudioTransport::submissions(uint32_t h)const{
    std::lock_guard<std::mutex> lock(mutex_);auto i=clients_.find(h);
    return i==clients_.end()?0:i->second.submissions;
}
AudioTransport::Submit AudioTransport::submit(uint32_t h,const GuestMemory& m,uint32_t p){
    // Guest reads happen outside the audio queue mutex. Only the guest
    // execution token can register, unregister and submit.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto i=clients_.find(h);
        if(i==clients_.end())return Submit::invalid;
        if(!running_.load())return Submit::unavailable;
        if(i->second.size()>=queue_limit)return Submit::full;
    }
    auto frame=decode(m,p);
    std::lock_guard<std::mutex> lock(mutex_);
    auto i=clients_.find(h);
    if(i==clients_.end())return Submit::invalid;
    if(!running_.load())return Submit::unavailable;
    if(i->second.size()>=queue_limit)return Submit::full;
    i->second.push(frame);
    submitted_event_.notify_one();
    submitted_.fetch_add(1,std::memory_order_relaxed);
    if(std::any_of(frame.begin(),frame.end(),[](int16_t s){return s!=0;}))nonzero_.fetch_add(1,std::memory_order_relaxed);
    return Submit::ok;
}
unsigned AudioTransport::mix_into(Frame* frames,unsigned count){
    // Consume consecutive guest blocks with a single lock acquisition.
    // Saturate once per sample after all client contributions, preserving
    // the old mix order and zero-filling only the genuinely empty blocks.
    std::array<std::array<int32_t,samples*2>,output_batch> sums;
    std::array<unsigned,output_batch> contributors{};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for(auto& [handle,queue]:clients_){
            (void)handle;
            for(unsigned n=0;n<count&&!queue.empty();++n){
                auto& c=contributors[n];
                if(!c)frames[n]=queue.front();
                else {
                    const auto& second=queue.front();
                    auto& sum=sums[n];
                    if(c==1)for(unsigned i=0;i<frames[n].size();++i)sum[i]=int32_t(frames[n][i])+second[i];
                    else for(unsigned i=0;i<frames[n].size();++i)sum[i]+=second[i];
                }
                ++c;queue.pop();
            }
        }
    }
    unsigned filled=0;
    for(unsigned n=0;n<count;++n){
        const unsigned c=contributors[n];
        if(!c){frames[n].fill(0);continue;}
        ++filled;
        if(c==1)continue;
        auto& out=frames[n];
        for(unsigned i=0;i<out.size();++i){
            out[i]=int16_t(std::clamp(sums[n][i],-32768,32767));
        }
    }
    if(filled)mixed_.fetch_add(filled,std::memory_order_relaxed);
    if(count>filled)underruns_.fetch_add(count-filled,std::memory_order_relaxed);
    return filled;
}
AudioTransport::Frame AudioTransport::mix(){
    Frame out;mix_into(&out,1);return out;
}
AudioTransport::Batch AudioTransport::mix_batch(){
    static_assert(sizeof(Batch)==sizeof(Frame)*output_batch);
    Batch out;mix_into(out.data(),output_batch);
    batches_.fetch_add(1,std::memory_order_relaxed);
    return out;
}
void AudioTransport::output_loop() noexcept {
#ifdef __vita__
    using Clock=std::chrono::steady_clock;
    AudioSinkCadence cadence;
    while(running_.load()){
        auto start=Clock::now();
        alignas(64) Batch frame;
        const unsigned filled=mix_into(frame.data(),output_batch);
        batches_.fetch_add(1,std::memory_order_relaxed);
        if(cadence.submit(filled)){
            if(sceAudioOutOutput(port_,frame.front().data())<0){++output_errors_;running_.store(false);break;}
            ++native_writes_;
        }else{
            ++idle_skips_;
            // After one actual silent batch completed, park until the
            // guest adds work. No 47 Hz empty mix/port polling loop.
            std::unique_lock<std::mutex> lock(mutex_);
            submitted_event_.wait(lock,[&]{
                if(!running_.load())return true;
                for(const auto& [handle,queue]:clients_){(void)handle;if(!queue.empty())return true;}
                return false;
            });
            continue;
        }
        // Vita3K may accept buffers faster than real hardware. Do not
        // spin and drain the queues unpaced when output returns immediately.
        std::this_thread::sleep_until(start+std::chrono::microseconds(21333));
    }
#endif
}
}
