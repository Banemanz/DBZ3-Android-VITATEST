#include "vita_recomp/edram.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
namespace vita_recomp::render {
namespace {
uint32_t need(const GpuRing& r,uint32_t n){
    uint32_t value;if(!r.read_register(n,value))throw std::invalid_argument("missing EDRAM register");return value;
}
TargetSpec target(const GpuRing& r){
    uint32_t surface=need(r,0x2000),color=need(r,0x2001),depth=need(r,0x2002),br=need(r,0x200f);
    // Reject MSAA, HiZ settings, exp bias, gamma and non-RGBA8/D24S8.
    if((surface&~0x3fffu)||(color&~0x7ffu)||(depth&~0x7ffu)||(br&0xc000c000u)||!br||
       (need(r,0x200e)&0x80008000u))
        throw std::invalid_argument("unsupported EDRAM target state");
    TargetSpec t{color,depth,surface,br&0x3fff,br>>16};
    validate_target(t);return t;
}
struct Rect {uint32_t x0,y0,x1,y1;};
Rect resolve_rect(const GpuRing& r,const GpuRing::DrawPacket& packet,const TargetSpec& t){
    if(packet.primitive!=8||packet.count!=3||packet.source!=2||
       r.indices(packet)!=std::vector<uint32_t>{0,1,2})
        throw std::invalid_argument("unsupported resolve rectangle draw");
    if(need(r,0x2080)!=0||need(r,0x2081)!=0x80000000u||
       need(r,0x2082)!=(t.width|(t.height<<16)))throw std::invalid_argument("resolve scissor/window");
    // The narrow profile uses full target screen and window scissors.
    if(need(r,0x200e)!=0||need(r,0x200f)!=(t.width|(t.height<<16)))
        throw std::invalid_argument("resolve screen scissor");
    auto vf=vertex_fetch(r,0);
    if(vf.bytes!=24)throw std::invalid_argument("resolve vertex fetch");
    auto raw=r.physical_read(vf.physical,vf.bytes);
    float adjust=(need(r,0x2302)&1)?0.f:.5f;
    std::array<uint32_t,3> x{},y{};
    for(unsigned n=0;n<3;++n){
        auto v=read_vertex_fetch_bytes(raw,vf,n,8,0,37,0x688);
        for(unsigned k=0;k<2;++k){
            float coord=v[k]+adjust,limit=float(k?t.height:t.width);
            if(coord<0||coord>limit||std::floor(coord)!=coord||uint32_t(coord)%8)
                throw std::invalid_argument("unaligned/outside resolve");
            (k?y:x)[n]=uint32_t(coord);
        }
    }
    auto xx=std::minmax_element(x.begin(),x.end()),yy=std::minmax_element(y.begin(),y.end());
    Rect rect{*xx.first,*yy.first,*xx.second,*yy.second};
    if(rect.x0==rect.x1||rect.y0==rect.y1)throw std::invalid_argument("empty resolve");
    unsigned corners=0;
    for(unsigned n=0;n<3;++n){
        if((x[n]!=rect.x0&&x[n]!=rect.x1)||(y[n]!=rect.y0&&y[n]!=rect.y1))
            throw std::invalid_argument("nonrectangle resolve");
        unsigned bit=1u<<((x[n]==rect.x1?1:0)|(y[n]==rect.y1?2:0));
        if(corners&bit)throw std::invalid_argument("duplicate resolve corner");
        corners|=bit;
    }
    return rect;
}
}
void ReferenceTargetRenderer::submit(const TargetSpec& t,const Frame& f,bool preserve){
    validate_target(t);
    auto it=std::find_if(targets_.begin(),targets_.end(),[&](const auto& e){return e.spec==t;});
    if(it==targets_.end()){
        if(preserve||targets_.size()>=max_targets)throw std::invalid_argument("new target preservation/budget");
        for(const auto& entry:targets_)if(targets_overlap(t,entry.spec))throw std::invalid_argument("reference target alias");
        targets_.push_back({t,{}});it=targets_.end()-1;
    }
    reference_submit(f,it->surface,t.width,t.height,preserve);++submissions_;
}
void ReferenceTargetRenderer::clear_depth(const TargetSpec& t,float depth){
    for(auto& entry:targets_)if(entry.spec==t){
        std::fill(entry.surface.depth.begin(),entry.surface.depth.end(),depth);++submissions_;return;
    }
    throw std::invalid_argument("unknown reference depth target");
}
Texture ReferenceTargetRenderer::snapshot(const TargetSpec& t){
    for(const auto& entry:targets_)if(entry.spec==t)return entry.surface.color;
    throw std::invalid_argument("unknown reference target");
}
EdramBridge::Entry* EdramBridge::find(const TargetSpec& spec){
    for(auto& t:targets_)if(t.spec==spec)return &t;
    return nullptr;
}
bool EdramBridge::synchronize(){
    if(pending_.complete())return true;
    if(!active_)throw std::logic_error("EDRAM work without target");
    auto entry=find(*active_);
    if(!entry)throw std::logic_error("EDRAM work without mapping");
    Frame frame;
    try{frame=pending_.finish();}
    catch(const std::exception& e){throw std::runtime_error(std::string("retirement frame: ")+e.what());}
    // submit must actually retire. Backend failure is fatal, not an
    // unsupported packet or green-screen substitute.
    try{backend_.submit(entry->spec,frame,entry->initialized);}
    catch(const std::exception& e){throw std::runtime_error(std::string("target submission: ")+e.what());}
    entry->initialized=true;++submissions_;
    pending_.retire();pending_.begin(0,entry->spec.width,entry->spec.height,false);
    return true;
}
bool EdramBridge::present(const GpuRing& r,uint32_t physical,uint32_t w,uint32_t h){
    std::shared_ptr<const Texture> image;
    try{image=pending_.scanout(r,scanout_fetch(r,physical,w,h));}
    catch(const std::invalid_argument&){return false;}
    catch(const Fault&){return false;}
    // GPU submission has already been synchronized by the ordered swap
    // packet. Native presentation errors propagate, never advance the cursor.
    if(!backend_.present(std::move(image)))return false;
    ++presents_;return true;
}
bool EdramBridge::draw(const GpuRing& r,const GpuRing::DrawPacket& packet){
    try{
        auto mode=need(r,0x2208);
        if(mode==6)return resolve(r,packet);
        if(mode!=4)return false;
        // GPU warm-up commonly issues point draws with all color, depth
        // and stencil writes masked. With no occlusion query or memory
        // export, these have no observable raster effects. Prove both
        // shaders memory-export-free before eliding, never skip visible draws.
        uint32_t mask=0,z=0,query=0;
        if(r.read_register(0x2104,mask)&&!mask&&r.read_register(0x2200,z)&&!z&&
           r.read_register(0x2293,query)&&!query&&
           shader_no_memory_export(r.shader(0))&&shader_no_memory_export(r.shader(1)))
            return true;
        auto spec=target(r);
        auto entry=find(spec);
        if(!entry){
            if(targets_.size()>=max_targets)return false;
            for(const auto& old:targets_)if(targets_overlap(spec,old.spec))return false;
        }
        if(!active_||!(*active_==spec)){
            synchronize();
            pending_.begin(0,spec.width,spec.height,false);active_=spec;
        }
        if(!pending_.draw(r,packet))return false;
        if(!entry)targets_.push_back({spec,false});
        return true;
    }catch(const std::invalid_argument&){return false;}
}
bool EdramBridge::resolve(const GpuRing& r,const GpuRing::DrawPacket& packet){
    auto spec=target(r);auto entry=find(spec);
    if(!entry||(!entry->initialized&&(!active_||!(*active_==spec))))return false;
    auto rect=resolve_rect(r,packet,spec);
    uint32_t control=need(r,0x2318),base=need(r,0x2319),dimensions=need(r,0x231a),info=need(r,0x231b);
    // RT0 sample zero, raw or RGBA8 identity conversion, 32-bit endian
    // modes, optional R/B exchange. No shifts, 3D, MSAA or exponent bias.
    if((control&~0x100300u)||(info&~0x01001f87u)||((info>>7)&63)!=6||(info&7)>3||
       (base&4095)||(dimensions&0xc000c000u))return false;
    const auto flags=control&0x300u;
    uint32_t clear=0;float clear_depth=1.f;
    if(flags){
        // Full-surface independent color/depth clears preserve the other
        // plane. Nonzero stencil and partial clears remain unsupported.
        if(rect.x0||rect.y0||rect.x1!=spec.width||rect.y1!=spec.height)return false;
        if(flags&0x200){
            auto value=need(r,0x231d);
            if(value&255)return false;
            clear_depth=float(value>>8)/16777215.f;
        }
        if(flags&0x100){
            clear=need(r,0x231e);
            if(need(r,0x231f)!=clear)return false;
        }
    }
    uint32_t pitch=dimensions&0x3fff,h=dimensions>>16;
    if(pitch%32||pitch<rect.x1||h<rect.y1||pitch>1024||h>1024)return false;
    TextureFetch dest{};dest.physical=base;dest.width=pitch;dest.height=h;dest.pitch=pitch;
    dest.tiled=true;dest.swizzle=0x688;dest.endian=info&7;
    auto span=texture_extent(dest);
    // Validate the entire writable backing before retiring or modifying it.
    auto out=r.physical_write(base,span);
    synchronize();
    const bool rb_swap=(info&(1u<<24))!=0;
    const bool identity=!rb_swap&&!rect.x0&&!rect.y0&&rect.x1==spec.width&&rect.y1==spec.height&&
                        pitch==spec.width&&h==spec.height;
    std::shared_ptr<const Texture> captured;
    Texture fallback;
    try{
        if(identity)captured=backend_.capture(spec);
        else fallback=backend_.snapshot(spec);
    }
    catch(const std::exception& e){throw std::runtime_error(std::string("target readback: ")+e.what());}
    if(identity&&!captured)throw std::logic_error("missing captured image");
    const auto& image=identity?*captured:fallback;
    if(image.width!=spec.width||image.height!=spec.height||image.rgba.size()!=size_t(spec.width)*spec.height)
        throw std::runtime_error("invalid resolved target snapshot");
    // 8-pixel resolve alignment guarantees four-pixel contiguous segments.
    // One tiled-address calculation per 16 bytes; common 8-in-32 mode
    // becomes four word byte swaps, with no per-byte scattered stores.
    for(uint32_t y=rect.y0;y<rect.y1;++y)for(uint32_t x=rect.x0;x<rect.x1;x+=4){
        uint32_t at=xenos_tiled_offset(x,y,pitch,4);
        if(at>span-16)throw std::logic_error("resolve tile extent invariant");
        const auto src=image.rgba.data()+size_t(y)*spec.width+x;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        if(!rb_swap&&!dest.endian){std::memcpy(out+at,src,16);continue;}
        uint32_t packed[4];
        for(unsigned i=0;i<4;++i){
            uint32_t rgba=src[i];
            if(rb_swap)rgba=(rgba&0xff00ff00u)|((rgba&255)<<16)|((rgba>>16)&255);
            switch(dest.endian){
                case 1:rgba=((rgba&0x00ff00ffu)<<8)|((rgba&0xff00ff00u)>>8);break;
                case 2:rgba=__builtin_bswap32(rgba);break;
                case 3:rgba=(rgba<<16)|(rgba>>16);break;
            }
            packed[i]=rgba;
        }
        std::memcpy(out+at,packed,16);
#else
        constexpr uint32_t lanes[]={0,1,3,2};
        for(unsigned i=0;i<4;++i){
            uint32_t rgba=src[i];
            if(rb_swap)rgba=(rgba&0xff00ff00u)|((rgba&255)<<16)|((rgba>>16)&255);
            for(unsigned c=0;c<4;++c)out[(at+i*4+c)^lanes[dest.endian]]=uint8_t(rgba>>(8*c));
        }
#endif
    }
    if(identity)pending_.remember_resolve(dest,out,span,std::move(captured));
    ++resolves_;
    if(flags){
        try{
            if(flags==0x300&&clear_depth==1.f){backend_.submit(spec,clear_frame(clear),false);++submissions_;}
            else{
                if(flags&0x100){backend_.submit(spec,clear_frame(clear),true);++submissions_;}
                if(flags&0x200){backend_.clear_depth(spec,clear_depth);++submissions_;}
            }
        }
        catch(const std::exception& e){throw std::runtime_error(std::string("target clear: ")+e.what());}
    }
    return true;
}
}
