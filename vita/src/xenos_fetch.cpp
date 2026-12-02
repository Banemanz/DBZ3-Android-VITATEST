#include "vita_recomp/xenos_fetch.hpp"
#include <algorithm>
#include <cstring>
#include <cstdio>
#include <cmath>
#include <stdexcept>
#include <atomic>
#include <mutex>
#if defined(VITA_RECOMP_TEST_NEON)
#include <simde/arm/neon.h>
#define VITA_RGBA_NEON 1
#define VITA_NEON(x) simde_##x
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#define VITA_RGBA_NEON 1
#define VITA_NEON(x) x
#endif
namespace vita_recomp::render {
namespace {
uint32_t reg(const GpuRing& ring,uint32_t n){
    uint32_t value=0;
    if(!ring.read_register(n,value))throw std::invalid_argument("missing GPU fetch constant");
    return value;
}
uint32_t align_up(uint32_t v,uint32_t n){return (v+n-1)&~(n-1);}
constexpr unsigned endian_xor[]={0,1,3,2};
uint32_t word_le(const uint8_t* raw,unsigned endian){
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    uint32_t word;std::memcpy(&word,raw,4);
    switch(endian){
        case 1:return ((word&0x00ff00ffu)<<8)|((word&0xff00ff00u)>>8);
        case 2:return __builtin_bswap32(word);
        case 3:return (word<<16)|(word>>16);
        default:return word;
    }
#else
    return uint32_t(raw[0^endian_xor[endian]])|uint32_t(raw[1^endian_xor[endian]])<<8|
           uint32_t(raw[2^endian_xor[endian]])<<16|uint32_t(raw[3^endian_xor[endian]])<<24;
#endif
}
uint32_t format_bytes(uint32_t format){
    switch(format){case 6:case 7:case 16:case 17:case 25:case 31:case 33:case 36:return 4;case 26:case 32:case 34:case 37:return 8;case 57:return 12;case 35:case 38:return 16;default:throw std::invalid_argument("unsupported vertex format");}
}
float half_float(uint16_t h){
    unsigned exp=(h>>10)&31,frac=h&1023;
    if(exp==31)throw std::invalid_argument("nonfinite half vertex fetch");
    float result=std::ldexp(float(exp?frac+1024:frac),exp?int(exp)-25:-24);
    return (h&0x8000)?-result:result;
}
Address address(unsigned a){
    constexpr Address modes[]={Address::repeat,Address::mirror,Address::clamp,Address::mirror_once,
        Address::halfway,Address::mirror_halfway,Address::border,Address::mirror_border};
    return modes[a&7];
}
}
VertexFetch vertex_fetch(const GpuRing& ring,unsigned slot){
    if(slot>=96)throw std::invalid_argument("vertex fetch slot");
    auto a=reg(ring,0x4800+slot*2),b=reg(ring,0x4801+slot*2);
    auto bytes=((b>>2)&0xffffff)*4;
    if((a&3)!=3||!bytes||(a&~3u)>=0x20000000u||uint64_t(a&~3u)+bytes>0x20000000)
        throw std::invalid_argument("vertex fetch descriptor");
    return {a&~3u,bytes,b&3};
}
std::array<float,4> read_vertex_fetch_bytes(const uint8_t* raw,const VertexFetch& f,uint32_t index,
                                      uint32_t stride,int32_t offset,uint32_t format,uint32_t swizzle,uint8_t conversion,int8_t exponent,VertexFetchSpan* observed){
    uint32_t bytes=format_bytes(format);
    int64_t start=int64_t(index)*stride+offset;
    if(f.endian>3||start<0||uint64_t(start)+bytes>f.bytes||start%4||uint64_t(f.physical)+start+bytes>0x20000000)
        throw std::invalid_argument("vertex fetch bounds/alignment");
    if(!raw)throw std::invalid_argument("missing vertex backing");
    if(observed)*observed={uint32_t(start),bytes};
    auto data=raw+start;
    if(conversion>7||exponent < -32||exponent>31)throw std::invalid_argument("vertex fetch conversion");
    // Unspecified source components are zero; swizzle literals are
    // applied after exponent adjustment. All packed formats use the
    // same conversion, including 32-bit normalized and integer inputs.
    std::array<float,4> v{},out{};
    // Native float streams (including model position/UV/normal streams)
    // need no integer-normalization or generic format dispatch. Retain
    // finite validation and leave the generic exponent/swizzle path intact.
    if((format==36||format==37||format==38||format==57)&&!exponent&&swizzle==0x688){
        for(unsigned j=0;j<bytes/4;++j){auto w=word_le(data+j*4,f.endian);std::memcpy(&v[j],&w,4);
            if(!std::isfinite(v[j]))throw std::invalid_argument("nonfinite vertex fetch");}
        return v;
    }
    auto convert=[&](uint32_t raw,unsigned bits){
        const uint64_t max=(uint64_t(1)<<bits)-1;
        uint32_t n=uint32_t(raw&max);
        if(conversion&1){
            int64_t signed_value=int64_t(n)-((n&(uint32_t(1)<<(bits-1)))?(int64_t(1)<<bits):0);
            if(conversion&2)return float(signed_value);
            if(conversion&4)return (float(signed_value)+.5f)/(float(max)*.5f);
            return std::max(-1.f,float(signed_value)/float(max>>1));
        }
        return (conversion&2)?float(n):float(n)/float(max);
    };
    if(format==6||format==7||format==16||format==17){
        const unsigned widths[][4]={{8,8,8,8},{10,10,10,2},{11,11,10,0},{10,11,11,0}};
        auto w=word_le(data,f.endian);
        const auto& widths_for=widths[format==6?0:format==7?1:format==16?2:3];
        unsigned shift=0;
        for(unsigned c=0;c<4&&widths_for[c];++c){v[c]=convert(w>>shift,widths_for[c]);shift+=widths_for[c];}
    }else if(format==25||format==26||format==31||format==32){
        for(unsigned i=0;i<bytes/4;++i){
            auto w=word_le(data+i*4,f.endian);
            for(unsigned j=0;j<2;++j){
                auto h=uint16_t(w>>(j*16));
                v[2*i+j]=(format==31||format==32)?half_float(h):convert(h,16);
            }
        }
    }else for(unsigned i=0;i<bytes/4;++i){
        uint32_t raw=word_le(data+i*4,f.endian);
        if(format>=33&&format<=35)v[i]=convert(raw,32);
        else std::memcpy(&v[i],&raw,4);
    }
    for(auto& x:v){
        if(exponent)x=std::ldexp(x,exponent);
        if(!std::isfinite(x))throw std::invalid_argument("nonfinite vertex fetch");
    }
    for(unsigned i=0;i<4;++i){
        unsigned c=(swizzle>>(3*i))&7;
        if(c<4)out[i]=v[c];
        else if(c==4||c==5)out[i]=float(c-4);
        else throw std::invalid_argument("unsupported vertex fetch swizzle");
    }
    return out;
}
std::array<float,4> read_vertex_fetch(const GpuRing& ring,const VertexFetch& f,uint32_t index,
                                     uint32_t stride,int32_t offset,uint32_t format,uint32_t swizzle,uint8_t conversion,int8_t exponent){
    return read_vertex_fetch_bytes(ring.physical_read(f.physical,f.bytes),f,index,stride,offset,format,swizzle,conversion,exponent);
}
TextureFetch texture_fetch(const GpuRing& ring,unsigned slot,bool allow_null){
    if(slot>=32)throw std::invalid_argument("texture fetch slot");
    uint32_t v[6];for(unsigned i=0;i<6;++i)v[i]=reg(ring,0x4800+slot*6+i);
    // The Android fork's invalidate-fetch fix (0201) and ReXGlue's
    // gpu_allow_invalid_fetch_constants retain a type-0 texture after
    // SetTexture(NULL) when the remaining descriptor still describes it.
    // Never interpret a vertex descriptor or unmapped page as a texture.
    const unsigned type=v[0]&3,dimension=(v[5]>>9)&3;
    auto reject=[&](const char* reason)->void{
        char detail[240];
        std::snprintf(detail,sizeof(detail),"%s slot=%u type=%u dim=%u sign=%02x fmt=%u raw=%08x/%08x/%08x/%08x/%08x/%08x",
            reason,slot,type,dimension,(v[0]>>2)&255,v[1]&63,v[0],v[1],v[2],v[3],v[4],v[5]);
        throw std::invalid_argument(detail);
    };
    auto null_texture=[&]{
        if(!allow_null)reject("unbound texture descriptor");
        TextureFetch f{};f.unbound=true;f.width=f.height=1;f.swizzle=0x688;return f;
    };
    const auto base=v[1]&0xfffff000u;
    const bool retained=type==0&&dimension==1&&base&&ring.physical_readable(base,4);
    if((type!=2&&!retained)||(!base&&!(v[5]&0xfffff000u)))return null_texture();
    // Sign bits on source components eliminated by swizzle are inert.
    // Preserve strict rejection for actual unsupported conversions.
    for(unsigned i=0;i<4;++i){
        const unsigned c=(v[3]>>(1+3*i))&7;
        if(c<4&&((v[0]>>(2+2*c))&3))reject("unsupported sampled texture signedness");
    }
    if(dimension!=1||((v[1]&0x400u)&&(v[2]>>26)))reject("unsupported texture dimension/stack");
    if((v[3]&1)||(v[3]&0x0007e000u)||(v[3]>>31))
        reject("unsupported texture integer/exponent/storage border state");
    const unsigned mip=(v[3]>>23)&3,aniso=(v[3]>>25)&7;
    // A missing mip address means base level only (ReXGlue GetSubresourcesFromFetchConstant).
    // At native 544p prefer a level-zero approximation when it is eligible.
    // A nonzero minimum LOD still requires actual mip data.
    if(mip==3||((v[5]&0xfffff000u)&&((v[4]>>2)&15)))
        reject("active texture mip chain");
    if(aniso>1)reject("active anisotropic texture filter");
    if((v[5]&3u)>1u)
        reject("unsupported YUV border color");
    TextureFetch f{};
    f.physical=v[1]&0xfffff000u;f.endian=(v[1]>>6)&3;
    f.width=(v[2]&8191)+1;f.height=((v[2]>>13)&8191)+1;
    f.pitch=((v[0]>>22)&511)*32;f.tiled=(v[0]>>31)!=0;
    f.swizzle=(v[3]>>1)&4095;
    f.packed=bool(v[5]&0x800u);f.force_bc_alpha=bool(v[5]&4u);
    f.address_u=address((v[0]>>10)&7);f.address_v=address((v[0]>>13)&7);
    auto mag=(v[3]>>19)&3,min=(v[3]>>21)&3;
    if(mag>1||min>1)throw std::invalid_argument("unsupported min/mag filter");
    f.filter=mag?Filter::linear:Filter::point;
    if(mag!=min)f.min_filter=min?Filter::linear:Filter::point;
    f.border=(v[5]&1)?0xffffffffu:0u;
    switch(v[1]&63){
        case 2:case 8:case 9:f.format=TextureFormat::r8;break;
        case 3:f.format=TextureFormat::rgba1555;break;
        case 6:case 14:case 50:case 62:f.format=TextureFormat::rgba8;break;
        case 7:case 54:f.format=TextureFormat::rgb10a2;break;
        case 10:f.format=TextureFormat::rg8;break;
        case 15:f.format=TextureFormat::rgba4444;break;
        case 4:f.format=TextureFormat::rgb565_be;break;
        case 18:case 51:f.format=TextureFormat::bc1;break;
        case 19:case 52:f.format=TextureFormat::bc2;break;
        case 20:case 53:f.format=TextureFormat::bc3;break;
        case 22:f.format=TextureFormat::d24s8;break;
        default:reject("unsupported Xenos texture format");
    }
    if(!f.physical||!bounded_surface(f.width,f.height)||f.pitch<f.width||f.physical>=0x20000000)
        throw std::invalid_argument("texture fetch dimensions/range");
    for(unsigned i=0;i<4;++i)if(((f.swizzle>>(3*i))&7)>5)throw std::invalid_argument("texture fetch swizzle");
    // Demand the whole described level, not merely the first mapped
    // byte; this also accepts a resident deferred GPU resolve.
    if(retained&&!ring.physical_readable(f.physical,texture_extent(f)))return null_texture();
    return f;
}
TextureFetch scanout_fetch(const GpuRing& ring,uint32_t physical,uint32_t w,uint32_t h){
    // Scanout uses only level zero of an RGBA8 2D surface. Sampling/filter
    // fields in the D3D texture header are not relevant to display.
    uint32_t v[6];for(unsigned i=0;i<6;++i)v[i]=reg(ring,0x4800+i);
    if((v[0]&3)!=2||(v[0]&0x3fcu)||(v[1]&63)!=6||(v[1]&0x400u)||
       (v[1]&0xfffff000u)!=physical||((v[5]>>9)&3)!=1||
       (v[2]&8191)+1!=w||((v[2]>>13)&8191)+1!=h)
        throw std::invalid_argument("unsupported swap fetch state");
    TextureFetch f{};f.physical=physical;f.width=w;f.height=h;
    f.pitch=((v[0]>>22)&511)*32;f.tiled=(v[0]>>31)!=0;f.endian=(v[1]>>6)&3;
    f.swizzle=(v[3]>>1)&4095;
    for(unsigned i=0;i<4;++i)if(((f.swizzle>>(3*i))&7)>5)
        throw std::invalid_argument("unsupported swap channel swizzle");
    // No alpha blending on scanout. Decoder validates pitch and span.
    const auto extent=texture_extent(f);
    if(!ring.physical_readable(f.physical,extent))throw std::invalid_argument("swap unmapped frontbuffer");
    return f;
}
uint32_t xenos_tiled_offset(uint32_t x,uint32_t y,uint32_t pitch,uint32_t bytes){
    // Public Xenos 2D macro/microtile address mapping: 32x32 blocks,
    // low y bit and pipe/bank interleave around the byte address.
    if(!pitch||pitch%32||x>=pitch||x>=16384||y>=8192||
       (bytes!=1&&bytes!=2&&bytes!=4&&bytes!=8&&bytes!=16))throw std::invalid_argument("tiled texture coordinate");
    uint32_t macro=(y/32)*(pitch/32)+x/32;
    uint32_t micro=(y/2%8)*8+x%8;
    uint32_t linear=(macro*64+micro)*bytes;
    uint32_t pipe=(x/8%4)^((y/8%2)*2);
    return (linear&15)|((y&1)<<4)|((linear&16)<<1)|(pipe<<6)|
           ((linear&224)<<3)|((y/16%2)<<11)|((linear&~255u)<<4);
}
namespace {
struct TextureLayout {uint32_t cols,rows,unit,pitch_blocks,row_bytes,span,offset_x,offset_y;};
TextureLayout layout(const TextureFetch& f){
    if(!bounded_surface(f.width,f.height)||f.pitch<f.width||f.pitch>16352||f.endian>3)
        throw std::invalid_argument("texture decode descriptor");
    if(f.format>TextureFormat::d24s8)throw std::invalid_argument("texture format");
    bool bc=f.format>=TextureFormat::bc1&&f.format<=TextureFormat::bc3;
    uint32_t bw=bc?4:1,unit=texture_unit(f.format);
    uint32_t cols=(f.width+bw-1)/bw,rows=(f.height+bw-1)/bw;
    uint32_t pitch_blocks=(f.pitch+bw-1)/bw;
    // ReXGlue GetGuestTextureLayout aligns base pitch in blocks, not texels.
    pitch_blocks=align_up(pitch_blocks,32);
    uint32_t row_bytes=pitch_blocks*unit;
    if(!f.tiled)row_bytes=align_up(row_bytes,256);
    uint32_t ox=0,oy=0;
    if(f.packed&&std::min(f.width,f.height)<=16){
        // Level zero of a packed tail: Xenos stores it 16 texels along
        // the short axis (block units for BC), even without resident mips.
        auto logceil=[](uint32_t n){unsigned l=0;for(--n;n;n>>=1)++l;return l;};
        if(logceil(f.width)>logceil(f.height))oy=16/bw;else ox=16/bw;
    }
    if(cols+ox>pitch_blocks)throw std::invalid_argument("packed texture row extent");
    uint64_t span=f.tiled?uint64_t(align_up(rows+oy,32))*row_bytes:uint64_t(rows+oy-1)*row_bytes+align_up((cols+ox)*unit,4);
    if(f.tiled)span=(span+4095)&~uint64_t(4095);
    if(!span||span>max_texture_bytes||uint64_t(f.physical)+span>0x20000000)
        throw std::invalid_argument("texture fetch storage extent");
    return {cols,rows,unit,pitch_blocks,row_bytes,uint32_t(span),ox,oy};
}
}
uint32_t texture_extent(const TextureFetch& f){return f.unbound?0:layout(f).span;}
namespace {
using RgbaLanes=std::array<unsigned,4>;
RgbaLanes rgba_lanes(const TextureFetch& f) {
    RgbaLanes lanes{};
    for(unsigned c=0;c<4;++c){
        auto lane=(f.swizzle>>(3*c))&7;
        if(lane>5)throw std::invalid_argument("texture swizzle");
        lanes[c]=lane<4?lane^endian_xor[f.endian]:lane;
    }
    return lanes;
}
bool identity_lanes(const RgbaLanes& l){return l==RgbaLanes{0,1,2,3};}
uint32_t rgba_word(const uint8_t* src,const RgbaLanes& l) {
    uint32_t out=0;
    for(unsigned c=0;c<4;++c)out|=uint32_t(l[c]<4?src[l[c]]:l[c]==5?255:0)<<(c*8);
    return out;
}
// Process a whole contiguous row rather than four texels at a time.
// vld4/vst4 deinterleave and compose endian+swizzle into one native
// load/store pair. No temporary image, per-pixel branch or table load.
#if VITA_RGBA_NEON
using RgbaVectors=VITA_NEON(uint8x16x4_t);
RgbaVectors rgba_vectors(const uint8_t* raw,const RgbaLanes& l){
    const auto in=VITA_NEON(vld4q_u8)(raw);
    RgbaVectors out{};
    for(unsigned c=0;c<4;++c)out.val[c]=l[c]<4?in.val[l[c]]:VITA_NEON(vdupq_n_u8)(l[c]==5?255:0);
    return out;
}
#endif
void rgba_row(const uint8_t* raw,uint32_t* dst,size_t n,const RgbaLanes& l){
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    if(identity_lanes(l)){std::memcpy(dst,raw,n*4);return;}
#endif
    size_t i=0;
#if VITA_RGBA_NEON && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    for(;i+16<=n;i+=16)VITA_NEON(vst4q_u8)(reinterpret_cast<uint8_t*>(dst+i),rgba_vectors(raw+i*4,l));
#endif
    for(;i<n;++i)dst[i]=rgba_word(raw+i*4,l);
}
// Exact packed-plane expansion, shared by the ordinary read and the
// deferred compact fallback (e.g. a consumer needing linear interpolation).
struct PlaneLanes {
    std::array<uint32_t,256> first{},second{};
    RgbaLanes lanes{};
    bool dual;
    PlaneLanes(bool d,uint16_t swizzle):dual(d){
        for(unsigned c=0;c<4;++c){
            unsigned lane=(swizzle>>(3*c))&7;
            if(lane>5)throw std::invalid_argument("texture swizzle");
            lanes[c]=lane;
            for(unsigned n=0;n<256;++n){
                if(lane==5)first[n]|=255u<<(8*c);
                else if(lane<4){
                    if(!dual||lane==0)first[n]|=n<<(8*c);
                    else second[n]|=n<<(8*c);
                }
            }
        }
    }
    void row(const uint8_t* src,uint32_t* dst,size_t cols) const {
        size_t x=0;
#if VITA_RGBA_NEON && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        const auto zero=VITA_NEON(vdupq_n_u8)(0),one=VITA_NEON(vdupq_n_u8)(255);
        for(;x+16<=cols;x+=16){
            auto r=zero,g=zero;
            if(dual){const auto rg=VITA_NEON(vld2q_u8)(src+x*2);r=rg.val[0];g=rg.val[1];}
            else r=g=VITA_NEON(vld1q_u8)(src+x);
            RgbaVectors out{};
            for(unsigned c=0;c<4;++c){
                const unsigned lane=lanes[c];
                out.val[c]=lane==0?r:lane<4?g:lane==5?one:zero;
            }
            VITA_NEON(vst4q_u8)(reinterpret_cast<uint8_t*>(dst+x),out);
        }
#endif
        if(dual)for(;x<cols;++x)dst[x]=first[src[2*x]]|second[src[2*x+1]];
        else for(;x<cols;++x)dst[x]=first[src[x]];
    }
};
bool rgba_row_matches(const uint8_t* raw,const uint32_t* dst,size_t n,const RgbaLanes& l){
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    if(identity_lanes(l))return std::memcmp(raw,dst,n*4)==0;
#endif
    // Cheap first-pixel rejection avoids large SIMD comparisons for a
    // changing animation frame or genuinely different source contents.
    if(n&&rgba_word(raw,l)!=dst[0])return false;
    size_t i=0;
#if VITA_RGBA_NEON && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    for(;i+16<=n;i+=16){
        const auto a=rgba_vectors(raw+i*4,l),b=VITA_NEON(vld4q_u8)(reinterpret_cast<const uint8_t*>(dst+i));
        auto match=VITA_NEON(vceqq_u8)(a.val[0],b.val[0]);
        for(unsigned c=1;c<4;++c)match=VITA_NEON(vandq_u8)(match,VITA_NEON(vceqq_u8)(a.val[c],b.val[c]));
        const auto words=VITA_NEON(vreinterpretq_u64_u8)(match);
        if(VITA_NEON(vgetq_lane_u64)(words,0)!=UINT64_MAX||VITA_NEON(vgetq_lane_u64)(words,1)!=UINT64_MAX)return false;
    }
#endif
    for(;i<n;++i)if(rgba_word(raw+i*4,l)!=dst[i])return false;
    return true;
}
}
bool linear_rgba_cacheable(const TextureFetch& f) noexcept{
    if(f.unbound||f.tiled||f.format!=TextureFormat::rgba8||f.endian>3)return false;
    for(unsigned c=0;c<4;++c)if(((f.swizzle>>(3*c))&7)>5)return false;
    return true;
}
bool linear_rgba_matches(const TextureFetch& f,const uint8_t* raw,size_t extent,const Texture& image){
    if(!raw||!linear_rgba_cacheable(f)||!image.cpu_resident()||image.depth24||
       image.width!=f.width||image.height!=f.height||image.pixel_count()!=size_t(f.width)*f.height)return false;
    const auto [cols,rows,unit,pitch_blocks,row_bytes,span,ox,oy]=layout(f);
    if(extent!=span)return false;
    const auto lanes=rgba_lanes(f);
    const auto* pixels=image.pixels().data();
    for(unsigned y=0;y<rows;++y)if(!rgba_row_matches(raw+size_t(y+oy)*row_bytes+ox*4,pixels+size_t(y)*cols,cols,lanes))return false;
    return true;
}

