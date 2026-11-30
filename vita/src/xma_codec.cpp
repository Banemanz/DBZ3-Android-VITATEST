// Isolated ABI boundary: FFmpeg must use int-sized enums even on Vita,
// where the original toolchain and all other game/runtime code use short ones.
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <cmath>
#include <new>
extern "C" {
#include <libavcodec/avcodec.h>
}
namespace {
struct Codec {
    AVCodecContext* ctx=nullptr;
    AVFrame* frame=av_frame_alloc();
    AVPacket* packet=av_packet_alloc();
    ~Codec(){avcodec_free_context(&ctx);av_frame_free(&frame);av_packet_free(&packet);}
};
}
extern "C" bool vita_xma_available(){return avcodec_find_decoder_by_name("xmaframes")!=nullptr;}
extern "C" void vita_xma_destroy(void* p){delete static_cast<Codec*>(p);}
extern "C" void* vita_xma_create(unsigned rate,unsigned channels){
    auto codec=avcodec_find_decoder_by_name("xmaframes");
    auto c=new(std::nothrow) Codec;
    if(!c)return nullptr;
    if(!codec||!c->frame||!c->packet){delete c;return nullptr;}
    c->ctx=avcodec_alloc_context3(codec);
    if(!c->ctx){delete c;return nullptr;}
    c->ctx->sample_rate=rate;c->ctx->channels=channels;c->ctx->flags2|=AV_CODEC_FLAG2_SKIP_MANUAL;
    if(avcodec_open2(c->ctx,codec,nullptr)<0){delete c;return nullptr;}
    return c;
}
// 1 = 512 samples of big-endian interleaved PCM, 0 = decoder delay,
// -1 = invalid stream or unsupported format. No fabricated silence.
extern "C" int vita_xma_decode(void* ptr,const uint8_t* raw,unsigned bits,unsigned channels,uint8_t* out){
    auto& c=*static_cast<Codec*>(ptr);
    if(bits<16||bits>32766||channels<1||channels>2)return -1;
    av_packet_unref(c.packet);
    unsigned bytes=(bits+7)/8;
    if(av_new_packet(c.packet,int(bytes+1))<0)return -1;
    c.packet->data[0]=uint8_t(((bytes*8-bits)&7)<<2);
    std::memcpy(c.packet->data+1,raw,bytes);
    av_frame_unref(c.frame);
    if(avcodec_send_packet(c.ctx,c.packet)<0)return -1;
    int status=avcodec_receive_frame(c.ctx,c.frame);
    if(status==AVERROR(EAGAIN))return 0;
    if(status<0||c.frame->format!=AV_SAMPLE_FMT_FLTP||c.frame->nb_samples!=512||
       !c.frame->data[0]||(channels==2&&!c.frame->data[1]))return -1;
    for(unsigned i=0;i<512;++i)for(unsigned ch=0;ch<channels;++ch){
        float sample=reinterpret_cast<const float*>(c.frame->data[ch])[i];
        if(!std::isfinite(sample))sample=0;
        auto s=uint16_t(int16_t(std::lrint(std::clamp(sample,-1.f,1.f)*32767.f)));
        unsigned at=(i*channels+ch)*2;
        out[at]=uint8_t(s>>8);out[at+1]=uint8_t(s);
    }
    return 1;
}
