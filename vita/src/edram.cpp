#include "vita_recomp/edram.hpp"
#include "vita_recomp/native_lower.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#if defined(VITA_RECOMP_TEST_NEON)
#define SIMDE_ENABLE_NATIVE_ALIASES
#include <simde/arm/neon.h>
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#include <chrono>
#include <stdexcept>
#ifdef __vita__
#include <malloc.h>
#include <psp2/kernel/sysmem.h>
#endif
namespace vita_recomp::render {
namespace {
uint32_t need(const GpuRing& r,uint32_t n){
    uint32_t value;if(!r.read_register(n,value))throw std::invalid_argument("missing EDRAM register");return value;
}
struct Rect {uint32_t x0,y0,x1,y1;};
using RenderClock=std::chrono::steady_clock;
uint64_t elapsed_us(RenderClock::time_point start){
    return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(RenderClock::now()-start).count());
}
struct RenderTimer {
    uint64_t& total;
    RenderClock::time_point start=RenderClock::now();
    ~RenderTimer(){total+=elapsed_us(start);}
};
bool same_sample_layout(const TargetSpec& a,const TargetSpec& b){
    return a.color_base==b.color_base&&a.depth_base==b.depth_base&&
        (a.pitch<<(a.samples_log2==2))==(b.pitch<<(b.samples_log2==2))&&
        (a.width<<(a.samples_log2==2))==(b.width<<(b.samples_log2==2))&&
        (a.height<<(a.samples_log2!=0))==(b.height<<(b.samples_log2!=0));
}
uint32_t surface_pitch(const GpuRing& r){
    auto surface=need(r,0x2000);
    // HiZ pitch is an optimization hint, not the color/depth row pitch.
    // Guest 2x/4x layout is retained for tile accounting, but native
    // rasterization is single-sample to reduce Vita memory and fill cost.
    if((surface&0xc000u)||((surface>>16)&3)==3||!(surface&0x3fffu)||
       (surface&0x3fffu)>max_surface_dimension)throw std::invalid_argument("unsupported EDRAM MSAA/pitch");
    return surface&0x3fff;
}
TargetSpec target(const GpuRing& r,uint32_t resolve_bottom=0){
    uint32_t pitch=surface_pitch(r),color=need(r,0x2001),depth=need(r,0x2002),br=need(r,0x200f);
    // Bit 11 wraps the physical 2048-tile EDRAM address.
    if((color&~0xfffu)||(depth&~0xfffu)||(br&0x80008000u))
        throw std::invalid_argument("unsupported EDRAM target format");
    uint8_t aa=(need(r,0x2000)>>16)&3;
    uint32_t rw=br&0x7fff,rh=(br>>16)&0x7fff;
    if((rw&0x4000)||(rh&0x4000))throw std::invalid_argument("negative screen extent");
    // D3D9 resets screen scissor to 8192x8192. Use real surface pitch,
    // the window bounds and viewport, not that reset value as allocation.
    auto sc=xenos_scissor(r,pitch,8192);
    uint32_t w=std::min(pitch,rw),h=rh;
    if(!w)throw std::invalid_argument("zero EDRAM width");
    if(rh>max_surface_dimension){
        h=resolve_bottom?resolve_bottom:sc.bottom;
        if(!resolve_bottom){
            uint32_t vte=0,clip=0;bool known=r.read_register(0x2206,vte);
            bool disabled=r.read_register(0x2204,clip)&&(clip&0x10000u);
            // A clipping-disabled draw can address the full surface even
            // with a tiny enabled viewport. Treat finite window bounds as
            // authoritative and reset bounds as the bounded tile capacity.
            if((disabled||(known&&!(vte&0xcu)))&&sc.bottom>max_surface_dimension){
                h=std::min({max_surface_dimension,max_surface_pixels/((w+7)&~7u),
                    target_max_nonaliased_height(pitch,aa,color&0x7ff,depth&0x7ff)});
            }else if(!disabled&&(!known||(vte&0xcu))){
                uint32_t sy=0,oy=0;
                bool has_scale=!known||(vte&4),has_offset=!known||(vte&8);
                if((!has_scale||r.read_register(0x2111,sy))&&(!has_offset||r.read_register(0x2112,oy))){
                    float scale=1,offset=0;
                    if(has_scale)std::memcpy(&scale,&sy,4);
                    if(has_offset)std::memcpy(&offset,&oy,4);
                    const float bottom=std::abs(scale)+offset;
                    if(std::isfinite(bottom)&&bottom>0&&bottom<=max_surface_dimension)
                        h=std::min(sc.bottom,uint32_t(std::ceil(bottom)));
                }
            }

        }
    }
    TargetSpec t{color&0x7ffu,depth&0x7ffu,pitch,w,h,aa};
    validate_target(t);return t;
}
Rect resolve_rect(const GpuRing& r,const GpuRing::DrawPacket& packet,uint32_t pitch){
    if(packet.primitive!=8||packet.count!=3||packet.source!=2||
       r.indices(packet)!=std::vector<uint32_t>{0,1,2})
        throw std::invalid_argument("unsupported resolve rectangle draw");
    auto vf=vertex_fetch(r,0);
    if(vf.bytes!=24)throw std::invalid_argument("resolve vertex fetch");
    auto raw=r.physical_read(vf.physical,vf.bytes);
    float adjust=(need(r,0x2302)&1)?0.f:.5f;
    // Xenos top-left rasterization at 16.8 fixed point; retain signed
    // coordinates until after the scissor and window offset are applied.
    std::array<int32_t,3> x{},y{};
    auto fixed=[](float value){
        if(!std::isfinite(value)||std::abs(value)>16384)throw std::invalid_argument("resolve coordinate range");
        return int32_t(std::floor(double(value)*256.0+0.5));
    };
    for(unsigned n=0;n<3;++n){
        auto v=read_vertex_fetch_bytes(raw,vf,n,8,0,37,0x688);
        x[n]=fixed(v[0]+adjust);y[n]=fixed(v[1]+adjust);
    }
    auto xx=std::minmax_element(x.begin(),x.end()),yy=std::minmax_element(y.begin(),y.end());
    int32_t x0=*xx.first,x1=*xx.second,y0=*yy.first,y1=*yy.second;
    unsigned corners=0;
    for(unsigned n=0;n<3;++n){
        if((x[n]!=x0&&x[n]!=x1)||(y[n]!=y0&&y[n]!=y1))
            throw std::invalid_argument("nonrectangle resolve");
        unsigned bit=1u<<((x[n]==x1?1:0)|(y[n]==y1?2:0));
        if(corners&bit)throw std::invalid_argument("duplicate resolve corner");
        corners|=bit;
    }
    auto pixel=[](int32_t v){return int32_t(std::floor((double(v)+127.0)/256.0));};
    x0=pixel(x0);x1=pixel(x1);y0=pixel(y0);y1=pixel(y1);
    uint32_t mode=0,offset=0;
    if(r.read_register(0x2205,mode)&&(mode&0x10000)){
        offset=need(r,0x2080);
        auto s15=[](uint32_t v){v&=0x7fff;return int32_t(v)-(v&0x4000?0x8000:0);};
        x0+=s15(offset);x1+=s15(offset);y0+=s15(offset>>16);y1+=s15(offset>>16);
    }
    auto sc=xenos_scissor(r,16384,16384);
    x0=std::clamp(x0,int32_t(sc.left),int32_t(sc.right));
    x1=std::clamp(x1,int32_t(sc.left),int32_t(sc.right));
    y0=std::clamp(y0,int32_t(sc.top),int32_t(sc.bottom));
    y1=std::clamp(y1,int32_t(sc.top),int32_t(sc.bottom));
    if(x0==x1||y0==y1)return {};
    // D3D9 resolves operate on 8x8 blocks and may use a viewport/window
    // smaller than the source surface. Clamp to the aligned surface pitch.
    uint32_t left=std::min(uint32_t(x0)&~7u,pitch&~7u),right=std::min((uint32_t(x1)+7)&~7u,pitch&~7u);
    return {left,uint32_t(y0)&~7u,right,(uint32_t(y1)+7)&~7u};
}
}
namespace {
constexpr uint32_t initial_color=0xff000000u,initial_depth=0xffffff00u;
struct PhysicalPlane {
    uint32_t base,pitch_tiles,x_log,y_log;
    bool depth;
    PhysicalPlane(const TargetSpec& t,bool d):base(d?t.depth_base:t.color_base),
        pitch_tiles(((t.pitch<<(t.samples_log2==2))+79)/80),x_log(t.samples_log2==2),y_log(t.samples_log2!=0),depth(d){}
    size_t address(uint32_t x,uint32_t y,unsigned sample)const noexcept{
        uint32_t sx=(x<<x_log)+(x_log?(sample>>1):0);
        uint32_t sy=(y<<y_log)+(y_log?(sample&1):0);
        uint32_t local_x=sx%80;
        // Depth EDRAM swaps the two 40x16 sample halves in each tile.
        if(depth)local_x=(local_x+40)%80;
        return (size_t(base)+(sy/16)*pitch_tiles+sx/80)*EdramBacking::tile_words+(sy%16)*80+local_x;
    }
};
uint32_t expand_color_mask(uint16_t writes){
    if((writes&15u)==15u)return 0xffffffffu;
    uint32_t mask=0;for(unsigned c=0;c<4;++c)if(writes&(1u<<c))mask|=255u<<(8*c);return mask;
}
uint32_t depth_word(float z,uint8_t stencil){
    return (uint32_t(std::lround(double(std::clamp(z,0.f,1.f))*16777215.0))<<8)|stencil;
}
uint32_t depth_mask(uint16_t writes){return (writes&16u?0xffffff00u:0u)|(writes>>8);}
float unpack_depth(uint32_t packed){return float(packed>>8)/16777215.f;}
}
void pack_resolve_rgba8(uint8_t* out,size_t span,const Texture& image,uint32_t pitch,Scissor r,unsigned endian,bool rb_swap){
    if(!out||endian>3||!pitch||pitch%32||r.left>r.right||r.top>r.bottom||
       r.right>image.width||r.bottom>image.height||r.right>pitch||
       (r.left&3)||(r.right&3)||image.pixel_count()!=size_t(image.width)*image.height)
        throw std::invalid_argument("resolve pack bounds");
    // The 4-byte macro address is exactly 4096 times the macro tile
    // index. All pipe/bank/micro addresses are invariant within a tile.
    static constexpr auto offsets=[]{
        std::array<uint16_t,32*8> a{};
        for(unsigned y=0;y<32;++y)for(unsigned x=0;x<32;x+=4){
            unsigned linear=((y/2%8)*8+x%8)*4,pipe=(x/8)^((y/8%2)*2);
            a[y*8+x/4]=uint16_t((linear&15)|((y&1)<<4)|((linear&16)<<1)|
                (pipe<<6)|((linear&224)<<3)|((y/16)<<11));
        }
        return a;
    }();
    if(r.left==r.right||r.top==r.bottom)return;
    const size_t last_tile=size_t((r.bottom-1)/32)*(pitch/32)+(r.right-1)/32;
    if((last_tile+1)*4096>span)throw std::invalid_argument("resolve pack extent");
    // Macro tiles are a permutation of all 1024 words. For a proved
    // uniform image use a contiguous 4 KiB tile instead of 256 swizzles.
    // Edge tiles still touch only the requested rectangle.
    const auto& pixels=image.pixels();
    const auto first=pixels.front();
    const bool uniform=std::all_of(pixels.begin(),pixels.end(),[&](uint32_t v){return v==first;});
    std::array<uint32_t,1024> solid_tile;
    if(uniform){
        uint32_t word=first;
        if(rb_swap)word=(word&0xff00ff00u)|((word&255)<<16)|((word>>16)&255);
        constexpr unsigned lanes[]={0,1,3,2};
        uint32_t packed=0;auto* raw=reinterpret_cast<uint8_t*>(&packed);
        for(unsigned c=0;c<4;++c)raw[c^lanes[endian]]=uint8_t(word>>(8*c));
        solid_tile.fill(packed);
    }
    for(unsigned ty=r.top/32;ty<=(r.bottom-1)/32;++ty)
      for(unsigned tx=r.left/32;tx<=(r.right-1)/32;++tx){
        uint8_t* tile=out+(size_t(ty)*(pitch/32)+tx)*4096;
        const unsigned x0=std::max(r.left,tx*32),x1=std::min(r.right,(tx+1)*32);
        const unsigned y0=std::max(r.top,ty*32),y1=std::min(r.bottom,(ty+1)*32);
        if(uniform&&x1-x0==32&&y1-y0==32){
            std::memcpy(tile,solid_tile.data(),4096);continue;
        }
        for(unsigned y=y0;y<y1;++y){
            const uint32_t* src=pixels.data()+size_t(y)*image.width+x0;
            const auto* lane=offsets.data()+(y%32)*8+(x0%32)/4;
            for(unsigned x=x0;x<x1;x+=4,src+=4,++lane){
                uint8_t* dst=tile+*lane;
                if(uniform){std::memcpy(dst,solid_tile.data(),16);continue;}
#if (defined(__ARM_NEON)||defined(VITA_RECOMP_TEST_NEON)) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
                auto value=vld1q_u32(src);
                if(rb_swap){
                    const auto keep=vandq_u32(value,vdupq_n_u32(0xff00ff00u));
                    const auto r=vshlq_n_u32(vandq_u32(value,vdupq_n_u32(255)),16);
                    const auto b=vandq_u32(vshrq_n_u32(value,16),vdupq_n_u32(255));
                    value=vorrq_u32(keep,vorrq_u32(r,b));
                }
                auto raw=vreinterpretq_u8_u32(value);
                if(endian==1)raw=vrev16q_u8(raw);
                else if(endian==2)raw=vrev32q_u8(raw);
                else if(endian==3)raw=vreinterpretq_u8_u16(vrev32q_u16(vreinterpretq_u16_u8(raw)));
                vst1q_u8(dst,raw);
#elif defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
                if(!rb_swap&&!endian){std::memcpy(dst,src,16);continue;}
                uint32_t packed[4];
                for(unsigned i=0;i<4;++i){
                    uint32_t rgba=src[i];
                    if(rb_swap)rgba=(rgba&0xff00ff00u)|((rgba&255)<<16)|((rgba>>16)&255);
                    if(endian==1)rgba=((rgba&0x00ff00ffu)<<8)|((rgba&0xff00ff00u)>>8);
                    else if(endian==2)rgba=__builtin_bswap32(rgba);
                    else if(endian==3)rgba=(rgba<<16)|(rgba>>16);
                    packed[i]=rgba;
                }
                std::memcpy(dst,packed,16);
#else
                constexpr unsigned lanes[]={0,1,3,2};
                for(unsigned i=0;i<4;++i){
                    uint32_t rgba=src[i];
                    if(rb_swap)rgba=(rgba&0xff00ff00u)|((rgba&255)<<16)|((rgba>>16)&255);
                    for(unsigned c=0;c<4;++c)dst[(i*4+c)^lanes[endian]]=uint8_t(rgba>>(8*c));
                }
#endif
            }
        }
      }
}
namespace {
void materialize_resolve(uint8_t* out,size_t span,const void* payload,uint64_t key){
    const auto& image=*static_cast<const Texture*>(payload);
    pack_resolve_rgba8(out,span,image,image.width,{0,0,image.width,image.height},
                      unsigned((key>>1)&3),bool(key&1));
}
}
size_t edram_sample_address(const TargetSpec& t,bool depth,uint32_t x,uint32_t y,unsigned sample){
    validate_target(t);
    if(x>=t.width||y>=t.height||sample>=(1u<<t.samples_log2))throw std::invalid_argument("EDRAM sample coordinate");
    return PhysicalPlane(t,depth).address(x,y,sample);
}
namespace {
bool same_color_projection(const TargetSpec& a,const TargetSpec& b) noexcept{
    return a.color_base==b.color_base&&a.pitch==b.pitch&&a.width==b.width&&a.height==b.height&&a.samples_log2==b.samples_log2;
}
struct TileCoverage {unsigned cols=0,rows=0;};
TileCoverage coverage(const TargetSpec& t,size_t tile) noexcept{
    const PhysicalPlane plane(t,false);
    if(tile<plane.base)return {};
    const auto i=tile-plane.base;
    const unsigned w=t.width<<plane.x_log,h=t.height<<plane.y_log;
    const auto x=(i%plane.pitch_tiles)*80,y=(i/plane.pitch_tiles)*16;
    if(x>=w||y>=h)return {};
    return {unsigned(std::min<size_t>(80,w-x)),unsigned(std::min<size_t>(16,h-y))};
}
std::bitset<EdramBacking::tile_count> color_tiles(const TargetSpec& t){
    std::bitset<EdramBacking::tile_count> mask;
    const PhysicalPlane plane(t,false);
    const unsigned w=t.width<<plane.x_log,h=t.height<<plane.y_log;
    for(unsigned y=0;y<(h+15)/16;++y)for(unsigned x=0;x<(w+79)/80;++x)
        mask.set(plane.base+y*plane.pitch_tiles+x);
    return mask;
}
bool any_live(const std::bitset<EdramBacking::tile_count>& mask,size_t first,size_t count) noexcept{
    for(size_t i=first;i<first+count;++i)if(mask[i])return true;
    return false;
}
}
uint32_t EdramBacking::read(size_t address,uint32_t initial)const{
    if(address>=tile_count*tile_words)return initial;
    const auto index=address/tile_words,word=address%tile_words;
    for(const auto& p:projections_){
        const PhysicalPlane plane(p.spec,false);
        if(!p.live[index])continue;
        auto tile=index-plane.base;
        const auto x=(tile%plane.pitch_tiles*80+word%80)>>plane.x_log;
        const auto y=(tile/plane.pitch_tiles*16+word/80)>>plane.y_log;
        if(x<p.spec.width&&y<p.spec.height){
            const auto offset=y*p.spec.width+x;
            const auto mask=p.masks.empty()?0xffffffffu:expand_color_mask(p.masks[offset]);
            if(!mask)return read_unprojected(address,initial);
            const auto value=p.image->pixels()[offset];
            return mask==0xffffffffu?value:(read_unprojected(address,initial_color)&~mask)|(value&mask);
        }
    }
    return read_unprojected(address,initial);
}
uint32_t EdramBacking::read_unprojected(size_t address,uint32_t initial)const noexcept{
    if(address>=tile_count*tile_words)return initial;
    const auto& tile=tiles_[address/tile_words];const auto word=address%tile_words;
    if(tile.solid)return tile.word;
    return tile.dense&&tile.dense->valid[word]?tile.dense->words[word]:initial;
}
bool EdramBacking::has_tiles(size_t first,size_t count)const noexcept{
    if(first>=tile_count||count>tile_count-first)return false;
    for(const auto& p:projections_)if(any_live(p.live,first,count))return true;
    for(size_t i=first;i<first+count;++i)if(tiles_[i].solid||tiles_[i].dense)return true;
    return false;
}
std::optional<uint32_t> EdramBacking::uniform_tiles(size_t first,size_t count,uint32_t initial)const noexcept{
    if(!count||first>=tile_count||count>tile_count-first)return {};
    for(const auto& p:projections_)if(any_live(p.live,first,count))return {};
    auto value=tiles_[first].solid?tiles_[first].word:initial;
    for(size_t i=first;i<first+count;++i){
        const auto& t=tiles_[i];
        if(t.dense||(t.solid?t.word:initial)!=value)return {};
    }
    return value;
}
bool EdramBacking::publish_color(const TargetSpec& t,std::shared_ptr<const Texture> image,std::vector<uint8_t> masks){
    validate_target(t);
    if(!image||image->depth24||image->width!=t.width||image->height!=t.height||
       image->pixel_count()!=size_t(t.width)*t.height)throw std::invalid_argument("EDRAM projection shape");
    if(!masks.empty()&&(masks.size()!=image->pixel_count()||
       std::any_of(masks.begin(),masks.end(),[](uint8_t mask){return mask>15;})))
        throw std::invalid_argument("EDRAM projection masks");
    if(!masks.empty()&&std::all_of(masks.begin(),masks.end(),[](uint8_t m){return m==15;}))masks.clear();
    const size_t charge=image->pixel_count()*sizeof(uint32_t)+masks.size();
    if(charge>projection_budget)return false;
    // Tile ownership, not logical target identity: each physical tile has
    // at most one projected producer. Complete covered rectangles can retire
    // old lanes even across MSAA/pitch changes. Edge padding survives.
    auto live=color_tiles(t);
    for(size_t i=0;i<projections_.size();++i){
        auto& old=projections_[i];
        if(same_color_projection(t,old.spec)&&old.live==live){
            bool replaces=masks.empty();
            if(!replaces&&!old.masks.empty()){
                replaces=true;
                for(size_t n=0;n<masks.size();++n)if(old.masks[n]&~masks[n]){replaces=false;break;}
            }
            if(replaces&&projected_bytes_-old.charge+charge<=projection_budget){
                projected_bytes_=projected_bytes_-old.charge+charge;
                old.image=std::move(image);old.charge=charge;old.masks=std::move(masks);
                if(old.masks.empty())drop_covered_tiles(t);
                ++projection_replacements_;return true;
            }
        }
    }
    // Reserve before mutating older ownership; installation must not
    // leave an uncovered tile if allocating the vector fails.
    projections_.reserve(projections_.size()+1);
    // First materialize partial overlaps (potentially throwing), then
    // retire superseded tiles in a no-throw transaction.
    for(size_t i=0;i<projections_.size();++i){
        const auto overlaps=projections_[i].live&live;
        for(size_t tile=0;tile<tile_count;++tile)if(overlaps[tile]){
            const auto a=coverage(t,tile),b=coverage(projections_[i].spec,tile);
            if(!masks.empty()||a.cols<b.cols||a.rows<b.rows)materialize_tile(i,tile);
        }
    }
    erase_empty_projections();
    // Budget eviction can also throw; do it before dropping old data.
    // Account for projections wholly covered by the incoming resource.
    auto retained=[&]{
        size_t bytes=0,count=0;
        for(const auto& old:projections_)if((old.live&~live).any()){bytes+=old.charge;++count;}
        return std::pair{bytes,count};
    };
    while(!projections_.empty()){
        const auto [bytes,count]=retained();
        if(bytes+charge<=projection_budget&&count<max_targets)break;
        materialize_projection(0);
    }
    for(auto& old:projections_){
        const auto retired=old.live&live;
        projection_tiles_retired_+=retired.count();
        old.live&=~live;
        if(retired.any()&&old.live.none())++projection_replacements_;
    }
    erase_empty_projections();
    projections_.push_back({t,std::move(image),charge,live,std::move(masks)});projected_bytes_+=charge;
    if(projections_.back().masks.empty())drop_covered_tiles(t);
    return true;
}
std::shared_ptr<const Texture> EdramBacking::prepare_color(const TargetSpec& t,bool* all_samples){
    validate_target(t);
    // Binding alone observes neither plane. Exact complete color views
    // can be handed directly to GXM; mismatched views stay in physical
    // tile ownership until a real CPU or partial color consumer arrives.
    const auto live=color_tiles(t);
    for(const auto& p:projections_)if(same_color_projection(t,p.spec)&&p.live==live&&(p.masks.empty()||all_samples)){
        if(all_samples)*all_samples=p.masks.empty();
        ++projection_hits_;return p.image;
    }
    // Same physical tile pitch/base, different representative sample grid.
    // A complete old projection may supply sample zero for every new
    // pixel without expanding any tile. No arbitrary tile gather,
    // uncovered edges, or partial old sample mask are inferred.
    const PhysicalPlane dest(t,false);
    for(const auto& p:projections_){
        const PhysicalPlane src(p.spec,false);
        if(src.base!=dest.base||src.pitch_tiles!=dest.pitch_tiles||
           (live&~p.live).any()||!p.masks.empty()||
           (uint64_t(t.width)<<dest.x_log)>(uint64_t(p.spec.width)<<src.x_log)||
           (uint64_t(t.height)<<dest.y_log)>(uint64_t(p.spec.height)<<src.y_log))continue;
        const bool all=dest.x_log<=src.x_log&&dest.y_log<=src.y_log;
        if(!all&&!all_samples)continue;
        auto source=p.image;
        PhysicalColorView grid{uint8_t(src.x_log),uint8_t(src.y_log),uint8_t(dest.x_log),uint8_t(dest.y_log),all};
        // Compose an integer point expansion with an equal-pitch physical
        // grid change BEFORE constructing a second lazy pixel program.
        // floor(floor(x*2^dest/2^source)/k) is floor(x/(k*2^source/2^dest))
        // when the final scale is integral. Only full uncropped extents
        // can become a normalized root binding; channel/partial views
        // retain their ordinary address-exact materializer.
        if(auto scale=point_scale_binding(source,Filter::point,Address::clamp,Address::clamp);scale.root){
            auto root=scale.root;
            if((uint64_t(t.width)<<dest.x_log)==(uint64_t(source->width)<<src.x_log)&&
               (uint64_t(t.height)<<dest.y_log)==(uint64_t(source->height)<<src.y_log)&&
               t.width>=root->width&&t.height>=root->height&&
               t.width%root->width==0&&t.height%root->height==0){
                auto view=point_scaled_texture(std::move(root),t.width,t.height);
                if(scale.swizzle!=0x688)view=channel_texture_view(view,scale.swizzle);
                if(all_samples)*all_samples=all;
                ++projection_hits_;++projection_grid_hits_;return view;
            }
        }
        auto image=std::make_shared<Texture>();image->width=t.width;image->height=t.height;
        auto w=t.width,h=t.height;
        image->deferred=std::make_shared<DeferredTexturePixels>(size_t(w)*h,[source,w,h,grid]{
            const auto& pixels=source->pixels();RenderPixels output(size_t(w)*h);
            for(unsigned y=0;y<h;++y){
                const auto row=size_t((y<<grid.dest_y)>>grid.source_y)*source->width;
                for(unsigned x=0;x<w;++x)output[size_t(y)*w+x]=pixels[row+((x<<grid.dest_x)>>grid.source_x)];
            }
            return output;
        },source,0x688,grid);
        if(all_samples)*all_samples=all;
        ++projection_hits_;++projection_grid_hits_;return image;
    }
    return {};
}
void EdramBacking::erase_empty_projections() noexcept{
    for(size_t i=0;i<projections_.size();)if(projections_[i].live.none()){
        projected_bytes_-=projections_[i].charge;
        projections_.erase(projections_.begin()+i);
    }else ++i;
}
void EdramBacking::retire_tile(size_t tile){
    for(auto& p:projections_)if(p.live[tile]){p.live.reset(tile);++projection_tiles_retired_;}
    erase_empty_projections();
}
void EdramBacking::materialize_range(size_t first,size_t count){
    if(first>=tile_count||count>tile_count-first)throw std::invalid_argument("EDRAM projection range");
    for(size_t i=0;i<projections_.size();++i){
        if(!any_live(projections_[i].live,first,count))continue;
        for(size_t tile=first;tile<first+count;++tile)if(projections_[i].live[tile])materialize_tile(i,tile);
    }
    erase_empty_projections();
}
void EdramBacking::drop_covered_tiles(const TargetSpec& t) noexcept{
    const PhysicalPlane plane(t,false);
    // Old physical words under completely covered tiles are superseded.
    // Keep partially covered edge tiles for untouched pitch padding.
    const unsigned w=t.width<<plane.x_log,h=t.height<<plane.y_log;
    for(unsigned ty=0;ty<h/16;++ty)for(unsigned tx=0;tx<w/80;++tx){
        auto& tile=tiles_[plane.base+ty*plane.pitch_tiles+tx];
        if(tile.dense){tile.dense.reset();--dense_count_;}
        if(tile.solid){tile.solid=false;--solid_count_;}
    }
}
void EdramBacking::write_run(size_t address,const uint32_t* source,size_t count){
    auto& tile=tiles_[address/tile_words];const auto offset=address%tile_words;
    auto& dense=materialize(tile);
    std::copy_n(source,count,dense.words.begin()+offset);
    for(size_t i=offset;i<offset+count;++i)dense.valid.set(i);
}
void EdramBacking::materialize_tile(size_t i,size_t index){
    auto& p=projections_[i];const auto& t=p.spec;
    if(!p.live[index])return;
    const auto& pixels=p.image->pixels();
    const PhysicalPlane plane(t,false);
    const auto [cols,rows]=coverage(t,index);
    const size_t tile=index*tile_words;
    const auto tx=(index-plane.base)%plane.pitch_tiles,ty=(index-plane.base)/plane.pitch_tiles;
    std::array<uint32_t,80> expanded{};
    for(unsigned y=0;y<rows;++y){
        const auto* row=pixels.data()+size_t((ty*16+y)>>plane.y_log)*t.width+((tx*80)>>plane.x_log);
        if(!p.masks.empty()){
            const auto* mask=p.masks.data()+size_t((ty*16+y)>>plane.y_log)*t.width+((tx*80)>>plane.x_log);
            for(unsigned x=0;x<cols;++x){
                const auto m=expand_color_mask(mask[x>>plane.x_log]);
                if(m)write_unprojected(tile+y*80+x,row[x>>plane.x_log],m,initial_color);
            }
        }else if(plane.x_log){
            for(unsigned x=0;x<cols;++x)expanded[x]=row[x>>1];
            write_run(tile+y*80,expanded.data(),cols);
        }else write_run(tile+y*80,row,cols);
    }
    // Keep this tile live if the pixel fetch or allocation failed. Other
    // completed tiles remain consistent, so a retry is safe.
    p.live.reset(index);++projection_tiles_materialized_;
    if(p.live.none())++projection_materializations_;
}
void EdramBacking::materialize_projection(size_t i){
    for(size_t tile=0;tile<tile_count;++tile)if(projections_[i].live[tile])materialize_tile(i,tile);
    erase_empty_projections();
}
EdramBacking::Dense& EdramBacking::materialize(Tile& tile){
    if(!tile.dense){
        auto dense=std::make_unique<Dense>();
        if(tile.solid){dense->words.fill(tile.word);dense->valid.set();tile.solid=false;--solid_count_;}
        tile.dense=std::move(dense);++dense_count_;
    }
    return *tile.dense;
}
void EdramBacking::write(size_t address,uint32_t value,uint32_t mask,uint32_t initial){
    if(!mask)return;
    if(address>=tile_count*tile_words)throw std::invalid_argument("EDRAM backing write extent");
    materialize_range(address/tile_words,1);
    write_unprojected(address,value,mask,initial);
}
void EdramBacking::write_unprojected(size_t address,uint32_t value,uint32_t mask,uint32_t initial){
    auto& tile=tiles_[address/tile_words];auto word=address%tile_words;
    if(tile.solid&&((tile.word^value)&mask)==0)return;
    auto& dense=materialize(tile);
    if(mask==0xffffffffu)dense.words[word]=value;
    else{auto prior=dense.valid[word]?dense.words[word]:initial;dense.words[word]=(prior&~mask)|(value&mask);}
    dense.valid.set(word);
}
void EdramBacking::fill_run(size_t address,size_t count,uint32_t value,uint32_t mask,uint32_t initial){
    if(address>=tile_count*tile_words||count>tile_words-address%tile_words)
        throw std::invalid_argument("EDRAM fill run extent");
    if(!count||!mask)return;
    if(count==tile_words&&mask==0xffffffffu)retire_tile(address/tile_words);
    else materialize_range(address/tile_words,1);
    auto& tile=tiles_[address/tile_words];const auto offset=address%tile_words;
    if(count==tile_words&&(mask==0xffffffffu||!tile.dense)){
        value=mask==0xffffffffu?value:((tile.solid?tile.word:initial)&~mask)|(value&mask);
        if(tile.dense){tile.dense.reset();--dense_count_;}
        if(!tile.solid){tile.solid=true;++solid_count_;}
        tile.word=value;return;
    }
    if(tile.solid&&((tile.word^value)&mask)==0)return;
    auto& dense=materialize(tile);
    if(mask==0xffffffffu)std::fill_n(dense.words.begin()+offset,count,value);
    else for(size_t i=offset;i<offset+count;++i)
        dense.words[i]=((dense.valid[i]?dense.words[i]:initial)&~mask)|(value&mask);
    for(size_t i=offset;i<offset+count;++i)dense.valid.set(i);
}
namespace {
// Full physical lanes of a certified uniform plane: fill complete EDRAM
// tiles contiguously, handle pitch padding and depth half-swaps at edges.
void archive_uniform(EdramBacking& backing,const TargetSpec& t,bool depth,uint32_t word,uint32_t mask=0xffffffffu){
    const auto initial=depth?initial_depth:initial_color;
    const PhysicalPlane plane(t,depth);
    const unsigned w=t.width<<plane.x_log,h=t.height<<plane.y_log;
    for(unsigned ty=0;ty<(h+15)/16;++ty)for(unsigned tx=0;tx<(w+79)/80;++tx){
        const size_t tile=(size_t(plane.base)+ty*plane.pitch_tiles+tx)*EdramBacking::tile_words;
        const unsigned cols=std::min(80u,w-tx*80),rows=std::min(16u,h-ty*16);
        if(cols==80&&rows==16){backing.fill_run(tile,EdramBacking::tile_words,word,mask,initial);continue;}
        for(unsigned y=0;y<rows;++y){
            const auto row=tile+y*80;
            if(!depth||cols==80)backing.fill_run(row,cols,word,mask,initial);
            else{
                backing.fill_run(row+40,std::min(cols,40u),word,mask,initial);
                if(cols>40)backing.fill_run(row,cols-40,word,mask,initial);
            }
        }
    }
}
}
ReferenceTargetRenderer::Entry& ReferenceTargetRenderer::open_target(const TargetSpec& t){
    validate_target(t);
    if(targets_.size()>=max_targets)throw std::invalid_argument("new target budget");
    for(const auto& e:targets_)if(targets_overlap(t,e.spec))throw std::invalid_argument("reference target alias");
    Entry e{t,{},{},0,false,initial_color,{}};
    auto& s=e.surface;const size_t n=size_t(t.width)*t.height;
    if(backing_)e.color_seed=backing_->prepare_color(t,&e.color_seed_all_samples);
    // Keep allocation capacity across the title's alternating 320x240
    // MSAA / 640x480 single-sample bindings. The vectors are resized and
    // their authoritative lanes initialized below; stale bytes are never
    // promoted merely because an old allocation had a different shape.
    if(spare_surface_)s=std::move(*spare_surface_);
    spare_surface_.reset();
    s.color.width=t.width;s.color.height=t.height;s.color.depth24=false;s.color.depth_swizzle=0x688;
    s.color.rgba.resize(n);s.depth.resize(n);s.stencil.resize(n);
    if(!backing_){
        std::fill(s.color.rgba.begin(),s.color.rgba.end(),initial_color);
        std::fill(s.depth.begin(),s.depth.end(),1.f);std::fill(s.stencil.begin(),s.stencil.end(),0);
    }
    if(backing_){
        s.writes.assign(n,0);
        // Avoid a full tiled read for freshly bound planes just because
        // an unrelated EDRAM range was archived earlier.
        const auto tile_count=target_tiles(t);
        const auto color_value=e.color_seed?std::optional<uint32_t>{}:backing_->uniform_tiles(t.color_base,tile_count,initial_color);
        const auto depth_value=backing_->uniform_tiles(t.depth_base,tile_count,initial_depth);
        e.uniform_color=color_value;
        e.color_backing_pending=!color_value&&!e.color_seed;
        if(color_value)std::fill(s.color.rgba.begin(),s.color.rgba.end(),*color_value);
        if(depth_value){
            e.uniform_depth=std::make_pair(unpack_depth(*depth_value),uint8_t(*depth_value));
            std::fill(s.depth.begin(),s.depth.end(),e.uniform_depth->first);std::fill(s.stencil.begin(),s.stencil.end(),e.uniform_depth->second);
        }else{
            e.uniform_depth.reset();e.depth_known=false;e.depth_all_samples=false;e.depth_backing_pending=true;
        }
    }
    targets_.push_back(std::move(e));return targets_.back();
}
void ReferenceTargetRenderer::restore_edram_target(const TargetSpec& t){
    if(!backing_)throw std::invalid_argument("EDRAM transfer disabled");
    (void)open_target(t);
}
void ReferenceTargetRenderer::materialize_color(Entry& e){
    if(e.color_seed){
        const auto& pixels=e.color_seed->pixels();
        std::copy(pixels.begin(),pixels.end(),e.surface.color.rgba.begin());
        e.color_seed.reset();++color_restores_;
    }else if(e.color_backing_pending){
        const auto& t=e.spec;const PhysicalPlane color(t,false);
        backing_->materialize_range(t.color_base,target_tiles(t));
        for(uint32_t y=0;y<t.height;++y)for(uint32_t x=0;x<t.width;++x)
            e.surface.color.rgba[size_t(y)*t.width+x]=backing_->read_unprojected(color.address(x,y,0),initial_color);
        e.color_backing_pending=false;++color_restores_;
    }
}
void ReferenceTargetRenderer::materialize_depth(Entry& e){
    if(!e.depth_backing_pending)return;
    const auto& t=e.spec;const PhysicalPlane depth(t,true);
    backing_->materialize_range(t.depth_base,target_tiles(t));
    for(uint32_t y=0;y<t.height;++y)for(uint32_t x=0;x<t.width;++x){
        const size_t i=size_t(y)*t.width+x;
        const auto z=backing_->read_unprojected(depth.address(x,y,0),initial_depth);
        e.surface.depth[i]=unpack_depth(z);e.surface.stencil[i]=uint8_t(z);
    }
    e.depth_backing_pending=false;++depth_restores_;
}
bool ReferenceTargetRenderer::can_archive_native_color(const TargetSpec& t){
    if(!backing_||size_t(t.width)*t.height*(t.samples_log2?5:4)>EdramBacking::projection_budget)return false;
    for(auto& e:targets_)if(e.spec==t)return true;
    throw std::invalid_argument("unknown native archive target");
}
bool ReferenceTargetRenderer::discard_native_color(const TargetSpec& t,std::shared_ptr<const Texture> image){
    if(!can_archive_native_color(t))return false;
    auto it=std::find_if(targets_.begin(),targets_.end(),[&](const auto& e){return e.spec==t;});
    if(it==targets_.end())throw std::invalid_argument("unknown native archive target");
    flush_metadata(*it);
    std::vector<uint8_t> masks;
    if(t.samples_log2&&!std::all_of(it->surface.writes.begin(),it->surface.writes.end(),[](uint16_t m){return (m&15)==15;})){
        masks.reserve(it->surface.writes.size());
        for(auto m:it->surface.writes)masks.push_back(uint8_t(m&15));
    }
    if(!backing_->publish_color(t,std::move(image),std::move(masks)))return false;
    archive(*it,true);
    spare_surface_=std::move(it->surface);targets_.erase(it);
    return true;
}
void ReferenceTargetRenderer::archive(Entry& e,bool color_projected){
    flush_metadata(e);
    if(!backing_)return;
    const auto& t=e.spec;const auto& s=e.surface;
    if(s.writes.size()!=s.color.rgba.size())throw std::logic_error("EDRAM write mask invariant");
    const PhysicalPlane color(t,false),depth(t,true);const unsigned samples=1u<<t.samples_log2;
    // full_color alone also covers sample-zero-only CPU adoption in some
    // paths; only archive a whole plane if every actual write mask agrees.
    const bool skip_color=color_projected||bool(e.color_seed)||e.color_backing_pending||
        std::none_of(s.writes.begin(),s.writes.end(),[](uint16_t m){return (m&15)!=0;});
    const bool solid_color=!skip_color&&e.uniform_color&&e.full_color&&std::all_of(s.writes.begin(),s.writes.end(),[](uint16_t m){return (m&15)==15;});
    const uint32_t solid_depth=e.uniform_depth?depth_mask(e.depth_uniform_mask):0;
    if(skip_color&&!solid_depth&&std::none_of(s.writes.begin(),s.writes.end(),[](uint16_t m){return depth_mask(m)!=0;}))return;
    if(solid_color)archive_uniform(*backing_,t,false,*e.uniform_color);
    if(solid_depth)archive_uniform(*backing_,t,true,depth_word(e.uniform_depth->first,e.uniform_depth->second),solid_depth);
    if((skip_color||solid_color)&&solid_depth==0xffffffffu)return;
    if(!skip_color&&!solid_color)backing_->materialize_range(t.color_base,target_tiles(t));
    const bool dirty_depth=std::any_of(s.writes.begin(),s.writes.end(),[&](uint16_t m){return (depth_mask(m)&~solid_depth)!=0;});
    if(dirty_depth)backing_->materialize_range(t.depth_base,target_tiles(t));
    for(uint32_t y=0;y<t.height;++y)for(uint32_t x=0;x<t.width;++x){
        size_t i=size_t(y)*t.width+x;auto dirty=s.writes[i];if(!dirty)continue;
        uint32_t cm=(skip_color||solid_color)?0:expand_color_mask(dirty),dm=depth_mask(dirty)&~solid_depth;
        if(!cm&&!dm)continue;
        uint32_t c=s.color.rgba[i],z=dm?depth_word(s.depth[i],s.stencil[i]):0;
        for(unsigned sample=0;sample<samples;++sample){
            if(cm)backing_->write_unprojected(color.address(x,y,sample),c,cm,initial_color);
            if(dm)backing_->write_unprojected(depth.address(x,y,sample),z,dm,initial_depth);
        }
    }
}
void ReferenceTargetRenderer::raster(const Frame& f,Entry& e,bool preserve){
    if(!preserve||fully_overwrites_target(f,e.spec.width,e.spec.height)){e.color_seed.reset();e.color_backing_pending=false;}
    else if(std::any_of(f.draws.begin(),f.draws.end(),[](const Draw& d){return d.color_mask!=0;}))materialize_color(e);
    e.uniform_color.reset();
    if(!preserve)e.depth_backing_pending=false;
    else if(std::any_of(f.draws.begin(),f.draws.end(),native_needs_depth))materialize_depth(e);
    if(!preserve){
        e.uniform_depth={{1.f,0}};e.depth_known=true;e.depth_all_samples=true;e.depth_mask_full=true;e.depth_uniform_mask=0xff10u;
    }
    if(std::any_of(f.draws.begin(),f.draws.end(),native_writes_depth))invalidate_depth(e);
    // Preserve draw ordering; only programmable small-mesh passes attempt
    // replay. Native-lowered runs stay on the ordinary fast path.
    if(!preserve||std::none_of(f.draws.begin(),f.draws.end(),[](const Draw& d){return bool(d.programmable);})){
        reference_submit(f,e.surface,e.spec.width,e.spec.height,preserve,bool(backing_));return;
    }
    for(const auto& d:f.draws){
        if(replay_cache_.submit(f,d,e.surface,bool(backing_)))continue;
        Frame single=f;single.draws={d};
        reference_submit(single,e.surface,e.spec.width,e.spec.height,true,bool(backing_));
    }
}
bool ReferenceTargetRenderer::replay_full_color(const TargetSpec& spec,const Frame& frame){
    if(frame.draws.size()!=1||!frame.draws[0].programmable||(!replay_cache_.hits()&&!replay_cache_.misses()))return false;
    const auto& d=frame.draws[0];
    for(auto& e:targets_)if(e.spec==spec){
        if(native_needs_depth(d)){flush_metadata(e);materialize_depth(e);}
        if(replay_cache_.replay_full_color(frame,d,e.surface,bool(backing_))){
            e.color_seed.reset();e.color_backing_pending=false;e.full_color=true;e.uniform_color.reset();if(native_writes_depth(d))invalidate_depth(e);++submissions_;return true;
        }
        return false;
    }
    return false;
}
void ReferenceTargetRenderer::submit(const TargetSpec& t,const Frame& f,bool preserve){
    validate_target(t);
    auto it=std::find_if(targets_.begin(),targets_.end(),[&](const auto& e){return e.spec==t;});
    if(it==targets_.end()){
        if(preserve)throw std::invalid_argument("new target preservation");
        // A new binding starts with raw tile contents, not an implicit
        // clearing of any archived physical sample. Native-only remains
        // the old deterministic initial surface.
        auto& entry=open_target(t);
        raster(f,entry,true);
        if(fully_overwrites_target(f,t.width,t.height))entry.full_color=true;
        ++submissions_;return;
    }
    if(!preserve||fully_overwrites_planes(f))drop_metadata(*it);
    else if(std::any_of(f.draws.begin(),f.draws.end(),native_needs_depth))flush_metadata(*it);
    // Depth-independent CPU overlays neither consume nor alter the
    // journaled depth/stencil. Their color coverage ORs into the same
    // masks and cannot invalidate pending metadata. Leave the journal
    // intact until a real depth consumer/ownership transfer.
    raster(f,*it,preserve);
    if(!preserve||fully_overwrites_target(f,t.width,t.height))it->full_color=true;
    ++submissions_;
}
void ReferenceTargetRenderer::prepare_native(const TargetSpec& t,bool preserve){
    auto it=std::find_if(targets_.begin(),targets_.end(),[&](const auto& e){return e.spec==t;});
    if(it==targets_.end()){
        if(preserve)throw std::invalid_argument("new hybrid target preservation");
        (void)open_target(t);return;
    }
    if(!preserve){
        drop_metadata(*it);it->full_color=true;it->color_seed.reset();it->color_backing_pending=false;
        auto& s=it->surface;
        if(it->uniform_color!=initial_color)std::fill(s.color.rgba.begin(),s.color.rgba.end(),initial_color);
        it->uniform_color=initial_color;
        uniform_depth_write(*it,{1.f,0},0xff10u);
        if(backing_)std::fill(s.writes.begin(),s.writes.end(),0xff1fu);
    }
}
void ReferenceTargetRenderer::adopt_native_color(const TargetSpec& t,Texture image){
    if(image.deferred)image=image.cpu_copy();
    if(image.width!=t.width||image.height!=t.height||
       image.rgba.size()!=size_t(t.width)*t.height||image.depth24)
        throw std::invalid_argument("invalid native color handoff");
    for(auto& e:targets_)if(e.spec==t){
        e.color_seed.reset();e.color_backing_pending=false;e.surface.color=std::move(image);e.uniform_color.reset();
        const auto first=e.surface.color.rgba.front();
        if(std::all_of(e.surface.color.rgba.begin(),e.surface.color.rgba.end(),[&](uint32_t v){return v==first;}))e.uniform_color=first;
        // For one physical sample per pixel, every lane equals the
        // authoritative native plane, including preserved old pixels.
        if(backing_&&!t.samples_log2){e.full_color=true;for(auto& dirty:e.surface.writes)dirty|=15u;}
        return;
    }
    throw std::invalid_argument("unknown native color target");
}
// A fully overwritten color plane is independently authoritative across
// all MSAA samples. Publish immediately so later discard can retain
// the immutable lease without copying it into the dense placeholder.
void ReferenceTargetRenderer::adopt_full_color_lease(const TargetSpec& t,std::shared_ptr<const Texture> image){
    if(!image||image->depth24||image->width!=t.width||image->height!=t.height||
       image->pixel_count()!=size_t(t.width)*t.height)throw std::invalid_argument("invalid full color lease");
    for(auto& e:targets_)if(e.spec==t){
        if(backing_&&!backing_->publish_color(t,image)){
            mark_full_native_color(t);adopt_native_color(t,image->cpu_copy());return;
        }
        mark_full_native_color(t);
        e.color_seed=std::move(image);e.color_seed_all_samples=true;
        return;
    }
    throw std::invalid_argument("unknown full color lease target");
}
void ReferenceTargetRenderer::invalidate_depth(Entry& e){
    e.uniform_depth.reset();e.depth_known=false;
}
void ReferenceTargetRenderer::uniform_depth_write(Entry& e,std::pair<float,uint8_t> value,uint16_t mask){
    if(mask==0xff10u)e.depth_backing_pending=false;
    else materialize_depth(e);
    auto& s=e.surface;
    if(mask&16u){
        if(!e.uniform_depth||e.uniform_depth->first!=value.first)std::fill(s.depth.begin(),s.depth.end(),value.first);
    }
    if(mask&0xff00u){
        // Proof supplies the post-mask value for the entire plane.
        if(!e.uniform_depth||e.uniform_depth->second!=value.second)std::fill(s.stencil.begin(),s.stencil.end(),value.second);
    }
    if(backing_&&!e.depth_mask_full)for(auto& dirty:s.writes)dirty|=mask;
    e.depth_uniform_mask|=mask;
    if(e.depth_uniform_mask==0xff10u){e.depth_mask_full=true;e.depth_all_samples=true;}
    e.uniform_depth=value;e.depth_known=true;
}
std::optional<std::pair<float,uint8_t>> ReferenceTargetRenderer::uniform_depth(const TargetSpec& t){
    for(auto& e:targets_)if(e.spec==t){
        flush_metadata(e);materialize_depth(e);
        if(e.depth_known)return e.uniform_depth;
        const auto& s=e.surface;
        const auto z=s.depth.front();const auto st=s.stencil.front();
        if(std::all_of(s.depth.begin(),s.depth.end(),[&](float v){return v==z;})&&
           std::all_of(s.stencil.begin(),s.stencil.end(),[&](uint8_t v){return v==st;}))e.uniform_depth=std::make_pair(z,st);
        e.depth_known=true;return e.uniform_depth;
    }
    throw std::invalid_argument("unknown native depth target");
}
std::optional<NativeDepthSeed> ReferenceTargetRenderer::native_depth_seed(const TargetSpec& t){
    for(auto& e:targets_)if(e.spec==t){
        flush_metadata(e);materialize_depth(e);
        return make_native_depth_seed(e.surface,t.width,t.height);
    }
    throw std::invalid_argument("unknown native depth target");
}
bool ReferenceTargetRenderer::all_color_samples_written(const TargetSpec& t) const{
    for(const auto& e:targets_)if(e.spec==t){
        if(!t.samples_log2||!backing_||e.full_color)return true;
        return std::all_of(e.surface.writes.begin(),e.surface.writes.end(),[](uint16_t v){return (v&15)==15;});
    }
    throw std::invalid_argument("unknown native color target");
}
void ReferenceTargetRenderer::mark_full_native_color(const TargetSpec& t){
    for(auto& e:targets_)if(e.spec==t){
        e.uniform_color.reset();e.color_seed.reset();e.color_backing_pending=false;
        if(!e.full_color){e.full_color=true;for(auto& mask:e.surface.writes)mask|=15;}
        return;
    }
    throw std::invalid_argument("unknown native full color target");
}
void ReferenceTargetRenderer::drop_metadata(Entry& e){
    metadata_dropped_+=e.pending.size();e.pending.clear();e.pending_bytes=0;
}
void ReferenceTargetRenderer::flush_metadata(Entry& e){
    for(const auto& f:e.pending){
        if(std::any_of(f.draws.begin(),f.draws.end(),native_needs_depth))materialize_depth(e);
        if(std::any_of(f.draws.begin(),f.draws.end(),native_writes_depth))invalidate_depth(e);
        reference_submit(f,e.surface,e.spec.width,e.spec.height,true,bool(backing_),true,e.spec.samples_log2&&!e.full_color);
        ++metadata_replayed_;
    }
    e.pending.clear();e.pending_bytes=0;
}
size_t ReferenceTargetRenderer::deferred_metadata_count() const noexcept{
    size_t n=0;for(const auto& e:targets_)n+=e.pending.size();return n;
}
void ReferenceTargetRenderer::update_metadata(const TargetSpec& t,const Frame& f){
    for(auto& e:targets_)if(e.spec==t){
        if(std::any_of(f.draws.begin(),f.draws.end(),[](const Draw& d){return d.color_mask!=0;}))e.uniform_color.reset();
        flush_metadata(e);
        if(std::any_of(f.draws.begin(),f.draws.end(),native_needs_depth))materialize_depth(e);
        if(std::any_of(f.draws.begin(),f.draws.end(),native_writes_depth))invalidate_depth(e);
        reference_submit(f,e.surface,t.width,t.height,true,bool(backing_),true,t.samples_log2&&!e.full_color);
        if(t.samples_log2&&fully_overwrites_target(f,t.width,t.height))e.full_color=true;
        return;
    }
    throw std::invalid_argument("unknown native metadata target");
}
bool ReferenceTargetRenderer::try_uniform_depth_only(const TargetSpec& t,const Frame& f){
    if(f.draws.empty()||std::any_of(f.draws.begin(),f.draws.end(),[](const Draw& d){return d.color_mask||d.programmable;}))return false;
    for(auto& e:targets_)if(e.spec==t){
        // Do not drop queued MSAA color coverage. Only an already proven
        // full color plane permits retiring old depth/stencil metadata.
        const bool can_drop=(!t.samples_log2||e.full_color)&&fully_overwrites_depth_stencil(f);
        if(!e.pending.empty()&&!can_drop)return false;
        auto whole=uniform_metadata_depth(f,t.width,t.height,e.uniform_depth);
        if(!whole||(!e.depth_all_samples&&whole->mask!=0xff10u))return false;
        if(can_drop)drop_metadata(e);
        uniform_depth_write(e,whole->value,whole->mask);
        ++uniform_depth_fast_;return true;
    }
    throw std::invalid_argument("unknown depth-only target");
}
bool ReferenceTargetRenderer::try_defer_depth_only(const TargetSpec& t,const Frame& f){
    // Compact, nonprogrammable depth/stencil-only draws need no native
    // color generation. Keep the exact metadata journal already required
    // for physical EDRAM; defer materialization until a genuine depth
    // consumer. Do not divert complex geometry or alpha-dependent work.
    if(f.draws.empty()||f.draws.size()>4)return false;
    for(const auto& d:f.draws)
        if(d.color_mask||d.programmable||d.alpha_test||d.count>6||native_reads_depth(d)||
           !native_writes_depth(d))return false;
    defer_metadata(t,f);
    return true;
}
void ReferenceTargetRenderer::defer_metadata(const TargetSpec& t,const Frame& f){
    for(auto& e:targets_)if(e.spec==t){
        if(std::any_of(f.draws.begin(),f.draws.end(),[](const Draw& d){return d.color_mask!=0;}))e.uniform_color.reset();
        // A guaranteed full color quad covers every lane, irrespective of
        // previous samples. Color writes are a union; no raster needed.
        if(t.samples_log2&&!e.full_color&&fully_overwrites_target(f,t.width,t.height)){
            e.full_color=true;
            for(auto& mask:e.surface.writes)mask|=15;
        }
        if((!t.samples_log2||e.full_color)&&fully_overwrites_depth_stencil(f))drop_metadata(e);
        const bool color=t.samples_log2&&!e.full_color;
        // Skip the coverage journal entirely for proven uniform depth
        // rectangles, without marking any untouched physical lanes.
        if(!color&&e.pending.empty()){
            if(auto whole=uniform_metadata_depth(f,t.width,t.height,e.uniform_depth);
               whole&&(e.depth_all_samples||whole->mask==0xff10u)){
                uniform_depth_write(e,whole->value,whole->mask);
                ++uniform_depth_fast_;return;
            }
        }
        Frame pending;
        for(auto d:f.draws){
            if(!native_writes_depth(d)&&!(color&&d.color_mask))continue;
            if(d.programmable)throw std::invalid_argument("unlowered deferred metadata");
            if(d.material==Material::texture){
                // The metadata-only early-depth path never samples color.
                // Preserve actual alpha textures only when kill may occur.
                if(!d.alpha_test){
                    pending.texture=Texture{1,1,{0xffffffff}};d.texture_slot=0;
                    d.texture_combine=TextureCombine::none;d.second_texture_slot=0;d.third_texture_slot=0;
                }else{
                    std::shared_ptr<const Texture> image=d.texture_slot?f.textures.at(d.texture_slot-1):
                        std::make_shared<const Texture>(f.texture);
                    auto it=std::find(pending.textures.begin(),pending.textures.end(),image);
                    if(it==pending.textures.end()){pending.textures.push_back(image);d.texture_slot=uint16_t(pending.textures.size());}
                    else d.texture_slot=uint16_t(it-pending.textures.begin()+1);
                }
            }
            pending.draws.push_back(d);
        }
        if(pending.draws.empty())return;
        pending.vertices=f.vertices;pending.indices=f.indices;
        size_t bytes=pending.vertices.size()*sizeof(Vertex)+pending.indices.size()*sizeof(uint16_t)+
            pending.draws.size()*sizeof(Draw)+pending.texture.rgba.size()*4;
        for(auto& tex:pending.textures)bytes+=texture_storage(*tex);
        // Bound retained resource ownership. Large batches replay immediately.
        constexpr size_t budget=2*1024*1024;
        if(e.pending_bytes+bytes>budget||e.pending.size()>=32)flush_metadata(e);
        if(bytes>budget){
            if(std::any_of(pending.draws.begin(),pending.draws.end(),native_needs_depth))materialize_depth(e);
            if(std::any_of(pending.draws.begin(),pending.draws.end(),native_writes_depth))invalidate_depth(e);
            reference_submit(pending,e.surface,t.width,t.height,true,bool(backing_),true,color);
            ++metadata_replayed_;
        }else{e.pending_bytes+=bytes;e.pending.push_back(std::move(pending));}
        return;
    }
    throw std::invalid_argument("unknown native metadata target");
}
void ReferenceTargetRenderer::clear_region(const TargetSpec& t,Scissor r,std::optional<uint32_t> color,
                                          std::optional<std::pair<float,uint8_t>> depth){
    if(r.left>r.right||r.top>r.bottom||r.right>t.width||r.bottom>t.height)
        throw std::invalid_argument("target clear bounds");
    for(auto& entry:targets_)if(entry.spec==t){
        auto& s=entry.surface;
        const bool full=!r.left&&!r.top&&r.right==t.width&&r.bottom==t.height;
        if(color){if(full){entry.color_seed.reset();entry.color_backing_pending=false;}else materialize_color(entry);}
        const bool same_color=color&&entry.uniform_color==color;
        const bool color_mask_needed=color&&!entry.full_color;
        if(full&&color){entry.full_color=true;entry.uniform_color=color;}
        else if(color&&!same_color)entry.uniform_color.reset();
        if(depth){
            if(full&&(!t.samples_log2||entry.full_color))drop_metadata(entry);
            else flush_metadata(entry);
        }
        if(depth&&full)uniform_depth_write(entry,*depth,0xff10u);
        else if(depth){materialize_depth(entry);invalidate_depth(entry);}
        // Color-only clears need no depth replay. Pending writes only OR
        // coverage masks and never overwrite the actual shadow colors.
        const uint16_t mask=(color_mask_needed?15u:0u)|(depth&&!full?0xff10u:0u);
        if((!color||same_color)&&(!depth||full)&&(!backing_||!mask)){++submissions_;return;}
        for(uint32_t y=r.top;y<r.bottom;++y){
            size_t i=size_t(y)*t.width+r.left,n=r.right-r.left;
            if(color&&!same_color)std::fill_n(s.color.rgba.begin()+i,n,*color);
            if(depth&&!full){std::fill_n(s.depth.begin()+i,n,depth->first);std::fill_n(s.stencil.begin()+i,n,depth->second);}
            if(backing_){
                if(mask)for(size_t j=0;j<n;++j)s.writes[i+j]|=mask;
            }
        }
        ++submissions_;return;
    }
    throw std::invalid_argument("unknown reference clear target");
}
void ReferenceTargetRenderer::clear_depth(const TargetSpec& t,float depth,uint8_t stencil){
    clear_region(t,{0,0,t.width,t.height},{},std::make_pair(depth,stencil));
}
void ReferenceTargetRenderer::discard(const TargetSpec& t){
    auto it=std::find_if(targets_.begin(),targets_.end(),[&](const auto& e){return e.spec==t;});
    if(it==targets_.end())throw std::invalid_argument("unknown reference discard");
    archive(*it);spare_surface_=std::move(it->surface);targets_.erase(it);
}
std::optional<uint32_t> ReferenceTargetRenderer::uniform_color(const TargetSpec& t) const{
    for(const auto& e:targets_)if(e.spec==t)return e.uniform_color;
    throw std::invalid_argument("unknown uniform color target");
}
std::shared_ptr<const Texture> ReferenceTargetRenderer::capture(const TargetSpec& t){
    for(auto& e:targets_)if(e.spec==t){
        if(e.color_seed)return e.color_seed;
        materialize_color(e);
        if(e.uniform_color){
            if(auto hit=e.uniform_image.lock();hit&&hit->rgba.front()==*e.uniform_color)return hit;
            auto image=std::make_shared<const Texture>(e.surface.color);e.uniform_image=image;return image;
        }
        return std::make_shared<const Texture>(e.surface.color);
    }
    throw std::invalid_argument("unknown capture target");
}
std::shared_ptr<const Texture> ReferenceTargetRenderer::resolve_samples(const TargetSpec& t,uint8_t select,bool is_depth){
    auto it=std::find_if(targets_.begin(),targets_.end(),[&](const auto& e){return e.spec==t;});
    if(it==targets_.end())throw std::invalid_argument("unknown reference resolve source");
    if(!is_depth&&(!backing_||!t.samples_log2||(it->color_seed&&it->color_seed_all_samples)))return capture(t);
    // Xenos sample selection is sanitized to the actual sample count.
    unsigned first=0,count=1;
    if(t.samples_log2==1){
        if(select<4)first=select&1;
        else count=is_depth?1:2;
    }else if(t.samples_log2==2){
        if(select<4)first=select;
        else {first=select==5?2:0;count=is_depth?1:(select==6?4:2);}
    }
    // The representative raster surface starts from sample zero and all
    // writes update it. Its color is already the exact sample-zero image.
    if(!is_depth&&((first==0&&count==1)||it->full_color))return capture(t);
    if(is_depth||!it->full_color)flush_metadata(*it);
    if(is_depth)materialize_depth(*it);else materialize_color(*it);
    const auto& s=it->surface;
    if(is_depth&&it->depth_all_samples){
        if(auto value=uniform_depth(t)){
            const auto word=depth_word(value->first,value->second);
            if(!it->depth_image||it->depth_image->rgba.front()!=word){
                // Only one strong packed-depth image per renderer. The
                // caller can retain older immutable resolves independently.
                for(auto& e:targets_)e.depth_image.reset();
                it->depth_image=std::make_shared<const Texture>(t.width,t.height,RenderPixels(size_t(t.width)*t.height,word));
            }
            ++uniform_depth_resolves_;return it->depth_image;
        }
    }
    if(backing_)backing_->materialize_range(is_depth?t.depth_base:t.color_base,target_tiles(t));
    auto out=std::make_shared<Texture>(Texture{t.width,t.height,RenderPixels(size_t(t.width)*t.height)});
    const PhysicalPlane plane(t,is_depth);
    for(uint32_t y=0;y<t.height;++y)for(uint32_t x=0;x<t.width;++x){
        size_t i=size_t(y)*t.width+x;
        auto dirty=backing_?s.writes[i]:uint16_t(0xff1f);
        uint32_t value=is_depth?depth_word(s.depth[i],s.stencil[i]):s.color.rgba[i];
        uint32_t mask=is_depth?depth_mask(dirty):expand_color_mask(dirty);
        if(!backing_||mask==0xffffffffu){out->rgba[i]=value;continue;}
        unsigned channels[4]{};
        for(unsigned n=0;n<count;++n){
            uint32_t raw=backing_?backing_->read_unprojected(plane.address(x,y,first+n),is_depth?initial_depth:initial_color):value;
            raw=(raw&~mask)|(value&mask);
            if(count==1){out->rgba[i]=raw;break;}
            for(unsigned c=0;c<4;++c)channels[c]+=(raw>>(8*c))&255;
        }
        if(count>1)for(unsigned c=0;c<4;++c)out->rgba[i]|=((channels[c]+count/2)/count)<<(8*c);
    }
    return out;
}
bool EdramBridge::tiles_used(const TargetSpec& spec) const{
    auto count=target_tiles(spec);
    for(auto base:{spec.color_base,spec.depth_base})
        for(uint32_t i=0;i<count;++i)if(used_tiles_[base+i])return true;
    return false;
}
void EdramBridge::mark_tiles(const TargetSpec& spec){
    auto count=target_tiles(spec);
    for(auto base:{spec.color_base,spec.depth_base})
        for(uint32_t i=0;i<count;++i)used_tiles_.set(base+i);
}
Texture ReferenceTargetRenderer::snapshot(const TargetSpec& t){
    for(auto& entry:targets_)if(entry.spec==t){if(entry.color_seed)return entry.color_seed->cpu_copy();materialize_color(entry);return entry.surface.color;}
    throw std::invalid_argument("unknown reference target");
}
EdramBridge::Entry* EdramBridge::find(const TargetSpec& spec){
    for(auto& t:targets_)if(t.spec==spec)return &t;
    return nullptr;
}
EdramBridge::Entry* EdramBridge::bind_transfer(const TargetSpec& spec,bool restore){
    // Caller has already retired old commands and validated the new
    // draw/resolve. Eviction archives dirty sample words before a new
    // logical target can observe them. Unrelated planes survive.
    auto evict=[&](std::vector<Entry>::iterator it){
        if(log_&&(presents_<4||(presents_%120==0&&presents_!=0))){
            const auto& o=it->spec;
            std::fprintf(log_,"GPU EDRAM TRANSITION old=%u/%u/%u/%ux%u/%u new=%u/%u/%u/%ux%u/%u restore=%u\n",
                o.color_base,o.depth_base,o.pitch,o.width,o.height,unsigned(o.samples_log2),
                spec.color_base,spec.depth_base,spec.pitch,spec.width,spec.height,unsigned(spec.samples_log2),unsigned(restore));
        }
        backend_.discard(it->spec);
        if(active_&&*active_==it->spec)active_.reset();
        return targets_.erase(it);
    };
    for(auto it=targets_.begin();it!=targets_.end();)
        if(targets_overlap(spec,it->spec))it=evict(it);else ++it;
    if(targets_.size()>=max_targets){
        auto oldest=std::min_element(targets_.begin(),targets_.end(),[](const auto& a,const auto& b){return a.age<b.age;});
        evict(oldest);
    }
    if(restore)backend_.restore_edram_target(spec);
    targets_.push_back({spec,restore,{},++age_});mark_tiles(spec);
    return &targets_.back();
}
bool EdramBridge::address_free_event(uint32_t){
    if(!backend_.edram_transfers())return synchronize();
    // No guest memory write/counter/query result is published, and every
    // accepted draw owns immutable state and texture inputs. Subsequent
    // resolve/ownership transfers still submit pending work; actual
    // EVENT_WRITE_SHD, IRQ, WAIT_FOR_IDLE and swap retain full fences.
    ++address_free_events_;if(!complete())++address_free_pending_;
    return true;
}
bool EdramBridge::prepare_present(){
    if(!backend_.scoped_presentation())return synchronize();
    // All guest-visible resolve effects have already been installed. The
    // immutable source itself retains its producer fence; unrelated draws
    // need not complete before a CPU-resident/retired frontbuffer appears.
    if(!submit_pending())return false;
    ++scoped_swaps_;scoped_swaps_pending_+=!backend_.gpu_idle();
    return true;
}
bool EdramBridge::coherence_event(){
    if(!backend_.scoped_presentation())return synchronize();
    // Guest texture and vertex inputs are immutable snapshots, and every
    // projected physical write traps CPU observers. There is no native
    // guest cache to flush; preserve submission order but not a GPU drain.
    if(!submit_pending())return false;
    ++scoped_coherence_;scoped_coherence_pending_+=!backend_.gpu_idle();
    return true;
}
bool EdramBridge::synchronize(){
    if(!submit_pending())return false;
    if(!backend_.gpu_idle()){
        RenderTimer wait{wait_us_};++sync_calls_;
        backend_.wait_gpu();
    }
    return true;
}
bool EdramBridge::submit_pending(){
    if(pending_.complete())return true;
    if(!active_)throw std::logic_error("EDRAM work without target");
    auto entry=find(*active_);
    if(!entry)throw std::logic_error("EDRAM work without mapping");
    RenderTimer timer{submit_us_};
    Frame frame;
    try{frame=pending_.finish();}
    catch(const std::exception& e){throw std::runtime_error(std::string("retirement frame: ")+e.what());}
    // submit owns the accepted frame until GPU completion. Backend failure is fatal, not an
    // unsupported packet or green-screen substitute.
    try{backend_.submit(entry->spec,frame,entry->initialized);}
    catch(const std::bad_alloc&){allocation_log("target submission allocation failed");throw;}
    catch(const std::exception& e){throw std::runtime_error(std::string("target submission: ")+e.what());}
    entry->initialized=true;entry->age=++age_;entry->clear=uniform_plane_clear(frame,entry->clear);++submissions_;
    pending_.retire();pending_.begin(0,entry->spec.width,entry->spec.height,false);
    return true;
}
void EdramBridge::trim_optional_caches() noexcept{
    pending_.trim_optional_caches();backend_.trim_optional_caches();
}
void EdramBridge::allocation_log(const char* stage) const noexcept{
    if(!log_)return;
#ifdef __vita__
    const auto heap=mallinfo();
    SceKernelFreeMemorySizeInfo pools{};pools.size=sizeof(pools);
    const int rc=sceKernelGetFreeMemorySize(&pools);
    std::fprintf(log_,"GPU HEAP %s frame=%u used=%u arena=%u free=%u top=%u bridge_cache=%u targets=%u pools_rc=%08x user=%d cdram=%d phycont=%d\n",stage,
        unsigned(presents_),unsigned(heap.uordblks),unsigned(heap.arena),unsigned(heap.fordblks),unsigned(heap.keepcost),
        unsigned(pending_.cached_texture_bytes()),unsigned(targets_.size()),unsigned(rc),pools.size_user,pools.size_cdram,pools.size_phycont);
#else
    std::fprintf(log_,"GPU HEAP %s frame=%u bridge_cache=%u targets=%u\n",stage,unsigned(presents_),
        unsigned(pending_.cached_texture_bytes()),unsigned(targets_.size()));
#endif
    const auto pool=render_storage_stats();
    std::fprintf(log_,"GPU RENDER POOL capacity=%u used=%u peak=%u largest_free=%u allocations=%u fallback=%u cache_evictions=%u\n",
        unsigned(pool.capacity),unsigned(pool.used),unsigned(pool.peak),unsigned(pool.largest_free),unsigned(pool.allocations),unsigned(pool.fallback),unsigned(pending_.texture_evictions()));
    std::fflush(log_);
}
bool EdramBridge::present(const GpuRing& r,uint32_t physical,uint32_t w,uint32_t h){
    const auto start=RenderClock::now();
    std::shared_ptr<const Texture> image;
#ifdef __vita__
    // The C++ heap is fixed at 80 MiB. Keep transient decode/raster
    // headroom rather than waiting for larger title-screen resources to fail.
    if(mallinfo().uordblks>56u*1024u*1024u){
        const auto before=pending_.cached_texture_bytes();
        r.flush_deferred_physical();trim_optional_caches();
        if(before!=pending_.cached_texture_bytes()||presents_%120==0)allocation_log("pressure selective");
    }
#endif
    if(log_&&(presents_<5||presents_%120==0))allocation_log("present");
    try{
        const auto desc=scanout_fetch(r,physical,w,h);
        try{image=pending_.scanout(r,desc);}
        catch(const std::bad_alloc&){
            allocation_log("scanout allocation failed; reclaim");
            r.flush_deferred_physical();trim_optional_caches();
            // Safe retry: no swap/guest-visible write has occurred.
            image=pending_.scanout(r,desc);
        }
    }
    catch(const std::invalid_argument&){return false;}
    catch(const Fault&){return false;}
    catch(const std::bad_alloc&){allocation_log("scanout allocation exhausted");throw;}
    // Ordered swap has submitted all prior work. The native backend may
    // observe the source-specific fence here. Errors never advance the cursor.
    // Sparse scanout samples distinguish a uniform guest frontbuffer
    // from a bad native upload without a costly full-frame GPU readback.
    const bool observed=image->cpu_resident();
    uint32_t center=observed?image->pixels()[size_t(h/2)*w+w/2]:0,different=0;
    if(log_&&observed){
        bool black=(center&0xffffffu)==0;
        for(unsigned y=0;y<8;++y)for(unsigned x=0;x<8;++x){
            const auto sample=image->pixels()[size_t((uint64_t(y)*h)/8)*w+(uint64_t(x)*w)/8];
            different+=sample!=center;black&=(sample&0xffffffu)==0;
        }
        const unsigned parity=unsigned(presents_&1u);
        ++scanout_count_[parity];black_scanout_[parity]+=black;
        if(presents_<8||presents_%30==29){
            std::fprintf(log_,"GPU SCANOUT SOURCE frame=%u center=%08x sparse_black=%u even_black=%u/%u odd_black=%u/%u\n",
                unsigned(presents_+1),center,unsigned(black),black_scanout_[0],scanout_count_[0],black_scanout_[1],scanout_count_[1]);
            black_scanout_={};scanout_count_={};
        }
    }
    if(log_&&!observed&&(presents_<8||presents_%30==29))
        std::fprintf(log_,"GPU SCANOUT SOURCE frame=%u native_unobserved=1\n",unsigned(presents_+1));
    const auto& scale=r.scaler();
    try{
    if(scale.active()){
        // Scaler coordinates are in guest frontbuffer/display units. A
        // textured quad performs the transform natively; no CPU resizing
        // or extra 544p texture allocation on Vita.
        const auto lo=[](uint32_t v){return float(v&0xffffu);};
        const auto hi=[](uint32_t v){return float(v>>16);};
        auto f=texture_frame(std::move(image));
        for(auto& v:f.vertices){
            const float u=v.u, vv=v.v;
            v.x=2.f*(lo(scale.output_xy)+u*lo(scale.output_wh))/width-1.f;
            v.y=1.f-2.f*(hi(scale.output_xy)+vv*hi(scale.output_wh))/height;
            v.u=(lo(scale.source_xy)+u*lo(scale.source_wh))/lo(scale.front_wh);
            v.v=(hi(scale.source_xy)+vv*hi(scale.source_wh))/hi(scale.front_wh);
        }
        f.draws[0].filter=Filter::linear;
        if(!backend_.present_frame(f))return false;
    }else if(!backend_.present(std::move(image)))return false;
    }catch(const std::bad_alloc&){allocation_log("backend present allocation failed");throw;}
    ++presents_;present_us_+=elapsed_us(start);++timed_frames_;
    const auto stamp=uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
        RenderClock::now().time_since_epoch()).count());
    if(last_present_us_)wall_us_+=stamp-last_present_us_;
    last_present_us_=stamp;
    if(log_&&(presents_<=5||presents_%30==0)){
        std::fprintf(log_,"GPU FRAME %u %ux%u center=%08x sample_diff=%u/64 avg_us draw=%u submit=%u resolve=%u scanout=%u decodes=%u resolve_hits=%u wall=%llu wait=%llu waits=%u submissions=%u null_tex=%u source_observed=%u\n",
            unsigned(presents_),w,h,center,different,unsigned(draw_us_/timed_frames_),unsigned(submit_us_/timed_frames_),
            unsigned(resolve_us_/timed_frames_),unsigned(present_us_/timed_frames_),unsigned(texture_decodes()),unsigned(resolved_texture_hits()),
            (unsigned long long)(presents_>1?wall_us_/timed_frames_:0),
            (unsigned long long)(wait_us_/timed_frames_),sync_calls_,unsigned(submissions_),unsigned(pending_.null_texture_bindings()),unsigned(observed));
        // The established totals are cumulative since boot, not rates.
        // Record actual deltas separately to avoid misreading steady
        // texture-cache hits as per-frame decoder work.
        std::fprintf(log_,"GPU FRAME WINDOW frames=%u decode_delta=%u resolve_hit_delta=%u submission_delta=%u\n",
            timed_frames_,unsigned(texture_decodes()-last_diag_decodes_),
            unsigned(resolved_texture_hits()-last_diag_resolve_hits_),unsigned(submissions_-last_diag_submissions_));
        last_diag_decodes_=texture_decodes();last_diag_resolve_hits_=resolved_texture_hits();last_diag_submissions_=submissions_;
        const auto lazy=r.deferred_stats();
        std::fprintf(log_,"GPU TEX WORKING SET entries=%u evictions=%u bytes=%u hot_hits=%u\n",
            unsigned(pending_.cached_texture_count()),unsigned(pending_.texture_evictions()),unsigned(pending_.cached_texture_bytes()),unsigned(pending_.texture_protected_hits()));
        const auto& vertex=pending_.vertex_cache_stats();
        std::fprintf(log_,"GPU VERTEX CACHE hits=%u misses=%u bypass=%u vertices_avoided=%u witness_entries=%u witness_bytes=%u\n",unsigned(vertex.hits),unsigned(vertex.misses),unsigned(vertex.bypasses),unsigned(vertex.vertices_avoided),unsigned(vertex.witness_entries),unsigned(vertex.witness_bytes));
        std::fprintf(log_,"GPU NATIVE VERTEX plans=%u vertices=%u fallback=%u\n",
            unsigned(pending_.native_vertex_draws()),unsigned(pending_.native_vertex_count()),unsigned(pending_.native_vertex_fallbacks()));
        std::fprintf(log_,"GPU RGBA CANONICAL hits=%u raw_bytes_avoided=%u\n",unsigned(pending_.canonical_texture_hits()),unsigned(pending_.canonical_texture_bytes_saved()));
        std::fprintf(log_,"GPU RESOLVE PROJECTION installed=%llu replaced=%llu materialized=%llu hits=%llu pending=%u bytes=%llu\n",
            (unsigned long long)lazy.installed,(unsigned long long)lazy.replaced,(unsigned long long)lazy.materialized,
            (unsigned long long)lazy.hits,unsigned(lazy.pending),(unsigned long long)lazy.bytes);
        std::fprintf(log_,"GPU RESOLVE OBSERVERS read=%llu write=%llu map=%llu evict=%llu flush=%llu packed_bytes=%llu last=%08x physical=%08x key=%016llx views=%llu identities=%llu derived=%llu\n",
            (unsigned long long)lazy.reads,(unsigned long long)lazy.writes,(unsigned long long)lazy.mapping_changes,
            (unsigned long long)lazy.evictions,(unsigned long long)lazy.flushes,(unsigned long long)lazy.materialized_bytes,
            lazy.last_address,lazy.last_physical,(unsigned long long)lazy.last_key,
            (unsigned long long)pending_.projected_view_hits(),(unsigned long long)pending_.projected_view_identity(),(unsigned long long)pending_.projected_view_copies());
        std::fprintf(log_,"GPU EVENT ORDER address_free=%llu while_pending=%llu\n",
            (unsigned long long)address_free_events_,(unsigned long long)address_free_pending_);
        std::fprintf(log_,"GPU SCOPED SWAP count=%llu pending=%llu coherence=%llu coherence_pending=%llu\n",
            (unsigned long long)scoped_swaps_,(unsigned long long)scoped_swaps_pending_,
            (unsigned long long)scoped_coherence_,(unsigned long long)scoped_coherence_pending_);
        std::fflush(log_);draw_us_=submit_us_=resolve_us_=present_us_=wall_us_=wait_us_=0;timed_frames_=sync_calls_=0;
    }
    return true;
}
bool EdramBridge::draw(const GpuRing& r,const GpuRing::DrawPacket& packet){
    RenderTimer timer{draw_us_};
    error_="EDRAM mode/target";
    try{
        auto mode=need(r,0x2208);
        if(mode==6){error_="resolve descriptor/clear/destination";return resolve(r,packet);}
        if(mode==0)return shader_no_memory_export(r.shader(0));
        if(mode!=4&&mode!=5)return false;
        // GPU warm-up commonly issues point draws with all color, depth
        // and stencil writes masked. With no occlusion query or memory
        // export, these have no observable raster effects. Prove both
        // shaders memory-export-free before eliding, never skip visible draws.
        uint32_t mask=0,z=0,query=0;
        if((mode==5||(r.read_register(0x2104,mask)&&!mask))&&r.read_register(0x2200,z)&&!(z&3u)&&
           r.read_register(0x2293,query)&&!query&&
           shader_no_memory_export(r.shader(0))&&(mode==5||shader_no_memory_export(r.shader(1))))
            return true;
        auto spec=target(r);
        for(const auto& existing:targets_)if(existing.spec.color_base==spec.color_base&&
            existing.spec.depth_base==spec.depth_base&&existing.spec.pitch==spec.pitch&&existing.spec.samples_log2==spec.samples_log2&&
            spec.width<=existing.spec.width&&spec.height<=existing.spec.height){
            spec=existing.spec;break;
        }
        auto entry=find(spec);
        // Xenos binds address ranges, not independent framebuffer objects.
        // GXM needs explicit objects. For previously used tiles, only
        // replace the mapping after proving all represented planes are
        // overwritten; otherwise a real EDRAM ownership transfer is needed.
        const bool replacement=!entry&&tiles_used(spec);
        size_t overlaps=0;
        if(!entry){
            for(const auto& old:targets_)if(targets_overlap(spec,old.spec))++overlaps;
            if(!backend_.edram_transfers()&&targets_.size()-overlaps>=max_targets){error_="EDRAM native target budget";return false;}
        }
        if(!active_||!(*active_==spec)){
            submit_pending();
            pending_.begin(0,spec.width,spec.height,false);active_=spec;
        }
        if(!pending_.draw(r,packet)){
            // The Xbox ring can contain more draws/resources than one
            // bounded Vita scene. Retry once after retiring the old batch,
            // without consuming the guest packet or dropping its target.
            if(!entry||!pending_.needs_retire()||!submit_pending()||!pending_.draw(r,packet)){
                error_=pending_.failure_detail();return false;
            }
        }
        if(!entry&&backend_.edram_transfers()){
            bind_transfer(spec,replacement);
            if(replacement)++replacements_;
            return true;
        }
        if(!entry){
            std::optional<PlaneClear> seed;
            if(replacement&&!pending_.can_replace_target()){
                // The D3D clear may be followed by a bind of the same
                // physical sample grid as a larger single-sample target.
                // Transfer a proven constant color/depth/stencil using
                // native clears, not per-pixel GPU readback or swizzling.
                for(const auto& old:targets_)
                    if(old.clear&&same_sample_layout(old.spec,spec))seed=old.clear;
                if(!seed){pending_.cancel();active_.reset();error_="EDRAM alias requires preserved planes";return false;}
            }
            if(replacement){
                // Prior work was retired before recording the new mapping.
                // Immutable captured textures survive through shared storage.
                for(auto it=targets_.begin();it!=targets_.end();){
                    if(targets_overlap(spec,it->spec)){
                        try{backend_.discard(it->spec);}
                        catch(const std::exception& e){throw std::runtime_error(std::string("target discard: ")+e.what());}
                        it=targets_.erase(it);
                    }
                    else ++it;
                }
                ++replacements_;
            }
            if(seed){
                try{
                    backend_.submit(spec,clear_frame(seed->rgba),false);++submissions_;
                    if(seed->depth!=1.f||seed->stencil){
                        backend_.clear_depth(spec,seed->depth,seed->stencil);++submissions_;
                    }
                }catch(const std::exception& e){throw std::runtime_error(std::string("target carry: ")+e.what());}
            }
            targets_.push_back({spec,bool(seed),seed});mark_tiles(spec);
        }
        return true;
    }catch(const std::bad_alloc&){allocation_log("draw/resolve allocation failed");throw;}
    catch(const std::invalid_argument& e){error_=e.what();return false;}
}
bool EdramBridge::resolve(const GpuRing& r,const GpuRing::DrawPacket& packet){
    RenderTimer timer{resolve_us_};
    uint32_t control=need(r,0x2318),base=need(r,0x2319);
    // The D3D driver uses command 3 (null) in a no-destination copy
    // sequence. Only the proven no-copy/no-clear form is accepted:
    // honor ordering without reading or modifying EDRAM or guest RAM.
    if(control==0x00300000u&&base==0&&packet.primitive==8&&packet.count==3&&packet.source==2){
        synchronize();return true;
    }
    const unsigned source=control&7u;
    const bool depth_resolve=source==4;
    // D24S8 is copied as raw packed words, not an RGBA conversion.
    if((control&~0x100377u)||(source!=0&&!depth_resolve)||((control>>4)&7)==7||
       (depth_resolve&&!backend_.edram_transfers()))return false;
    uint32_t dimensions=need(r,0x231a),info=need(r,0x231b);
    const unsigned format=(info>>7)&63,number=(info>>13)&7;
    if((info&~0x0100ff87u)||(!depth_resolve&&(format!=6||number))||
       (depth_resolve&&((format!=6&&format!=22)||(number!=0&&number!=2)))||
       (info&7)>3||(base&4095)||(dimensions&0xc000c000u))return false;
    auto rect=resolve_rect(r,packet,surface_pitch(r));
    if(rect.x0==rect.x1||rect.y0==rect.y1){synchronize();return true;}
    auto spec=target(r,rect.y1);
    // Reuse the established surface when screen clipping changes.
    for(const auto& existing:targets_)if(existing.spec.color_base==spec.color_base&&
        existing.spec.depth_base==spec.depth_base&&existing.spec.pitch==spec.pitch&&existing.spec.samples_log2==spec.samples_log2&&
        rect.x1<=existing.spec.width&&rect.y1<=existing.spec.height){
        spec=existing.spec;break;
    }
    if(rect.x1>spec.width||rect.y1>spec.height)throw std::invalid_argument("resolve outside target");
    auto entry=find(spec);
    const bool alias=!entry&&tiles_used(spec);
    if(alias&&!backend_.edram_transfers())
        throw std::invalid_argument("resolve aliases previously used EDRAM");
    const auto flags=control&0x300u;
    const bool partial=rect.x0||rect.y0||rect.x1!=spec.width||rect.y1!=spec.height;
    uint32_t clear=0;float clear_depth=1.f;uint8_t clear_stencil=0;
    if(flags){
        if(!entry&&targets_.size()>=max_targets&&!backend_.edram_transfers())return false;
        if(partial&&!backend_.edram_transfers())return false;
        if(flags&0x200){
            auto value=need(r,0x231d);
            clear_stencil=uint8_t(value);
            clear_depth=float(value>>8)/16777215.f;
        }
        if(flags&0x100){
            clear=need(r,0x231e);
            if(need(r,0x231f)!=clear)return false;
        }
    }
    uint32_t pitch=dimensions&0x3fff,h=dimensions>>16;
    if(!pitch||pitch<rect.x1||h<rect.y1||!bounded_surface(pitch,h))return false;
    const auto tiled_pitch=(pitch+31u)&~31u;
    TextureFetch dest{};dest.physical=base;dest.width=pitch;dest.height=h;dest.pitch=pitch;
    dest.tiled=true;dest.swizzle=0x688;dest.endian=info&7;
    auto span=texture_extent(dest);
    const bool rb_swap=!depth_resolve&&(info&(1u<<24))!=0;
    const bool identity=!depth_resolve&&!rect.x0&&!rect.y0&&rect.x1==spec.width&&rect.y1==spec.height&&
                        pitch==spec.width&&h==spec.height;
    if(rb_swap)dest.swizzle=0x60a;
    const auto projection=identity&&backend_.edram_transfers()?resolve_projection_key(dest):0;
    // A full-page overwrite can replace a previous unobserved
    // projection. Partial and unusual descriptors validate/materialize
    // ordinary writable RAM before any producer/clear side effect.
    const bool defer=projection&&r.can_defer_physical_write(base,span);
    auto out=defer?nullptr:r.physical_write(base,span);
    // A compatible projection can retain a submitted producer generation.
    // Ordinary CPU-visible/partial resolves and real PM4 fences still
    // perform the original synchronization. The backend's eager fallback
    // waits if native export is not available.
    if(defer){if(!submit_pending())return false;}
    else if(!synchronize())return false;
    if(!entry&&backend_.edram_transfers()&&
       (alias||(flags&&(partial||targets_.size()>=max_targets)))){
        entry=bind_transfer(spec,true);
        if(alias)++replacements_;
    }
    if(entry)entry->age=++age_;
    std::shared_ptr<const Texture> captured;
    Texture fallback;
    try{
        if(!entry){
            // The initial contents of EDRAM are undefined on hardware.
            // Model never-written, non-aliased tiles as initial opaque black, without
            // wasting a Vita GPU surface or pretending to present a frame.
            fallback={spec.width,spec.height,RenderPixels(size_t(spec.width)*spec.height,
                depth_resolve?initial_depth:initial_color)};
            if(identity)captured=std::make_shared<const Texture>(std::move(fallback));
        }else if(defer)captured=backend_.project_samples(spec,(control>>4)&7);
        else if(backend_.edram_transfers())captured=backend_.resolve_samples(spec,(control>>4)&7,depth_resolve);
        else if(identity)captured=backend_.capture(spec);
        else fallback=backend_.snapshot(spec);
    }
    catch(const std::exception& e){throw std::runtime_error(std::string("target readback: ")+e.what());}
    if(identity&&!captured)throw std::logic_error("missing captured image");
    const auto& image=captured?*captured:fallback;
    if(image.width!=spec.width||image.height!=spec.height||image.pixel_count()!=size_t(spec.width)*spec.height)
        throw std::runtime_error("invalid resolved target snapshot");
    if(log_&&image.cpu_resident()&&(resolves_<16||(presents_%30==0&&resolve_trace_frame_!=presents_))){
        resolve_trace_frame_=unsigned(presents_);
        unsigned lit=0,nonzero=0,distinct=0;const auto center=image.pixels()[size_t(spec.height/2)*spec.width+spec.width/2];
        for(unsigned y=0;y<8;++y)for(unsigned x=0;x<12;++x){
            auto p=image.pixels()[size_t((2*y+1)*spec.height/16)*spec.width+(2*x+1)*spec.width/24];
            lit+=bool(p&0xffffffu);nonzero+=p!=0;distinct+=p!=center;
        }
        std::fprintf(log_,"GPU RESOLVE SOURCE frame=%u seq=%u base=%u/%u size=%ux%u samples=%u select=%u depth=%u clear=%x dest=%08x rect=%u,%u-%u,%u center=%08x lit=%u/96 nonzero=%u distinct=%u\n",
            unsigned(presents_+1),unsigned(resolves_+1),spec.color_base,spec.depth_base,spec.width,spec.height,unsigned(1u<<spec.samples_log2),(control>>4)&7,unsigned(depth_resolve),flags,base,rect.x0,rect.y0,rect.x1,rect.y1,center,lit,nonzero,distinct);
    }
    // 8-pixel resolve alignment guarantees four-pixel contiguous segments.
    // One tiled-address calculation per 16 bytes; common 8-in-32 mode
    // becomes four word byte swaps, with no per-byte scattered stores.
    // An RB-swapped resolve followed by a compensating fetch swizzle
    // is still an identity view of the captured GXM image. Register
    // that view under the exact physical bytes and composed swizzle.
    // Other fetch swizzles still decode normally.
    bool projected=false;
    if(defer){
        // Canonicalize a byte-identical image across producer generations.
        // The saved immutable native association remains safe even if the
        // new GPU allocation is different. No hash/sparse-sample proof.
        auto prior=std::static_pointer_cast<const Texture>(r.deferred_physical(base,span,projection));
        if(prior&&(prior==captured||(prior->cpu_resident()&&captured->cpu_resident()&&prior->pixels()==captured->pixels())))captured=std::move(prior);
        projected=r.defer_physical_write(base,span,projection,captured,materialize_resolve);
    }
    if(!projected){
        if(!out)out=r.physical_write(base,span);
        const auto& current=captured?*captured:fallback;
        const bool unchanged=identity&&pending_.unchanged_resolve(dest,out,span,current);
        if(!unchanged)pack_resolve_rgba8(out,span,current,tiled_pitch,{rect.x0,rect.y0,rect.x1,rect.y1},dest.endian,rb_swap);
        if(identity&&!unchanged)pending_.remember_resolve(dest,out,span,std::move(captured));
    }
    ++resolves_;
    if(flags){
        try{
            if(partial){
                if(!entry)throw std::logic_error("partial clear target missing");
                std::optional<uint32_t> color;
                std::optional<std::pair<float,uint8_t>> depth;
                if(flags&0x100)color=clear;
                if(flags&0x200)depth=std::make_pair(clear_depth,clear_stencil);
                backend_.clear_region(spec,{rect.x0,rect.y0,rect.x1,rect.y1},color,depth);++submissions_;
            }else if(!entry){
                backend_.submit(spec,clear_frame((flags&0x100)?clear:0xff000000u),false);++submissions_;
                if((flags&0x200)&&(clear_depth!=1.f||clear_stencil)){backend_.clear_depth(spec,clear_depth,clear_stencil);++submissions_;}
                targets_.push_back({spec,true});mark_tiles(spec);
                entry=find(spec);
            }else if(backend_.edram_transfers()){
                std::optional<uint32_t> color;
                std::optional<std::pair<float,uint8_t>> depth;
                if(flags&0x100)color=clear;
                if(flags&0x200)depth=std::make_pair(clear_depth,clear_stencil);
                backend_.clear_region(spec,{0,0,spec.width,spec.height},color,depth);++submissions_;
            }else if(flags==0x300&&clear_depth==1.f&&!clear_stencil){backend_.submit(spec,clear_frame(clear),false);++submissions_;}
            else{
                if(flags&0x100){backend_.submit(spec,clear_frame(clear),true);++submissions_;}
                if(flags&0x200){backend_.clear_depth(spec,clear_depth,clear_stencil);++submissions_;}
            }
        }
        catch(const std::exception& e){throw std::runtime_error(std::string("target clear: ")+e.what());}
        if(flags==0x300&&!partial)entry->clear=PlaneClear{clear,clear_depth,clear_stencil};
        else entry->clear.reset();
    }
    return true;
}
}