bool texture_bytes_equal(const TextureFetch& f,const uint8_t* a,const uint8_t* b,size_t extent){
    if(!a||!b)return false;
    const auto [cols,rows,unit,pitch_blocks,row_bytes,span,ox,oy]=layout(f);
    if(extent!=span)return false;
    // Linear rows begin on word boundaries. Compare full endian words
    // directly, then only the addressed lanes in the final partial word.
    // This avoids rereading a whole changing movie plane and millions of
    // tiny memcmp calls when an otherwise identical texture has padding.
    if(!f.tiled){
        const size_t count=size_t(cols)*unit;
        const unsigned lane=endian_xor[f.endian];
        for(unsigned y=0;y<rows;++y){
            const size_t at=size_t(y+oy)*row_bytes+size_t(ox)*unit;
            if(!lane){if(std::memcmp(a+at,b+at,count))return false;continue;}
            size_t i=0;
            for(;i<count&&((at+i)&3);++i)if(a[(at+i)^lane]!=b[(at+i)^lane])return false;
            const size_t whole=(count-i)&~size_t(3);
            if(whole&&std::memcmp(a+at+i,b+at+i,whole))return false;
            for(i+=whole;i<count;++i)if(a[(at+i)^lane]!=b[(at+i)^lane])return false;
        }
        return true;
    }
    if(!std::memcmp(a,b,extent))return true;
    // An unrelated guest write to alignment padding must not cause
    // another untile, decode, allocation, and GPU upload. Endian lanes
    // may cross the logical endpoint; account for them explicitly.
    const unsigned group=std::min(8u,16u/unit),xor_lane=endian_xor[f.endian];
    for(uint32_t y=0;y<rows;++y)for(uint32_t x=0;x<cols;){
        unsigned n=std::min(group-(x+ox)%group,cols-x);
        auto at=f.tiled?xenos_tiled_offset(x+ox,y+oy,pitch_blocks,unit):(y+oy)*row_bytes+(x+ox)*unit;
        unsigned count=n*unit;
        if(uint64_t((at+count-1)|xor_lane)>=span)return false;
        if(!(at&3)&&!(count&3)){if(std::memcmp(a+at,b+at,count))return false;}
        else for(unsigned i=0;i<count;++i)if(a[(at+i)^xor_lane]!=b[(at+i)^xor_lane])return false;
        x+=n;
    }
    return true;
}
namespace {
constexpr uint16_t lanes(unsigned r,unsigned g,unsigned b,unsigned a){return uint16_t(r|(g<<3)|(b<<6)|(a<<9));}
std::atomic<uint32_t> compact_mask{0};
struct RegisteredCompact {
    std::weak_ptr<const DeferredTexturePixels> owner;
    std::weak_ptr<const CompactTexture> data;
};
std::mutex compact_mutex;
std::vector<RegisteredCompact> compact_registry;
}
std::optional<CompactProfile> compact_profile(const TextureFetch& f) noexcept{
    if(f.unbound||!bounded_surface(f.width,f.height))return {};
    if(f.format==TextureFormat::r8||f.format==TextureFormat::rg8){
        uint16_t normalized=0;
        for(unsigned i=0;i<4;++i){
            unsigned n=(f.swizzle>>(3*i))&7;
            if(n>5)return {};
            if(n<4)n=f.format==TextureFormat::r8?0:unsigned(n!=0);
            normalized|=uint16_t(n<<(3*i));
        }
        if(f.format==TextureFormat::r8){
            constexpr uint16_t table[]={lanes(0,4,4,4),lanes(0,5,5,5),lanes(0,0,0,0),
                lanes(0,0,0,4),lanes(0,0,0,5),lanes(4,4,4,0),lanes(5,5,5,0)};
            for(unsigned i=0;i<std::size(table);++i)if(normalized==table[i])return CompactProfile(i);
        }else{
            constexpr uint16_t table[]={lanes(0,1,4,4),lanes(0,0,0,1),lanes(1,1,1,0),
                lanes(0,1,0,1),lanes(1,0,4,4),lanes(0,1,4,5)};
            for(unsigned i=0;i<std::size(table);++i)if(normalized==table[i])return CompactProfile(unsigned(CompactProfile::rg00)+i);
        }
    }else if(f.format>=TextureFormat::bc1&&f.format<=TextureFormat::bc3&&
             !(f.width%8)&&!(f.height%4)&&(f.swizzle==0x688||f.swizzle==0xa88)){
        return CompactProfile(unsigned(CompactProfile::bc1)+2*(unsigned(f.format)-unsigned(TextureFormat::bc1))+
            unsigned(f.force_bc_alpha||f.swizzle==0xa88));
    }
    return {};
}
void certify_compact_profiles(uint32_t mask) noexcept{compact_mask.store(mask,std::memory_order_release);}
uint32_t certified_compact_profiles() noexcept{return compact_mask.load(std::memory_order_acquire);}
std::shared_ptr<const Texture> make_compact_texture(std::shared_ptr<const CompactTexture> payload){
    if(!payload)throw std::invalid_argument("missing compact payload");
    auto image=std::make_shared<Texture>();
    image->width=payload->width;image->height=payload->height;
    image->deferred=std::make_shared<DeferredTexturePixels>(size_t(image->width)*image->height,[payload]{
        if((payload->format==TextureFormat::r8||payload->format==TextureFormat::rg8)&&!payload->force_alpha){
            const bool dual=payload->format==TextureFormat::rg8;
            const size_t row=size_t(payload->width)*(dual?2:1);
            if(!bounded_surface(payload->width,payload->height)||payload->pitch<row||
               uint64_t(payload->pitch)*(payload->height-1)+row>payload->bytes.size())
                throw std::invalid_argument("compact plane extent");
            PlaneLanes lanes(dual,payload->swizzle);
            RenderPixels out(size_t(payload->width)*payload->height);
            for(unsigned y=0;y<payload->height;++y)
                lanes.row(payload->bytes.data()+size_t(y)*payload->pitch,out.data()+size_t(y)*payload->width,payload->width);
            return out;
        }
        auto t=decode_texture_linear(payload->bytes.data(),payload->bytes.size(),payload->width,payload->height,payload->format,payload->pitch);
        for(auto& pixel:t.rgba){
            if(payload->force_alpha)pixel|=0xff000000u;
            if(payload->swizzle!=0x688)pixel=swizzle_rgba8(pixel,payload->swizzle);
        }
        return std::move(t.rgba);
    });
    {
        std::lock_guard lock(compact_mutex);
        std::erase_if(compact_registry,[](const auto& i){return i.owner.expired()||i.data.expired();});
        compact_registry.push_back({image->deferred,payload});
    }
    return image;
}
std::shared_ptr<const CompactTexture> compact_texture(const Texture& t) noexcept{
    if(t.cpu_resident()||!t.deferred)return {};
    std::lock_guard lock(compact_mutex);
    for(const auto& i:compact_registry)if(i.owner.lock()==t.deferred)return i.data.lock();
    return {};
}
bool linear_plane_cacheable(const TextureFetch& f) noexcept{
    if(f.unbound||f.tiled||(f.format!=TextureFormat::r8&&f.format!=TextureFormat::rg8)||f.endian>3)return false;
    for(unsigned c=0;c<4;++c)if(((f.swizzle>>(3*c))&7)>5)return false;
    return true;
}
bool linear_plane_matches(const TextureFetch& f,const uint8_t* raw,size_t extent,const Texture& image){
    if(!raw||!linear_plane_cacheable(f)||image.depth24||
       image.width!=f.width||image.height!=f.height||image.pixel_count()!=size_t(f.width)*f.height)return false;
    const auto [cols,rows,unit,pitch_blocks,row_bytes,span,ox,oy]=layout(f);
    if(extent!=span)return false;
    // Determine a representative output lane for each sampled channel.
    // If a channel is invisible (swizzle constant/other channel), its
    // guest bytes cannot change this immutable image's sampled pixels.
    unsigned output[2]={4,4};
    for(unsigned c=0;c<4;++c){
        const unsigned v=(f.swizzle>>(3*c))&7;
        if(v<4)output[unit==2&&v!=0?1:0]=c;
    }
    const unsigned lane=endian_xor[f.endian];
    auto packed=compact_texture(image);
    if(packed){
        if(packed->format!=f.format||packed->width!=f.width||packed->height!=f.height||
           packed->force_alpha||packed->swizzle!=f.swizzle||packed->pitch<size_t(cols)*unit||
           uint64_t(packed->pitch)*(rows-1)+size_t(cols)*unit>packed->bytes.size())return false;
    }else if(!image.cpu_resident())return false;
    const uint32_t* pixels=packed?nullptr:image.pixels().data();
    for(unsigned y=0;y<rows;++y){
        const size_t at=size_t(y+oy)*row_bytes+size_t(ox)*unit;
        const uint8_t* src=raw+at;
        const uint8_t* expected=packed?packed->bytes.data()+size_t(y)*packed->pitch:nullptr;
        const uint32_t* rgba=pixels?pixels+size_t(y)*cols:nullptr;
        if(output[0]==4&&(unit==1||output[1]==4))continue;
        if(expected&&!lane&&output[0]!=4&&(unit==1||output[1]!=4)){
            if(std::memcmp(src,expected,size_t(cols)*unit))return false;
            continue;
        }
        size_t x=0;
#if VITA_RGBA_NEON && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        if(!lane&&!expected)for(;x+16<=cols;x+=16){
            const auto dst=VITA_NEON(vld4q_u8)(reinterpret_cast<const uint8_t*>(rgba+x));
            auto matching=VITA_NEON(vdupq_n_u8)(255);
            if(unit==1)matching=VITA_NEON(vceqq_u8)(VITA_NEON(vld1q_u8)(src+x),dst.val[output[0]]);
            else{
                const auto rg=VITA_NEON(vld2q_u8)(src+x*2);
                for(unsigned j=0;j<2;++j)if(output[j]!=4)
                    matching=VITA_NEON(vandq_u8)(matching,VITA_NEON(vceqq_u8)(rg.val[j],dst.val[output[j]]));
            }
            const auto bits=VITA_NEON(vreinterpretq_u64_u8)(matching);
            if(VITA_NEON(vgetq_lane_u64)(bits,0)!=UINT64_MAX||VITA_NEON(vgetq_lane_u64)(bits,1)!=UINT64_MAX)return false;
        }
#endif
        for(;x<cols;++x)for(unsigned j=0;j<unit;++j)if(output[j]!=4){
            const uint8_t b=expected?expected[x*unit+j]:uint8_t(rgba[x]>>(8*output[j]));
            if(raw[(at+x*unit+j)^lane]!=b)return false;
        }
    }
    return true;
}
std::shared_ptr<const Texture> read_texture_for_gpu(const GpuRing& ring,const TextureFetch& f){
    auto profile=compact_profile(f);
    if(!profile||!(certified_compact_profiles()&(1u<<unsigned(*profile))))return std::make_shared<const Texture>(read_texture(ring,f));
    const auto [cols,rows,unit,pitch_blocks,row_bytes,span,ox,oy]=layout(f);
    const auto* raw=ring.physical_read(f.physical,span);
    auto p=std::make_shared<CompactTexture>();
    p->profile=*profile;p->format=f.format;p->width=f.width;p->height=f.height;
    p->swizzle=uint16_t(f.swizzle);p->force_alpha=f.force_bc_alpha;
    const bool compressed=f.format>=TextureFormat::bc1&&f.format<=TextureFormat::bc3;
    p->pitch=(compressed?cols:texture_pitch(f.width))*unit;
    p->bytes.resize(size_t(p->pitch)*rows);
    const unsigned xor_lane=endian_xor[f.endian];
    for(uint32_t y=0;y<rows;++y){
        auto* dst=p->bytes.data()+size_t(y)*p->pitch;
        if(!f.tiled&&!xor_lane){
            const size_t at=size_t(y+oy)*row_bytes+size_t(ox)*unit;
            const size_t count=size_t(cols)*unit;
            if(at>span||count>span-at)throw std::invalid_argument("compact linear extent");
            std::memcpy(dst,raw+at,count);
            continue;
        }
        for(uint32_t x=0;x<cols;){
            // Each contiguous microtile run ends at both the 8-block
            // and the byte-interleave boundary. BC uses individual blocks.
            unsigned group=std::min(8u,16u/unit);
            unsigned n=std::min(group-(x+ox)%group,cols-x);
            auto at=f.tiled?xenos_tiled_offset(x+ox,y+oy,pitch_blocks,unit):(y+oy)*row_bytes+(x+ox)*unit;
            unsigned count=n*unit;
            if(uint64_t((at+count-1)|xor_lane)>=span)throw std::invalid_argument("compact tiled extent");
            if(!xor_lane)std::memcpy(dst+x*unit,raw+at,count);
            else if((at|count)&3u)for(unsigned i=0;i<count;++i)dst[x*unit+i]=raw[(at+i)^xor_lane];
            else for(unsigned i=0;i<count;i+=4){
                auto value=word_le(raw+at+i,f.endian);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
                std::memcpy(dst+x*unit+i,&value,4);
#else
                dst[x*unit+i]=uint8_t(value);dst[x*unit+i+1]=uint8_t(value>>8);
                dst[x*unit+i+2]=uint8_t(value>>16);dst[x*unit+i+3]=uint8_t(value>>24);
#endif
            }
            x+=n;
        }
    }
    return make_compact_texture(std::move(p));
}
Texture read_texture(const GpuRing& ring,const TextureFetch& f){
    if(f.unbound)return {1,1,{0}};
    auto [cols,rows,unit,pitch_blocks,row_bytes,span,ox,oy]=layout(f);
    auto raw=ring.physical_read(f.physical,span);
    Texture tex;
    if(f.format==TextureFormat::r8||f.format==TextureFormat::rg8){
        // R8/RG8 movie planes and luminance textures have replicated
        // guest lanes. Expand and apply descriptor swizzle in one pass,
        // computing the tiled address once per contiguous microtile run.
        // This avoids the temporary linear byte image, second decode,
        // and the third full-image swizzle pass.
        const bool dual=f.format==TextureFormat::rg8;
        const PlaneLanes lanes(dual,uint16_t(f.swizzle));
        tex={f.width,f.height,RenderPixels(size_t(cols)*rows)};
        const unsigned group=8;
        const unsigned xor_lane=endian_xor[f.endian];
        for(uint32_t y=0;y<rows;++y){
            auto* dst=tex.rgba.data()+size_t(y)*cols;
            if(!f.tiled&&!xor_lane){
                const auto at=size_t(y+oy)*row_bytes+size_t(ox)*unit;
                if(at>span||size_t(cols)*unit>span-at)throw std::invalid_argument("plane linear extent");
                lanes.row(raw+at,dst,cols);
                continue;
            }
            for(uint32_t x=0;x<cols;){
                auto n=std::min(group-((x+ox)%group),cols-x);
                const auto at=f.tiled?xenos_tiled_offset(x+ox,y+oy,pitch_blocks,unit):(y+oy)*row_bytes+(x+ox)*unit;
                if(uint64_t((at+(n-1)*unit+unit-1)|xor_lane)>=span)
                    throw std::invalid_argument("plane tiled extent");
                if(dual)for(unsigned j=0;j<n;++j){
                    const auto p=at+j*2;dst[x+j]=lanes.first[raw[p^xor_lane]]|lanes.second[raw[(p+1)^xor_lane]];
                }else for(unsigned j=0;j<n;++j)dst[x+j]=lanes.first[raw[(at+j)^xor_lane]];
                x+=n;
            }
        }
        return tex;
    }
    if(f.format==TextureFormat::rgba8||f.format==TextureFormat::d24s8){
        // RGBA8 has four adjacent pixels per 16-byte microtile segment.
        // Combine endian permutation and descriptor swizzle during the
        // single untile write, instead of traversing the full texture again.
        const auto swizzle=f.format==TextureFormat::d24s8?0x688u:f.swizzle;
        for(unsigned k=0;k<4;++k)if(((swizzle>>(3*k))&7)>5)throw std::invalid_argument("texture swizzle");
        auto convert=[swizzle](uint32_t px){
            switch(swizzle){
                case 0x688:return px;
                case 0x60a:return (px&0xff00ff00u)|((px&0xffu)<<16)|((px>>16)&0xffu);
                case 0xa88:return px|0xff000000u;
                case 0xa0a:return (px&0xff00u)|((px&0xffu)<<16)|((px>>16)&0xffu)|0xff000000u;
                default:return swizzle_rgba8(px,uint16_t(swizzle));
            }
        };
        tex={f.width,f.height,RenderPixels(size_t(cols)*rows)};
        if(!f.tiled){
            auto linear=f;linear.swizzle=swizzle;
            const auto lanes=rgba_lanes(linear);
            for(uint32_t y=0;y<rows;++y)
                rgba_row(raw+size_t(y+oy)*row_bytes+ox*4,tex.rgba.data()+size_t(y)*cols,cols,lanes);
            if(f.format==TextureFormat::d24s8){tex.depth24=true;tex.depth_swizzle=uint16_t(f.swizzle);}
            return tex;
        }
        for(uint32_t y=0;y<rows;++y)for(uint32_t x=0;x<cols;){
            unsigned count=std::min(4u,cols-x);
            uint32_t at=f.tiled?xenos_tiled_offset(x+ox,y+oy,pitch_blocks,4):(y+oy)*row_bytes+(x+ox)*4;
            if(uint64_t(at)+count*4>span)throw std::invalid_argument("RGBA tiled extent");
            auto dst=tex.rgba.data()+size_t(y)*cols+x;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
            if(!f.endian&&swizzle==0x688)std::memcpy(dst,raw+at,count*4);
            else
#endif
                for(unsigned i=0;i<count;++i)dst[i]=convert(word_le(raw+at+i*4,f.endian));
            x+=count;
        }
        if(f.format==TextureFormat::d24s8){tex.depth24=true;tex.depth_swizzle=uint16_t(f.swizzle);}
        return tex;
    }else{
        // Apply byte-lane endian permutation to the original storage, then
        // untile individual blocks; RGB565 decoder uses big-endian words.
        std::vector<uint8_t> linear(size_t(cols)*rows*unit);
        for(uint32_t y=0;y<rows;++y)for(uint32_t x=0;x<cols;++x){
            uint32_t at=f.tiled?xenos_tiled_offset(x+ox,y+oy,pitch_blocks,unit):(y+oy)*row_bytes+(x+ox)*unit;
            auto dst=linear.data()+(size_t(y)*cols+x)*unit;
            for(uint32_t i=0;i<unit;++i){
                uint32_t lane=(at+i)^endian_xor[f.endian];
                if(lane>=span)throw std::invalid_argument("tiled texture extent");
                dst[i^(f.format==TextureFormat::rgb565_be?1u:0u)]=raw[lane];
            }
        }
        tex=decode_texture_linear(linear.data(),linear.size(),f.width,f.height,f.format);
    }
    // R5G6B5 Xenos stores R in the low bits and replicates B in W
    // before the descriptor swizzle; the linear decoder uses RGB565.
    if(f.format==TextureFormat::rgb565_be)for(auto& px:tex.rgba){
        uint32_t r=(px>>16)&255,b=px&255;
        px=r|(px&0xff00)|(b<<16)|(b<<24);
    }
    if(f.force_bc_alpha&&(f.format>=TextureFormat::bc1&&f.format<=TextureFormat::bc3))
        for(auto& px:tex.rgba)px|=0xff000000u;
    if(f.swizzle!=0x688u)for(auto& px:tex.rgba){
        uint32_t value=0;
        for(unsigned i=0;i<4;++i){
            unsigned c=(f.swizzle>>(3*i))&7;
            if(c>5)throw std::invalid_argument("texture swizzle");
            value|=(c<4?((px>>(8*c))&255):c==5?255u:0u)<<(i*8);
        }
        px=value;
    }
    return tex;
}
}
