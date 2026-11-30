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
struct Rect {uint32_t x0,y0,x1,y1;};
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
void ReferenceTargetRenderer::clear_depth(const TargetSpec& t,float depth,uint8_t stencil){
    for(auto& entry:targets_)if(entry.spec==t){
        std::fill(entry.surface.depth.begin(),entry.surface.depth.end(),depth);
        std::fill(entry.surface.stencil.begin(),entry.surface.stencil.end(),stencil);++submissions_;return;
    }
    throw std::invalid_argument("unknown reference depth target");
}
void ReferenceTargetRenderer::discard(const TargetSpec& t){
    auto it=std::find_if(targets_.begin(),targets_.end(),[&](const auto& e){return e.spec==t;});
    if(it==targets_.end())throw std::invalid_argument("unknown reference discard");
    targets_.erase(it);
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
    entry->initialized=true;entry->clear=uniform_plane_clear(frame,entry->clear);++submissions_;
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
            if(targets_.size()-overlaps>=max_targets){error_="EDRAM native target budget";return false;}
        }
        if(!active_||!(*active_==spec)){
            synchronize();
            pending_.begin(0,spec.width,spec.height,false);active_=spec;
        }
        if(!pending_.draw(r,packet)){
            // The Xbox ring can contain more draws/resources than one
            // bounded Vita scene. Retry once after retiring the old batch,
            // without consuming the guest packet or dropping its target.
            if(!entry||!pending_.needs_retire()||!synchronize()||!pending_.draw(r,packet)){
                error_=pending_.failure_detail();return false;
            }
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
    }catch(const std::invalid_argument& e){error_=e.what();return false;}
}
bool EdramBridge::resolve(const GpuRing& r,const GpuRing::DrawPacket& packet){
    uint32_t control=need(r,0x2318),base=need(r,0x2319);
    // The D3D driver uses command 3 (null) in a no-destination copy
    // sequence. Only the proven no-copy/no-clear form is accepted:
    // honor ordering without reading or modifying EDRAM or guest RAM.
    if(control==0x00300000u&&base==0&&packet.primitive==8&&packet.count==3&&packet.source==2){
        synchronize();return true;
    }
    if((control&~0x100370u)||(control&7u)||((control>>4)&7)==7)return false;
    uint32_t dimensions=need(r,0x231a),info=need(r,0x231b);
    if((info&~0x01001f87u)||((info>>7)&63)!=6||(info&7)>3||
       (base&4095)||(dimensions&0xc000c000u))return false;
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
    if(!entry&&tiles_used(spec))
        throw std::invalid_argument("resolve aliases previously used EDRAM");
    const auto flags=control&0x300u;
    uint32_t clear=0;float clear_depth=1.f;uint8_t clear_stencil=0;
    if(flags){
        if(!entry&&targets_.size()>=max_targets)return false;
        // Full-surface independent color/depth clears preserve the other
        // plane. Partial clears remain unsupported.
        if(rect.x0||rect.y0||rect.x1!=spec.width||rect.y1!=spec.height)return false;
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
    // Validate the entire writable backing before retiring or modifying it.
    auto out=r.physical_write(base,span);
    synchronize();
    const bool rb_swap=(info&(1u<<24))!=0;
    const bool identity=!rb_swap&&!rect.x0&&!rect.y0&&rect.x1==spec.width&&rect.y1==spec.height&&
                        pitch==spec.width&&h==spec.height;
    std::shared_ptr<const Texture> captured;
    Texture fallback;
    try{
        if(!entry){
            // The initial contents of EDRAM are undefined on hardware.
            // Model never-written, non-aliased tiles as initial opaque black, without
            // wasting a Vita GPU surface or pretending to present a frame.
            fallback={spec.width,spec.height,std::vector<uint32_t>(size_t(spec.width)*spec.height,0xff000000u)};
            if(identity)captured=std::make_shared<const Texture>(std::move(fallback));
        }else if(identity)captured=backend_.capture(spec);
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
        uint32_t at=xenos_tiled_offset(x,y,tiled_pitch,4);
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
            if(!entry){
                backend_.submit(spec,clear_frame((flags&0x100)?clear:0xff000000u),false);++submissions_;
                if((flags&0x200)&&(clear_depth!=1.f||clear_stencil)){backend_.clear_depth(spec,clear_depth,clear_stencil);++submissions_;}
                targets_.push_back({spec,true});mark_tiles(spec);
                entry=find(spec);
            }else if(flags==0x300&&clear_depth==1.f&&!clear_stencil){backend_.submit(spec,clear_frame(clear),false);++submissions_;}
            else{
                if(flags&0x100){backend_.submit(spec,clear_frame(clear),true);++submissions_;}
                if(flags&0x200){backend_.clear_depth(spec,clear_depth,clear_stencil);++submissions_;}
            }
        }
        catch(const std::exception& e){throw std::runtime_error(std::string("target clear: ")+e.what());}
        if(flags==0x300)entry->clear=PlaneClear{clear,clear_depth,clear_stencil};
        else entry->clear.reset();
    }
    return true;
}
}
