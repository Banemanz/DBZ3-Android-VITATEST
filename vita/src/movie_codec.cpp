#include "vita_recomp/movie_codec.hpp"
#include <new>
#include <limits>
#include <cerrno>
#include <cstdio>
#include <string>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/pixfmt.h>
#include <libavutil/samplefmt.h>
#include <libavutil/error.h>
}
namespace {
thread_local char movie_error[192]="no native movie attempted";
bool fail_movie(const char* stage,int code=0){
    char detail[AV_ERROR_MAX_STRING_SIZE]{};
    if(code<0)av_strerror(code,detail,sizeof(detail));
    std::snprintf(movie_error,sizeof(movie_error),"%s code=%d %s",stage,code,detail);return false;
}
struct Movie {
    AVFormatContext* format=nullptr;
    AVCodecContext* codec[2]{};
    int index[2]{-1,-1};
    AVPacket* packet=nullptr;
    AVFrame* frame=nullptr;
    int current=-1,flush=0;
    bool eof=false,failed=false;
    ~Movie(){
        av_frame_free(&frame);av_packet_free(&packet);
        for(auto& c:codec)avcodec_free_context(&c);
        avformat_close_input(&format);
    }
    bool open(const char* path,unsigned workers,unsigned lowres){
        if(!path||!*path)return fail_movie("empty native path",AVERROR(EINVAL));
        auto* demux=av_find_input_format("mpeg");
        if(!demux)return fail_movie("missing MPEG demuxer");
        format=avformat_alloc_context();if(!format)return fail_movie("format allocation",AVERROR(ENOMEM));
        format->probesize=1024*1024;format->max_analyze_duration=2000000;
        // Restrict input to local files; no URL access or arbitrary formats.
        AVDictionary* options=nullptr;av_dict_set(&options,"protocol_whitelist","file",0);
        // A Vita mount name such as ux0: is NOT an FFmpeg protocol.
        // Force the local file protocol before the literal mount path.
        // A colon-named relative file on Linux exercises the same ambiguity.
        std::string local="file:";local+=path;
        int status=avformat_open_input(&format,local.c_str(),demux,&options);
        av_dict_free(&options);
        if(status<0)return fail_movie("local file open",status);
        status=avformat_find_stream_info(format,nullptr);
        if(status<0)return fail_movie("MPEG stream probe",status);
        for(unsigned n=0;n<format->nb_streams;++n){
            auto* par=format->streams[n]->codecpar;
            int slot=-1;
            if(par->codec_id==AV_CODEC_ID_MPEG1VIDEO||par->codec_id==AV_CODEC_ID_MPEG2VIDEO)slot=0;
            if(par->codec_id==AV_CODEC_ID_ADPCM_ADX)slot=1;
            if(slot<0||codec[slot])continue;
            auto* type=avcodec_find_decoder(par->codec_id);
            if(!type)continue;
            codec[slot]=avcodec_alloc_context3(type);if(!codec[slot])return fail_movie("codec allocation",AVERROR(ENOMEM));
            auto* ctx=codec[slot];
            status=avcodec_parameters_to_context(ctx,par);if(status<0)return fail_movie("codec parameters",status);
            ctx->max_pixels=1920*1088;
            if(slot==0){if(lowres>unsigned(type->max_lowres))return fail_movie("reduced IDCT unsupported");ctx->lowres=int(lowres);}
            // MPEG slices are independent. A native movie build with
            // FFmpeg pthread support can use two cores; keep frame-level
            // threading off (latency/memory) and ADX single-threaded.
            // FFmpeg compiled without threading retains the scalar path.
            ctx->thread_count=slot==0&&(type->capabilities&AV_CODEC_CAP_SLICE_THREADS)?int(workers):1;
            ctx->thread_type=FF_THREAD_SLICE;
            status=avcodec_open2(ctx,type,nullptr);if(status<0)return fail_movie("codec open",status);
            index[slot]=int(n);
        }
        packet=av_packet_alloc();frame=av_frame_alloc();
        if(!codec[0])return fail_movie("no supported MPEG video stream");
        if(!packet||!frame)return fail_movie("packet/frame allocation",AVERROR(ENOMEM));
        return true;
    }
    int output(VitaMovieFrame& out,int slot){
        auto* f=frame;
        out={};out.kind=uint32_t(slot+1);
        auto stamp=f->best_effort_timestamp;
        out.pts_us=stamp==AV_NOPTS_VALUE?INT64_MIN:av_rescale_q(stamp,format->streams[index[slot]]->time_base,AVRational{1,1000000});
        if(f->pkt_duration>0)out.duration_us=av_rescale_q(f->pkt_duration,format->streams[index[slot]]->time_base,AVRational{1,1000000});
        if(slot==0&&out.duration_us<=0){
            auto rate=av_guess_frame_rate(format,format->streams[index[slot]],f);
            if(rate.num>0&&rate.den>0)out.duration_us=av_rescale_q(1,av_inv_q(rate),AVRational{1,1000000});
        }
        if(slot==0){
            if(f->width<=0||f->height<=0||f->width>1920||f->height>1088||
               (f->format!=AV_PIX_FMT_YUV420P&&f->format!=AV_PIX_FMT_YUVJ420P))return -1;
            out.width=f->width;out.height=f->height;
            out.full_range=f->format==AV_PIX_FMT_YUVJ420P||f->color_range==AVCOL_RANGE_JPEG;
            for(unsigned p=0;p<3;++p){
                if(!f->data[p]||f->linesize[p]<(p?(f->width+1)/2:f->width))return -1;
                out.plane[p]=f->data[p];out.stride[p]=f->linesize[p];
            }
        }else{
            const int channels=f->channels;
            if(f->nb_samples<=0||f->nb_samples>8192||f->sample_rate<8000||f->sample_rate>48000||
               channels<1||channels>2||f->format!=AV_SAMPLE_FMT_S16P)return -1;
            out.samples=f->nb_samples;out.rate=f->sample_rate;out.channels=channels;
            for(int p=0;p<channels;++p){if(!f->extended_data[p])return -1;out.plane[p]=f->extended_data[p];out.stride[p]=2;}
        }
        return 1;
    }
    int next(VitaMovieFrame& out){
        // Drain the previously submitted packet before accepting another;
        // no frames discarded at B-frame reorder or EOF.
        av_frame_unref(frame);
        for(;;){
            if(current>=0){
                int r=avcodec_receive_frame(codec[current],frame);
                if(r>=0){
                    // The pinned ADX decoder emits a zero-sample frame for
                    // its well-formed end marker; drain, do not treat as
                    // an audio error or stop before reordered video EOF.
                    if(current==1&&frame->nb_samples==0){av_frame_unref(frame);continue;}
                    return output(out,current);
                }
                if(r!=AVERROR(EAGAIN)&&r!=AVERROR_EOF)return -1;
                current=-1;
            }
            if(eof){
                while(flush<2&&!codec[flush])++flush;
                if(flush==2)return 0;
                current=flush++;
                const int r=avcodec_send_packet(codec[current],nullptr);
                if(r<0&&r!=AVERROR_EOF)return -1;
                continue;
            }
            int r=av_read_frame(format,packet);
            if(r==AVERROR_EOF){eof=true;continue;}
            if(r<0)return -1;
            int slot=packet->stream_index==index[0]?0:packet->stream_index==index[1]?1:-1;
            if(slot>=0){
                // Bound individual packet memory, including corrupt files.
                if(packet->size<0||packet->size>4*1024*1024){av_packet_unref(packet);return -1;}
                r=avcodec_send_packet(codec[slot],packet);av_packet_unref(packet);
                if(r<0)return -1;
                current=slot;
            }else av_packet_unref(packet);
        }
    }
};
}
extern "C" void* vita_movie_open_scaled(const char* path,unsigned workers,unsigned lowres){
    if((workers!=1&&workers!=2)||lowres>2)return nullptr;
    auto* m=new(std::nothrow) Movie;
    if(!m){fail_movie("movie allocation",AVERROR(ENOMEM));return nullptr;}
    try{if(!m->open(path,workers,lowres)){delete m;return nullptr;}}
    catch(const std::bad_alloc&){fail_movie("path allocation",AVERROR(ENOMEM));delete m;return nullptr;}
    return m;
}
extern "C" void* vita_movie_open_workers(const char* path,unsigned workers){return vita_movie_open_scaled(path,workers,0);}
extern "C" void* vita_movie_open(const char* path){
    auto* m=vita_movie_open_workers(path,2);
    return m?m:vita_movie_open_workers(path,1);
}
extern "C" const char* vita_movie_last_error(){return movie_error;}
extern "C" void vita_movie_close(void* p){delete static_cast<Movie*>(p);}
extern "C" int vita_movie_next(void* p,VitaMovieFrame* frame){
    auto* m=static_cast<Movie*>(p);
    if(!m||!frame||m->failed)return -1;
    *frame={};
    int r=m->next(*frame);if(r<0){m->failed=true;*frame={};}
    return r;
}
