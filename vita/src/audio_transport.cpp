#include "vita_recomp/audio_transport.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#ifdef __vita__
#include <psp2/audioout.h>
#endif

namespace vita_recomp {
AudioTransport::Frame AudioTransport::decode(const GuestMemory& m,uint32_t p){
    m.check_read(p,6*samples*4,4);
    auto sample=[&](unsigned channel,unsigned i){
        uint32_t bits=m.load<uint32_t>(p+(channel*samples+i)*4);
        float f;std::memcpy(&f,&bits,4);
        return std::isfinite(f)?std::clamp(f,-1.0f,1.0f):0.0f;
    };
    auto quantize=[](float x){
        return int16_t(std::lround(std::clamp(x,-1.0f,1.0f)*32767.0f));
    };
    Frame out{};
    // Lo/Ro: center and surrounds at -3 dB; omit LFE, allow headroom.
    for(unsigned i=0;i<samples;++i){
        const auto center=sample(2,i)*0.70710678f;
        out[i*2]=quantize((sample(0,i)+center+sample(4,i)*0.70710678f)*0.58578644f);
        out[i*2+1]=quantize((sample(1,i)+center+sample(5,i)*0.70710678f)*0.58578644f);
    }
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
    port_=sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN,samples,48000,SCE_AUDIO_OUT_MODE_STEREO);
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
    running_.store(false);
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
    clients_.emplace(handle,std::deque<Frame>{});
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
AudioTransport::Submit AudioTransport::submit(uint32_t h,const GuestMemory& m,uint32_t p){
    // Guest reads happen outside the audio queue mutex. Only the guest
    // execution token can register, unregister and submit.
    if(!registered(h))return Submit::invalid;
    if(!healthy())return Submit::unavailable;
    if(!ready(h))return Submit::full;
    auto frame=decode(m,p);
    std::lock_guard<std::mutex> lock(mutex_);
    auto i=clients_.find(h);
    if(i==clients_.end())return Submit::invalid;
    if(!running_.load())return Submit::unavailable;
    if(i->second.size()>=queue_limit)return Submit::full;
    i->second.push_back(frame);
    submitted_.fetch_add(1,std::memory_order_relaxed);
    if(std::any_of(frame.begin(),frame.end(),[](int16_t s){return s!=0;}))nonzero_.fetch_add(1,std::memory_order_relaxed);
    return Submit::ok;
}
AudioTransport::Frame AudioTransport::mix(){
    std::array<int32_t,samples*2> accum{};
    std::lock_guard<std::mutex> lock(mutex_);
    bool have_input=false;
    for(auto& client:clients_)if(!client.second.empty()){
        have_input=true;
        auto& in=client.second.front();
        for(unsigned i=0;i<accum.size();++i)accum[i]+=in[i];
        client.second.pop_front();
    }
    (have_input?mixed_:underruns_).fetch_add(1,std::memory_order_relaxed);
    Frame out{};
    for(unsigned i=0;i<out.size();++i)out[i]=int16_t(std::clamp(accum[i],-32768,32767));
    return out;
}
void AudioTransport::output_loop() noexcept {
#ifdef __vita__
    using Clock=std::chrono::steady_clock;
    while(running_.load()){
        auto start=Clock::now();
        alignas(64) auto frame=mix();
        if(sceAudioOutOutput(port_,frame.data())<0){++output_errors_;running_.store(false);break;}
        // Vita3K may accept buffers faster than real hardware. Do not
        // spin and drain the queues unpaced when output returns immediately.
        std::this_thread::sleep_until(start+std::chrono::microseconds(5333));
    }
#endif
}
}
