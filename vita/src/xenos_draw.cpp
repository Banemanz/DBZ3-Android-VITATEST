#include "vita_recomp/xenos_draw.hpp"
#include "vita_recomp/edram.hpp"
#include <algorithm>
#include <cfenv>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <utility>
#include <chrono>
namespace vita_recomp::render {
namespace {
// Byte budget still bounds residency. A 32-entry cap causes total LRU
// thrashing when a single scene cycles through 33+ small texture variants.
constexpr size_t texture_entry_limit=128;
uint32_t mandatory(const GpuRing& r,uint32_t n){
    uint32_t v;
    if(!r.read_register(n,v))throw std::invalid_argument("missing draw register");
    return v;
}
float as_float(uint32_t value){
    float f;std::memcpy(&f,&value,4);return f;
}
bool same_texture(const TextureFetch& a,const TextureFetch& b){
    return a.physical==b.physical&&a.width==b.width&&a.height==b.height&&a.pitch==b.pitch&&
        a.endian==b.endian&&a.swizzle==b.swizzle&&a.format==b.format&&a.tiled==b.tiled&&
        (a.packed==b.packed||std::min(a.width,a.height)>16)&&
        (a.force_bc_alpha==b.force_bc_alpha||a.format<TextureFormat::bc1||a.format>TextureFormat::bc3);
}
uint64_t admission_stamp(const uint8_t* bytes,uint32_t extent){
    uint64_t h=1469598103934665603ull;
    // Sample four short spans including the beginning and end. The stamp
    // is intentionally NOT a cache-validation shortcut.
    const unsigned n=std::min(16u,extent);
    for(unsigned block=0;block<4;++block){
        const auto offset=uint32_t(uint64_t(extent-n)*block/3);
        for(unsigned i=0;i<n;++i)h=(h^bytes[offset+i])*1099511628211ull;
    }
    return h;
}
template<class T>void grow(std::vector<T>& v,size_t n,size_t max){
    if(n>max-v.size())throw std::invalid_argument("frame budget");
    size_t needed=v.size()+n;
    if(needed>v.capacity())v.reserve(std::min(max,std::max(needed,v.capacity()*2)));
}
Draw state(const GpuRing& ring,uint32_t w,uint32_t h,bool programmable=false){
    Draw d{0,0,Material::color,Blend::opaque,false};
    // Viewport transform enabled for all six components. The screen
    // extent is independent of per-draw window/scissor changes.
    const auto edram=mandatory(ring,0x2208);
    // Alpha-test function and dither parameters are inert when disabled.
    const auto vte=mandatory(ring,0x2206);
    const bool screen=(vte==0x300||vte==0x700);
    const uint32_t color_control=edram==4?mandatory(ring,0x2202):0;
    if((edram!=4&&edram!=5)||(color_control&(programmable?0x10u:0x18u))||
       (programmable?(vte&~0xf3fu)!=0:(!screen&&vte!=0x3f&&vte!=0x43f)))
        throw std::invalid_argument("unsupported target state/alpha test/viewport");
    d.color_mask=edram==5?0:mandatory(ring,0x2104)&15;
    if(color_control&8){d.alpha_test=Depth(color_control&7);d.alpha_ref=as_float(mandatory(ring,0x210e));}
    uint32_t mode=mandatory(ring,0x2205),z=mandatory(ring,0x2200);
    // Single-sample MSAA-enable, provoking-vertex selection (smooth
    // interpolation only), quad order and scan clock are inert here.
    if((mode&~0x01898007u)||(mode&3)==3)throw std::invalid_argument("unsupported raster state");
    Viewport vp=default_viewport(w,h);
    if(!programmable&&!screen)vp={as_float(mandatory(ring,0x210f)),as_float(mandatory(ring,0x2110)),
        as_float(mandatory(ring,0x2111)),as_float(mandatory(ring,0x2112)),
        as_float(mandatory(ring,0x2113)),as_float(mandatory(ring,0x2114))};
    uint32_t offset=0;
    if(mode&0x10000)offset=mandatory(ring,0x2080);
    auto signed15=[](uint32_t v){v&=0x7fff;return int32_t(v)-(v&0x4000?0x8000:0);};
    if(offset&0x80008000u)throw std::invalid_argument("invalid window offset");
    if(!programmable&&!screen&&(mode&0x10000)){vp.xo+=signed15(offset);vp.yo+=signed15(offset>>16);}
    if(!(vp==default_viewport(w,h)))d.viewport=vp;
    auto sc=xenos_scissor(ring,w,h);
    if(sc.left||sc.top||sc.right!=w||sc.bottom!=h)d.scissor=sc;
    if(mode&3){
        bool clockwise=(mode&4)!=0;
        if(mode&2)clockwise=!clockwise;
        d.cull=clockwise?Cull::clockwise:Cull::counterclockwise;
    }
    d.depth=z&2?Depth((z>>4)&7):Depth::always;
    d.depth_write=(z&6)==6;
    if(z&1u){
        auto face=[&](unsigned offset,uint32_t refmask){
            StencilFace st{};
            st.test=Depth((z>>(8+offset))&7);st.fail=StencilOp((z>>(11+offset))&7);
            st.pass=StencilOp((z>>(14+offset))&7);st.depth_fail=StencilOp((z>>(17+offset))&7);
            st.reference=uint8_t(refmask);st.compare_mask=uint8_t(refmask>>8);st.write_mask=uint8_t(refmask>>16);
            return st;
        };
        uint32_t front=0;
        // The guest register file is zero-initialized; unprogrammed
        // stencil masks/reference therefore have their reset value.
        (void)ring.read_register(0x210d,front);
        uint32_t back=0;(void)ring.read_register(0x210c,back);
        auto f=face(0,front),b=(z&0x80)?face(12,back):f;
        // Map guest face selection to fixed native winding.
        d.stencil_front=(mode&4)?b:f;d.stencil_back=(mode&4)?f:b;
    }
    if(d.color_mask){
        auto blend=mandatory(ring,0x2201);
        if(!valid_blend_word(blend))throw std::invalid_argument("unsupported blend factor/operation");
        d.blend_word=blend;
    }
    return d;
}
}
// Pinned ReXGlue GetScissor: intersection after independent signed offsets.
Scissor xenos_scissor(const GpuRing& ring,uint32_t w,uint32_t h){
    auto tl=mandatory(ring,0x2081),br=mandatory(ring,0x2082);
    if((tl&0x4000c000u)||(br&0xc000c000u))throw std::invalid_argument("invalid window scissor");
    auto signed15=[](uint32_t v){v&=0x7fff;return int32_t(v)-(v&0x4000?0x8000:0);};
    uint32_t offset=0;
    if(!(tl&0x80000000))offset=mandatory(ring,0x2080);
    if(offset&0x80008000u)throw std::invalid_argument("invalid window offset");
    int32_t ox=signed15(offset),oy=signed15(offset>>16);
    int32_t left=tl&0x3fff,top=(tl>>16)&0x3fff,right=br&0x3fff,bottom=(br>>16)&0x3fff;
    if(!(tl&0x80000000)){left+=ox;right+=ox;top+=oy;bottom+=oy;}
    uint32_t st=0,sb=0;
    bool have_t=ring.read_register(0x200e,st),have_b=ring.read_register(0x200f,sb);
    if(have_t!=have_b||(st&0x80008000)||(sb&0x80008000))throw std::invalid_argument("invalid screen scissor");
    if(have_t){
        left=std::max(left,signed15(st));top=std::max(top,signed15(st>>16));
        right=std::min(right,signed15(sb));bottom=std::min(bottom,signed15(sb>>16));
    }
    left=std::clamp(left,0,int32_t(w));right=std::clamp(right,left,int32_t(w));
    top=std::clamp(top,0,int32_t(h));bottom=std::clamp(bottom,top,int32_t(h));
    return {uint32_t(left),uint32_t(top),uint32_t(right),uint32_t(bottom)};
}
XenosViewport xenos_viewport(const GpuRing& ring){
    const uint32_t vte=mandatory(ring,0x2206);
    if(vte&~0xf3fu)throw std::invalid_argument("unsupported viewport control");
    uint32_t clip=0;
    // Older synthetic streams omit CLIP_CNTL. Maintain the same reset
    // semantics as the native bridge for those tests.
    if(!ring.read_register(0x2204,clip))clip=(vte&0x3f)?0x80000u:0x90000u;
    if(clip&0x6c03fu)throw std::invalid_argument("unsupported user clipping/boundary mode");
    auto read=[&](unsigned i){return vte&(1u<<i)?as_float(mandatory(ring,0x210f+i)):((i&1)?0.f:1.f);};
    Viewport vp{read(0),read(1),read(2),read(3),read(4),read(5)};
    if(mandatory(ring,0x2205)&0x10000){
        uint32_t offset=mandatory(ring,0x2080);
        if(offset&0x80008000u)throw std::invalid_argument("invalid window offset");
        auto signed15=[](uint32_t v){v&=0x7fff;return int32_t(v)-(v&0x4000?0x8000:0);};
        vp.xo+=signed15(offset);vp.yo+=signed15(offset>>16);
    }
    uint32_t center=0;
    if(ring.read_register(0x2302,center)&&!(center&1)){vp.xo+=.5f;vp.yo+=.5f;}
    for(float f:{vp.xs,vp.xo,vp.ys,vp.yo,vp.zs,vp.zo})
        if(!std::isfinite(f)||std::abs(f)>16384)throw std::invalid_argument("invalid guest viewport");
    return {vp,vte,(clip&0x10000)!=0,(clip&0x80000)!=0};
}
ShaderVec XenosViewport::lower(ShaderVec p,uint32_t width,uint32_t height)const{
    float w=(control&0x400)?p[3]:1.f/p[3];
    p[3]=w;
    if(control&0x100){p[0]*=w;p[1]*=w;}
    if(control&0x200)p[2]*=w;
    if(clip_disabled){
        p[0]=(2.f/width)*(p[0]*guest.xs+w*guest.xo)-w;
        p[1]=w-(2.f/height)*(p[1]*guest.ys+w*guest.yo);
        p[2]=p[2]*guest.zs+w*guest.zo;
    }else if(!dx_depth)p[2]=(p[2]+w)*.5f;
    return p;
}
Viewport XenosViewport::raster(uint32_t w,uint32_t h)const{
    if(clip_disabled)return default_viewport(w,h);
    auto vp=guest;
    if(!dx_depth){vp.zo-=vp.zs;vp.zs*=2;}
    return vp;
}
void XenosDrawBridge::begin(uint32_t clear,uint32_t w,uint32_t h,bool seed){
    if((recording_&&!frame_.draws.empty())||in_flight_)throw std::logic_error("GPU frame still active");
    if(!bounded_surface(w,h))throw std::invalid_argument("draw target dimensions");
    frame_=seed?clear_frame(clear):Frame{};frame_bytes_=program_bytes_=0;recording_=true;width_=w;height_=h;
}
// Segmented LRU. A one-use stream cannot flush repeatedly used UI/model
// images; probation may borrow all unused protected capacity. All returned
// identities are still validated byte-for-byte; admission is not validity.
void XenosDrawBridge::touch_texture(size_t index){
    const bool was_hot=textures_[index].hot;
    if(was_hot)++protected_hits_;
    textures_[index].hot=true;
    // Consecutive references to the current immutable texture need not
    // move an owning cache record out of and back into the vector.
    if(index+1!=textures_.size()){
        auto hit=std::move(textures_[index]);
        textures_.erase(textures_.begin()+index);
        textures_.push_back(std::move(hit));
    }
    if(was_hot)return;
    const size_t budget=render_storage_stats().capacity>=24*1024*1024?20*1024*1024:12*1024*1024;
    size_t hot_bytes=0,hot_entries=0;
    for(const auto& e:textures_)if(e.hot){hot_bytes+=e.bytes.size()+texture_storage(*e.texture);++hot_entries;}
    for(auto& e:textures_)if(e.hot&&(hot_bytes>budget*3/4||hot_entries>texture_entry_limit*3/4)){
        e.hot=false;hot_bytes-=e.bytes.size()+texture_storage(*e.texture);--hot_entries;
    }
}
void XenosDrawBridge::evict_for(size_t add,size_t budget){
    while(!textures_.empty()&&(texture_bytes_+add>budget||textures_.size()>=texture_entry_limit)){
        auto victim=std::find_if(textures_.begin(),textures_.end(),[](const auto& e){return !e.hot;});
        if(victim==textures_.end())victim=textures_.begin();
        if(!victim->resolved){
            texture_ghosts_[texture_ghost_next_]={victim->desc,victim->admission_stamp,true};
            texture_ghost_next_=(texture_ghost_next_+1)%texture_ghosts_.size();
        }
        ++texture_evictions_;texture_bytes_-=victim->bytes.size()+texture_storage(*victim->texture);
        textures_.erase(victim);
    }
}
std::shared_ptr<const Texture> XenosDrawBridge::cached_texture(const GpuRing& r,const TextureFetch& desc){
    if(desc.unbound){static const auto missing=std::make_shared<const Texture>(Texture{1,1,{0}});return missing;}
    auto extent=texture_extent(desc);
    if(auto shape=resolve_projection_shape(desc)){
        auto view=r.deferred_physical_view(desc.physical,extent,shape,~uint64_t(7));
        if(view.payload){
            auto source=std::static_pointer_cast<const Texture>(std::move(view.payload));
            const auto swizzle=resolve_projection_swizzle(view.key,desc);
            // A channel view keeps its original native generation alive
            // until CPU observation. Retire superseded, cache-only views
            // immediately instead of forcing old aliases to be read back
            // under the next frame's native-memory pressure.
            std::erase_if(projection_views_,[&](const auto& cached){
                return cached.image.use_count()==1&&cached.source.lock()!=source;
            });
            ++resolve_hits_;++projected_views_;
            if(swizzle==0x688){++projected_view_identity_;return source;}
            for(auto& cached:projection_views_)if(cached.source.lock()==source&&cached.swizzle==swizzle)return cached.image;
            auto image=channel_texture_view(source,swizzle);
            ++projected_view_copies_;
            if(projection_views_.size()>=2)projection_views_.erase(projection_views_.begin());
            projection_views_.push_back({source,swizzle,image});return image;
        }
    }
    auto bytes=r.physical_read(desc.physical,extent);
    // Records are oldest -> newest. Search newest first to avoid a full
    // semantic image comparison against stale versions of a frequently
    // rewritten descriptor. Do not use the admission stamp as equality:
    // it is sampled and guest padding may differ without changing pixels.
    for(size_t i=textures_.size();i!=0;--i){
        const auto& entry=textures_[i-1];
        if(same_texture(entry.desc,desc)&&(entry.canonical?(linear_rgba_cacheable(desc)?linear_rgba_matches(desc,bytes,extent,*entry.texture):
           linear_plane_matches(desc,bytes,extent,*entry.texture)):
           entry.bytes.size()==extent&&texture_bytes_equal(desc,bytes,entry.bytes.data(),extent))){
            if(entry.resolved)++resolve_hits_;
            if(entry.canonical)++canonical_hits_;
            touch_texture(i-1);
            return textures_.back().texture;
        }
    }
    // Retire old cache-only generations before allocating the replacement.
    // This is especially important when the CDRAM arena is nearly full:
    // decode-first otherwise momentarily duplicates the working set.
    const auto pool=render_storage_stats();
    const bool canonical=linear_rgba_cacheable(desc)||linear_plane_cacheable(desc);
    const size_t charge=(canonical?0:extent)+size_t(texture_pitch(desc.width))*desc.height*4u;
    const size_t budget=pool.capacity>=24*1024*1024?20*1024*1024:12*1024*1024;
    if(charge<=budget)evict_for(charge,budget);
    std::shared_ptr<const Texture> tex;
    const auto decode_start=std::chrono::steady_clock::now();
    try{tex=read_texture_for_gpu(r,desc);}
    catch(const std::bad_alloc&){
        // No draw has yet consumed this new image. Release optional
        // owners and retry, never discard an already queued snapshot.
        texture_evictions_+=textures_.size();textures_.clear();texture_bytes_=0;
        tex=read_texture_for_gpu(r,desc);
    }
    ++decodes_;
    if(texture_log_&&(decodes_<=64||decodes_%64==0)){
        const auto us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-decode_start).count();
        const auto packed=compact_texture(*tex);
        std::fprintf(texture_log_,"GPU INGEST decode=%u fmt=%u size=%ux%u tiled=%u swizzle=%03x endian=%u raw=%u compact=%u us=%llu\n",
            unsigned(decodes_),unsigned(desc.format),desc.width,desc.height,unsigned(desc.tiled),desc.swizzle,desc.endian,extent,
            packed?unsigned(packed->bytes.size()):0,(unsigned long long)us);
    }
    try{cache_texture(desc,bytes,extent,tex,false);}
    catch(const std::bad_alloc&){texture_evictions_+=textures_.size();textures_.clear();texture_bytes_=0;} // cache is optional
    return tex;
}
void XenosDrawBridge::cache_texture(const TextureFetch& desc,const uint8_t* bytes,uint32_t extent,
                                  std::shared_ptr<const Texture> tex,bool resolved){
    const bool canonical=!resolved&&((linear_rgba_cacheable(desc)&&tex->cpu_resident())||linear_plane_cacheable(desc));
    size_t add=(canonical?0:extent)+texture_storage(*tex);
    const size_t cache_budget=render_storage_stats().capacity>=24*1024*1024?20*1024*1024:12*1024*1024;
    if(add>cache_budget)return; // do not reject a valid texture solely for an optional cache
    // Superseded resolve captures should stop pinning native surfaces.
    // Preserve the ordinary multi-version CPU texture cache for workloads
    // that alternate unchanged images at the same address. Any already
    // recorded draw still owns its immutable snapshot.
    for(auto it=textures_.begin();it!=textures_.end();){
        if(same_texture(it->desc,desc)&&(resolved||it->resolved)){
            texture_bytes_-=it->bytes.size()+texture_storage(*it->texture);it=textures_.erase(it);
        }else ++it;
    }
    evict_for(add,cache_budget);
    RenderBuffer<uint8_t> snapshot;
    if(!canonical)snapshot.assign(bytes,bytes+extent);
    const uint64_t stamp=resolved?0:admission_stamp(bytes,extent);
    bool protect=false;
    if(!resolved&&std::any_of(texture_ghosts_.begin(),texture_ghosts_.end(),[&](const auto& g){
        return g.valid&&g.stamp==stamp&&same_texture(g.desc,desc);
    })){
        size_t hot_bytes=0,hot_entries=0;
        for(const auto& e:textures_)if(e.hot){hot_bytes+=e.bytes.size()+texture_storage(*e.texture);++hot_entries;}
        // An over-budget cyclic scan has no resident hits at first. Admit
        // recurring evicted content only into unoccupied protected space;
        // never displace a hot image merely because the history matched.
        protect=hot_bytes+add<=cache_budget*3/4&&hot_entries<texture_entry_limit*3/4;
    }
    textures_.push_back({desc,std::move(snapshot),std::move(tex),resolved,canonical,protect,stamp});texture_bytes_+=add;
    if(canonical)canonical_saved_+=extent;
}
void XenosDrawBridge::trim_optional_caches() noexcept{
    projection_views_.clear();
    vertex_cache_.clear();
    // Both exact raw bytes and decoded pixels can live outside the
    // C++ heap; evict only entries consuming significant heap memory.
    // Shader programs remain bounded by their independent LRU limits.
    for(auto it=textures_.begin();it!=textures_.end();){
        void* base=nullptr;size_t cap=0;
        const bool raw_pool=render_storage_range(it->bytes.data(),it->bytes.capacity(),base,cap);
        const bool image_pool=render_storage_range(it->texture->rgba.data(),it->texture->rgba.capacity()*4,base,cap);
        const size_t heap_bytes=(raw_pool?0:it->bytes.capacity())+(image_pool?0:it->texture->rgba.capacity()*4);
        if(heap_bytes>=64*1024){
            texture_bytes_-=it->bytes.size()+texture_storage(*it->texture);
            it=textures_.erase(it);++texture_evictions_;
        }else ++it;
    }
}
bool XenosDrawBridge::unchanged_resolve(const TextureFetch& desc,const uint8_t* bytes,uint32_t extent,const Texture& image) const{
    for(const auto& entry:textures_)if(entry.resolved&&same_texture(entry.desc,desc)&&
        entry.bytes.size()==extent&&entry.texture->width==image.width&&entry.texture->height==image.height&&
        (entry.texture.get()==&image||entry.texture->pixels()==image.pixels())&&
        !std::memcmp(entry.bytes.data(),bytes,extent))return true;
    return false;
}
void XenosDrawBridge::remember_resolve(const TextureFetch& desc,const uint8_t* bytes,uint32_t extent,
                                     std::shared_ptr<const Texture> tex){
    if(!tex||!bytes||desc.format!=TextureFormat::rgba8||!desc.tiled||(desc.swizzle!=0x688&&desc.swizzle!=0x60a)||
       tex->width!=desc.width||tex->height!=desc.height||texture_extent(desc)!=extent)
        throw std::logic_error("invalid resolve cache registration");
    // A static frame can resolve the exact same bytes many times.
    // Retain the immutable image identity to reuse GXM texture storage.
    for(auto it=textures_.begin();it!=textures_.end();++it){
        if(it->resolved&&same_texture(it->desc,desc)&&it->bytes.size()==extent&&
           !std::memcmp(bytes,it->bytes.data(),extent)){
            touch_texture(size_t(it-textures_.begin()));return;
        }
    }
    try{cache_texture(desc,bytes,extent,std::move(tex),true);}
    catch(const std::bad_alloc&){texture_evictions_+=textures_.size();textures_.clear();texture_bytes_=0;}
}
const std::optional<NativeShaderPlan>& XenosDrawBridge::cached_plan(const GpuRing::Shader& vs,const GpuRing::Shader& ps,bool depth_only){
    auto same=[](const auto& a,const auto& b){return a==b||(a&&b&&*a==*b);};
    for(auto it=plans_.begin();it!=plans_.end();++it){
        if(it->depth_only==depth_only&&same(it->vs,vs)&&(depth_only||same(it->ps,ps))){
            auto entry=std::move(*it);plans_.erase(it);plans_.push_back(std::move(entry));
            return plans_.back().plan;
        }
    }
    auto plan=specialize_shader(vs,ps,depth_only);++translations_;
    if(plans_.size()>=32)plans_.erase(plans_.begin());
    plans_.push_back({vs,depth_only?GpuRing::Shader{}:ps,std::move(plan),depth_only});
    return plans_.back().plan;
}
std::shared_ptr<const ShaderProgram> XenosDrawBridge::cached_program(const GpuRing::Shader& words,bool vertex){
    for(const auto& e:programs_)if(e.vertex==vertex&&(e.code==words||(e.code&&words&&*e.code==*words))){
        if(!e.program)throw std::invalid_argument(e.error);
        return e.program;
    }
    std::string reason;auto prog=decode_program(words,vertex,reason);++translations_;
    if(programs_.size()>=32)programs_.erase(programs_.begin());
    programs_.push_back({words,vertex,prog,reason});
    if(!prog)throw std::invalid_argument(reason);
    return prog;
}
std::shared_ptr<const NativeVertexPlan> XenosDrawBridge::native_template(const std::shared_ptr<const ShaderProgram>& program,bool simd){
    for(auto& entry:programs_)if(entry.program==program){
        const unsigned mode=unsigned(simd);
        if(!entry.attempted[mode]){
            try{entry.templates[mode]=prepare_native_vertex_template(*program,simd);entry.attempted[mode]=true;}
            catch(const std::bad_alloc&){}
        }
        return entry.templates[mode];
    }
    return {};
}
bool XenosDrawBridge::draw_programmable(const GpuRing& ring,const GpuRing::DrawPacket& packet){
    auto full=[&](){needs_retire_=!frame_.draws.empty();error_="programmable draw batch budget";return false;};
    try{
        auto vs=cached_program(ring.shader(0),true);
        std::shared_ptr<const ShaderProgram> ps;
        if(mandatory(ring,0x2208)!=5)ps=cached_program(ring.shader(1),false);
        Draw d=state(ring,width_,height_,true);
        auto prog=std::make_shared<ProgrammableDraw>();
        prog->pixel=ps;prog->uniforms=shader_uniforms(ring,false);
        prog->varying_mask=vs->varying_mask;
        prog->first_vertex=uint32_t(frame_.vertices.size());
        struct Stream{VertexFetch desc{};const uint8_t* bytes=nullptr;};
        struct StreamSet {
            const std::array<Stream,96>* slots=nullptr;
            NativeVertexCache::Witness* witness=nullptr;
        };
        std::array<Stream,96> streams{};
        const StreamSet streamset{&streams,nullptr};
        for(unsigned j=0;j<96;++j)if(vs->vertex_slots.test(j)){
            auto f=vertex_fetch(ring,j);streams[j]={f,ring.physical_read(f.physical,f.bytes)};
        }
        auto uniforms=shader_uniforms(ring,true);
        ShaderBindings bindings{&uniforms,&streamset,[](const void* ctx,unsigned slot,uint32_t idx,uint32_t stride,int32_t offset,uint32_t format,uint8_t conv,int8_t exp){
            const auto& all=*static_cast<const StreamSet*>(ctx);
            const auto& stream=all.slots->at(slot);
            if(!stream.bytes)throw std::invalid_argument("unbound programmable vertex stream");
            VertexFetchSpan observed;
            auto result=read_vertex_fetch_bytes(stream.bytes,stream.desc,idx,stride,offset,format,0x688,conv,exp,
                                                all.witness?&observed:nullptr);
            if(all.witness)all.witness->record(slot,observed);
            return result;
        },nullptr};
        const auto viewport=xenos_viewport(ring);
        const auto raster=viewport.raster(width_,height_);
        if(!(raster==default_viewport(width_,height_)))d.viewport=raster;
        d.depth_clamp=viewport.clip_disabled;
        auto indices=ring.indices(packet);
        if(indices.empty())throw std::invalid_argument("empty programmable vertex indices");
        auto limits=std::minmax_element(indices.begin(),indices.end());
        uint32_t lo=*limits.first,hi=*limits.second;
        if(hi-lo>=max_vertices)throw std::invalid_argument("programmable vertex span");
        std::vector<int32_t> remap(hi-lo+1,-1);
        auto& verts=prog->vertices;
        auto checked_vertex=[&](const ShaderVertex& v){
            for(float f:v.position)if(!std::isfinite(f)||std::abs(f)>1e6f)throw std::invalid_argument("programmable clip position");
            for(unsigned j=0;j<16;++j)if(prog->varying_mask&(1u<<j))for(float f:v.varying[j])
                if(!std::isfinite(f)||std::abs(f)>1e15f)throw std::invalid_argument("programmable shader varying");
        };
        // First build a stable unique-index schedule, without touching
        // shader resources. All streams were checked under the guest
        // token; no guest callback/remap/GXM call occurs during this join.
        std::vector<uint32_t> unique;unique.reserve(std::min(indices.size(),remap.size()));
        for(auto& index:indices){
            auto& id=remap[index-lo];
            if(id<0){
                if(unique.size()>=max_vertices-frame_.vertices.size()||
                   sizeof(ProgrammableDraw)+(unique.size()+1)*sizeof(ShaderVertex)>max_program_bytes-program_bytes_)return full();
                id=int32_t(unique.size());unique.push_back(index);
            }
            index=uint32_t(id);
        }
        verts.resize(unique.size());
        const bool simd=std::fegetround()==FE_TONEAREST;
        std::shared_ptr<const NativeVertexPlan> native;
        auto run_vertices=[&](size_t first,size_t last,NativeVertexCache::Witness* witness){
            const StreamSet local{&streams,witness};
            auto bound=bindings;bound.context=&local;
            for(size_t i=first;i<last;++i){
                auto r=native?execute_native_vertex(*native,bound,unique[i]):execute_program(*vs,bound,unique[i],nullptr,simd);
                if(r.position_mask!=15)throw std::invalid_argument("incomplete vertex position export");
                auto v=r.vertex;
                v.position=viewport.lower(v.position,width_,height_);
                checked_vertex(v);
                verts[i]=v;
            }
        };
        // Skinning and model vertex work scales with program length.
        // Small (title/UI) quads stay on the calling thread.
        const size_t threshold=std::max<size_t>(96,8192/std::max<size_t>(1,vs->ops.size()));
        if(native_vertex_enabled_&&unique.size()<32)native=native_template(vs,simd);
        if(native){
            run_vertices(0,unique.size(),nullptr);
            ++native_vertex_draws_;native_vertex_count_+=unique.size();
        }else{
        std::vector<NativeVertexCache::Stream> resources;
        for(unsigned j=0;j<streams.size();++j)if(streams[j].bytes)resources.push_back({j,streams[j].desc,streams[j].bytes});
        std::array<uint32_t,10> transform{width_,height_,viewport.control,unsigned(viewport.clip_disabled)|(unsigned(viewport.dx_depth)<<1)};
        unsigned at=4;
        for(float value:{viewport.guest.xs,viewport.guest.xo,viewport.guest.ys,viewport.guest.yo,viewport.guest.zs,viewport.guest.zo})
            std::memcpy(&transform[at++],&value,sizeof(value));
        NativeVertexCache::Key key{vs,uniforms,unique,resources,transform,{}};
        const bool env_valid=std::fegetenv(&key.environment)==0;
        const auto* cached=env_valid?vertex_cache_.lookup(key):nullptr;
        if(cached)verts=*cached;
        else{
            // Compile only when enough vertices amortize the bound plan.
            // Allocation failure or unsupported dynamic state keeps the oracle.
            if(native_vertex_enabled_&&unique.size()>=32&&unique.size()*vs->ops.size()>=1024){
                try{native=prepare_native_vertex(*vs,uniforms,simd);}catch(const std::bad_alloc&){}
                if(!native)++native_vertex_fallbacks_;
            }
            // Each native worker captures only its own fetches. Join
            // before constructing the immutable exact witness. Bound the
            // potential event count before allocating any optional scratch.
            std::array<NativeVertexCache::Witness,3> witnesses;
            const size_t fetches=std::count_if(vs->ops.begin(),vs->ops.end(),[](const auto& op){return op.fetch;});
            const bool trace=env_valid&&vertex_cache_.witness_admissible(key)&&
                fetches<=NativeVertexCache::max_reads/unique.size();
            native_parallel_ranges_indexed(unique.size(),threshold,[&](unsigned lane,size_t first,size_t last){
                run_vertices(first,last,trace?&witnesses[lane]:nullptr);
            });
            if(native){++native_vertex_draws_;native_vertex_count_+=unique.size();}
            auto witness=std::move(witnesses[0]);
            if(trace){witness.merge(std::move(witnesses[1]));witness.merge(std::move(witnesses[2]));}
            // Do not elide observable host FP-environment changes.
            std::fenv_t after{};
            if(env_valid&&std::fegetenv(&after)==0&&!std::memcmp(&after,&key.environment,sizeof(after)))try{
                if(trace&&witness.valid)vertex_cache_.remember_witness(key,verts,std::move(witness));
                else vertex_cache_.remember(key,verts);
            }catch(const std::bad_alloc&){}
        }
        }
        std::vector<uint32_t> expanded;
        const bool line=packet.primitive==2||packet.primitive==3||packet.primitive==12;
        if(line){
            // Xenos lines aren't triangles. Lower one-pixel raster-space
            // strokes after vertex execution, preserving homogeneous W,
            // depth and all smooth varyings. Clip the centerline against
            // W and the enabled Z planes before computing its width.
            // Triangle edge/join coverage can differ from native Xenos
            // diamond-exit rules; this is a bounded compatibility path.
            d.cull=Cull::none;d.stencil_back=d.stencil_front;
            const auto segments=packet.primitive==2?packet.count/2:packet.count-1+(packet.primitive==12);
            if(size_t(segments)*6>max_indices-frame_.indices.size())return full();
            expanded.reserve(size_t(segments)*6);
            auto mix=[](const ShaderVertex& a,const ShaderVertex& b,float t){
                ShaderVertex out;
                for(unsigned k=0;k<4;++k){
                    out.position[k]=a.position[k]+(b.position[k]-a.position[k])*t;
                    for(unsigned j=0;j<16;++j)out.varying[j][k]=a.varying[j][k]+(b.varying[j][k]-a.varying[j][k])*t;
                }return out;
            };
            for(unsigned n=0;n<segments;++n){
                const unsigned i=packet.primitive==2?2*n:n,j=(i+1)%packet.count;
                auto a=verts[indices[i]],b=verts[indices[j]];
                bool visible=true;
                for(unsigned plane=0;plane<(d.depth_clamp?1u:3u);++plane){
                    auto dist=[&](const ShaderVertex& v){return plane==0?v.position[3]-1e-5f:plane==1?v.position[2]:v.position[3]-v.position[2];};
                    const float x=dist(a),y=dist(b);
                    if(x<0&&y<0){visible=false;break;}
                    if(x<0)a=mix(a,b,x/(x-y));else if(y<0)b=mix(a,b,x/(x-y));
                }
                if(!visible||raster.xs==0||raster.ys==0)continue;
                const float dx=(b.position[0]/b.position[3]-a.position[0]/a.position[3])*raster.xs;
                const float dy=(b.position[1]/b.position[3]-a.position[1]/a.position[3])*raster.ys;
                const float len=std::hypot(dx,dy);
                if(len<1e-6f)continue;
                const float nx=-dy/(2.f*len*raster.xs),ny=dx/(2.f*len*raster.ys);
                if(verts.size()+4>max_vertices-frame_.vertices.size()||
                   sizeof(ProgrammableDraw)+(verts.size()+4)*sizeof(ShaderVertex)>max_program_bytes-program_bytes_)return full();
                const auto id=uint32_t(verts.size());
                for(auto endpoint:{a,b})for(float sign:{-1.f,1.f}){
                    auto v=endpoint;v.position[0]+=sign*nx*v.position[3];v.position[1]+=sign*ny*v.position[3];
                    checked_vertex(v);verts.push_back(v);
                }
                expanded.insert(expanded.end(),{id,id+1,id+2,id+2,id+1,id+3});
            }
            if(expanded.empty()){error_.clear();return true;}
        }else if(packet.primitive==8){
            d.cull=Cull::none;
            for(uint32_t i=0;i<packet.count;i+=3){
                std::array<ShaderVertex,3> v{verts[indices[i]],verts[indices[i+1]],verts[indices[i+2]]};
                auto eq=[](float a,float b){return std::abs(a-b)<=1e-5f*std::max(1.f,std::max(std::abs(a),std::abs(b)));};
                int corner=-1;
                for(int j=0;j<3;++j){
                    const auto &p=v[j].position,&l=v[(j+1)%3].position,&r=v[(j+2)%3].position;
                    if(p[3]<=0||!eq(p[3],l[3])||!eq(p[3],r[3]))continue;
                    if((eq(p[0],l[0])&&eq(p[1],r[1])&&!eq(p[1],l[1])&&!eq(p[0],r[0]))||
                       (eq(p[1],l[1])&&eq(p[0],r[0])&&!eq(p[0],l[0])&&!eq(p[1],r[1]))){corner=j;break;}
                }
                if(corner<0)throw std::invalid_argument("programmable rectangle geometry");
                int a=(corner+1)%3,b=(corner+2)%3;ShaderVertex fourth{};
                for(unsigned j=0;j<4;++j){
                    fourth.position[j]=v[a].position[j]+v[b].position[j]-v[corner].position[j];
                    for(unsigned k=0;k<16;++k)fourth.varying[k][j]=v[a].varying[k][j]+v[b].varying[k][j]-v[corner].varying[k][j];
                }
                checked_vertex(fourth);
                if(verts.size()>=max_vertices-frame_.vertices.size()||
                    sizeof(ProgrammableDraw)+(verts.size()+1)*sizeof(ShaderVertex)>max_program_bytes-program_bytes_)return full();
                auto id=uint32_t(verts.size());verts.push_back(fourth);
                expanded.insert(expanded.end(),{indices[i+corner],indices[i+a],indices[i+b],indices[i+b],indices[i+a],id});
            }
        }else if(packet.primitive==13){
            for(uint32_t i=0;i<packet.count;i+=4)expanded.insert(expanded.end(),{indices[i],indices[i+1],indices[i+2],indices[i],indices[i+2],indices[i+3]});
        }else if(packet.primitive==4)expanded=std::move(indices);
        else for(uint32_t i=0;i<packet.count-2;++i){
            if(packet.primitive==5)expanded.insert(expanded.end(),{indices[0],indices[i+1],indices[i+2]});
            else if(i&1)expanded.insert(expanded.end(),{indices[i+1],indices[i],indices[i+2]});
            else expanded.insert(expanded.end(),{indices[i],indices[i+1],indices[i+2]});
        }
        size_t bytes=sizeof(ProgrammableDraw)+verts.size()*sizeof(ShaderVertex);
        if(verts.size()>max_vertices-frame_.vertices.size()||expanded.size()>max_indices-frame_.indices.size()||
            frame_.draws.size()>=max_draws||bytes>max_program_bytes-program_bytes_)return full();
        std::vector<std::shared_ptr<const Texture>> additions;
        size_t texbytes=0;
        const auto live_textures=ps?active_texture_mask(*ps,prog->uniforms):0u;
        if(ps)for(unsigned j=0;j<32;++j)if(live_textures&(1u<<j)){
            auto desc=texture_fetch(ring,j,true);auto tex=cached_texture(ring,desc);
            uint32_t raw_type=0;ring.read_register(0x4800+6*j,raw_type);
            // First actual retained type-zero binding per slot. Keep the
            // regular null counter distinct from this compatibility case.
            if(!desc.unbound&&(raw_type&3)==0&&texture_log_){
                static uint32_t retained_slots=0;
                if(!(retained_slots&(1u<<j))){retained_slots|=1u<<j;
                    std::fprintf(texture_log_,"GPU RETAINED TEX slot=%u address=%08x size=%ux%u\n",j,desc.physical,desc.width,desc.height);}
            }
            if(desc.unbound){
                ++null_bindings_;
                if(texture_log_&&!(reported_null_&(1u<<j))){
                    reported_null_|=1u<<j;
                    std::fprintf(texture_log_,"GPU NULL TEX slot=%u raw=",j);
                    for(unsigned k=0;k<6;++k){uint32_t w=0;ring.read_register(0x4800+6*j+k,w);std::fprintf(texture_log_," %08x",w);}
                    std::fprintf(texture_log_," (transparent neutral resource)\n");std::fflush(texture_log_);
                }
            }
            if(std::find(frame_.textures.begin(),frame_.textures.end(),tex)==frame_.textures.end()&&
               std::find(additions.begin(),additions.end(),tex)==additions.end()){
                texbytes+=texture_storage(*tex);additions.push_back(tex);
                if(frame_.textures.size()+additions.size()>max_frame_textures||frame_bytes_+texbytes>max_texture_bytes)return full();
            }
            prog->samplers[j]={std::move(tex),desc.filter,desc.address_u,desc.address_v,desc.min_filter,desc.border};
        }
        d.first=uint32_t(frame_.indices.size());d.count=uint32_t(expanded.size());d.programmable=prog;
        validate_draw(d);
        grow(frame_.vertices,verts.size(),max_vertices);grow(frame_.indices,expanded.size(),max_indices);
        grow(frame_.draws,1,max_draws);grow(frame_.textures,additions.size(),max_frame_textures);
        frame_.vertices.insert(frame_.vertices.end(),verts.size(),Vertex{0,0,0,0xffffffff,0,0});
        for(auto i:expanded)frame_.indices.push_back(uint16_t(prog->first_vertex+i));
        frame_.textures.insert(frame_.textures.end(),additions.begin(),additions.end());frame_bytes_+=texbytes;
        frame_.draws.push_back(std::move(d));program_bytes_+=bytes;
        error_.clear();return true;
    }catch(const std::invalid_argument& e){error_=std::string("programmable shader: ")+e.what();return false;}
}
bool XenosDrawBridge::draw(const GpuRing& ring,const GpuRing::DrawPacket& packet){
    needs_retire_=false;
    error_="primitive/index/batch bounds";
    auto batch_full=[&]{needs_retire_=!frame_.draws.empty();error_="native draw batch budget";return false;};
    const bool line=packet.primitive==2||packet.primitive==3||packet.primitive==12;
    if(!recording_||packet.count<(line?2u:3u)||packet.count>max_indices||
       (!line&&packet.primitive!=4&&packet.primitive!=5&&packet.primitive!=6&&packet.primitive!=8&&packet.primitive!=13)||
       (packet.primitive==2&&packet.count%2)||
       ((packet.primitive==4||packet.primitive==8)&&packet.count%3)||
       (packet.primitive==13&&packet.count%4))return false;
    try{
        if(line){
            if(programmable_)return draw_programmable(ring,packet);
            error_="line primitive requires programmable vertex evaluation";return false;
        }
        auto vs=ring.shader(0),ps=ring.shader(1);
        const bool depth_only=mandatory(ring,0x2208)==5;
        const auto& plan=cached_plan(vs,ps,depth_only);
        if(!plan||(programmable_&&!depth_only&&(mandatory(ring,0x2202)&8))){
            if(programmable_)return draw_programmable(ring,packet);
            error_="shader specialization";return false;
        }
        const auto& p=*plan;
        error_="draw state/vertex evaluation";
        if(programmable_){
            const auto vp=xenos_viewport(ring);
            bool screen=(vp.control&0x3f)==0;
            if(vp.clip_disabled!=screen||!vp.dx_depth||
               (!screen&&(vp.guest.xs<=0||vp.guest.ys>=0)))
                return draw_programmable(ring,packet);
        }
        Draw d=state(ring,width_,height_);
        if(p.matrix)for(unsigned i=0;i<4;++i)for(unsigned j=0;j<4;++j)
            d.transform[j*4+i]=as_float(mandatory(ring,0x4000+4*p.matrix_constants[i]+p.matrix_components[i][j]));
        const auto vte=mandatory(ring,0x2206);
        const bool screen=vte==0x300||vte==0x700;
        auto pixel_transform=d.transform;
        float pixel_x=0,pixel_y=0;
        if(screen){
            uint32_t center=0;if(ring.read_register(0x2302,center)&&!(center&1))pixel_x=pixel_y=.5f;
            if(mandatory(ring,0x2205)&0x10000){
                uint32_t offset=mandatory(ring,0x2080);
                auto signed15=[](uint32_t v){v&=0x7fff;return int32_t(v)-(v&0x4000?0x8000:0);};
                pixel_x+=signed15(offset);pixel_y+=signed15(offset>>16);
            }
            d.transform=identity;
        }
        VertexFetch pos{};const uint8_t* pos_bytes=nullptr;
        if(!p.position_expression){pos=vertex_fetch(ring,p.position.slot);pos_bytes=ring.physical_read(pos.physical,pos.bytes);}
        struct Stream{VertexFetch fetch;const uint8_t* bytes;};
        std::vector<Stream> streams;streams.reserve(p.attribute_fetches.size());
        for(const auto& f:p.attribute_fetches){
            auto desc=vertex_fetch(ring,f.slot);
            streams.push_back({desc,ring.physical_read(desc.physical,desc.bytes)});
        }
        // Constant loads and scratch allocations occur once per draw.
        std::vector<float> values(p.attributes.size());
        std::vector<std::array<float,4>> fetched(streams.size());
        std::array<float,4> uniform{};
        for(size_t i=0;i<p.attributes.size();++i){
            const auto& a=p.attributes[i];
            if(a.kind==AttributeOp::constant)values[i]=as_float(mandatory(ring,0x4000+4*a.index+a.lane));
            else if(a.kind==AttributeOp::literal)values[i]=float(a.index);
        }
        if(depth_only)uniform.fill(1.f);
        else if(p.pixel_constant)for(unsigned c=0;c<4;++c)
            uniform[c]=p.tint_components[c]>=4?float(p.tint_components[c]-4):
                as_float(mandatory(ring,0x4400+4*p.tint_constant+p.tint_components[c]));
        auto indices=ring.indices(packet);
        auto limits=std::minmax_element(indices.begin(),indices.end());
        uint32_t lo=*limits.first,hi=*limits.second;
        if(hi-lo>=max_vertices)return false;
        std::vector<int32_t> remap(hi-lo+1,-1);
        std::vector<Vertex> verts;verts.reserve(std::min<size_t>(indices.size(),remap.size()));
        for(auto& index:indices){
            auto& id=remap[index-lo];
            if(id==-1){
                std::array<float,4> xyz{},a=uniform;
                if(!p.attributes.empty()){
                    for(size_t i=0;i<streams.size();++i){
                        const auto& f=p.attribute_fetches[i];const auto& stream=streams[i];
                        fetched[i]=read_vertex_fetch_bytes(stream.bytes,stream.fetch,index,f.stride,f.offset,f.format,f.swizzle,f.conversion,f.exponent);
                    }
                    for(size_t i=0;i<p.attributes.size();++i){
                        const auto& n=p.attributes[i];
                        switch(n.kind){
                            case AttributeOp::fetch:values[i]=fetched[n.index][n.lane];break;
                            case AttributeOp::constant:case AttributeOp::literal:break;
                            case AttributeOp::add:values[i]=values[n.a]+values[n.b];break;
                            case AttributeOp::mul:values[i]=values[n.a]*values[n.b];break;
                            case AttributeOp::mad:values[i]=values[n.a]*values[n.b]+values[n.c];break;
                            case AttributeOp::min:values[i]=std::min(values[n.a],values[n.b]);break;
                            case AttributeOp::max:values[i]=std::max(values[n.a],values[n.b]);break;
                        }
                    }
                }
                if(p.position_expression){for(unsigned c=0;c<4;++c)xyz[c]=values[p.position_outputs[c]];}
                else xyz=read_vertex_fetch_bytes(pos_bytes,pos,index,p.position.stride,p.position.offset,p.position.format,p.position.swizzle,p.position.conversion,p.position.exponent);
                if(!p.matrix&&xyz[3]!=1.f)throw std::invalid_argument("unsupported non-unit vertex W");
                if(screen){
                    // XY/Z are already divided by W. Unit W preserves
                    // interpolation exactly in the pixel-space path.
                    if(p.matrix){
                        std::array<float,4> result{};
                        for(unsigned c=0;c<4;++c)
                            for(unsigned j=0;j<4;++j)result[c]+=xyz[j]*pixel_transform[j*4+c];
                        if(result[3]!=1.f)throw std::invalid_argument("unsupported screen-space matrix W");
                        xyz=result;
                    }
                    xyz[0]=(xyz[0]+pixel_x)*2.f/width_-1.f;
                    xyz[1]=1.f-(xyz[1]+pixel_y)*2.f/height_;
                }
                if(!p.pixel_constant)for(unsigned c=0;c<(p.textured?2u:4u);++c)a[c]=values[p.attribute_outputs[c]];
                for(float n:{xyz[0],xyz[1],xyz[2],a[0],a[1]})if(!std::isfinite(n)||std::abs(n)>1e6f)throw std::invalid_argument("native vertex/attribute bounds");
                Vertex v{xyz[0],xyz[1],xyz[2],0xffffffff,0,0};
                if(p.textured){v.u=a[0];v.v=a[1];}
                else {v.rgba=0;for(unsigned c=0;c<4;++c){
                    if(!std::isfinite(a[c])||a[c]<0||a[c]>1)throw std::invalid_argument("native color outside normalized range");
                    v.rgba|=uint32_t(std::lround(a[c]*255))<<(8*c);
                }}
                id=int32_t(verts.size());verts.push_back(v);
            }
            index=uint32_t(id)+frame_.vertices.size();
        }
        std::vector<uint32_t> expanded;
        if(packet.primitive==8){
            d.cull=Cull::none;
            expanded.reserve(size_t(packet.count)*2);
            auto project=[&](const Vertex& v){
                std::array<float,4> p{};
                for(unsigned c=0;c<4;++c)p[c]=v.x*d.transform[c]+v.y*d.transform[4+c]+v.z*d.transform[8+c]+d.transform[12+c];
                return p;
            };
            for(uint32_t i=0;i<packet.count;i+=3){
                std::array<Vertex,3> v;
                std::array<std::array<float,4>,3> p;
                for(unsigned j=0;j<3;++j){v[j]=verts.at(indices[i+j]-frame_.vertices.size());p[j]=project(v[j]);}
                int corner=-1;
                auto eq=[](float a,float b){return std::abs(a-b)<=1e-5f*std::max(1.f,std::max(std::abs(a),std::abs(b)));};
                for(int j=0;j<3;++j){
                    int a=(j+1)%3,b=(j+2)%3;
                    if(p[j][3]<=0||!eq(p[j][3],p[a][3])||!eq(p[j][3],p[b][3]))continue;
                    if((eq(p[j][0],p[a][0])&&eq(p[j][1],p[b][1])&&!eq(p[j][1],p[a][1])&&!eq(p[j][0],p[b][0]))||
                       (eq(p[j][1],p[a][1])&&eq(p[j][0],p[b][0])&&!eq(p[j][0],p[a][0])&&!eq(p[j][1],p[b][1]))){corner=j;break;}
                }
                if(corner<0)throw std::invalid_argument("native rectangle geometry");
                unsigned a=(corner+1)%3,b=(corner+2)%3;
                auto c=v[corner],l=v[a],r=v[b];
                Vertex fourth{l.x+r.x-c.x,l.y+r.y-c.y,l.z+r.z-c.z,0,l.u+r.u-c.u,l.v+r.v-c.v};
                for(unsigned k=0;k<4;++k){
                    int channel=int((l.rgba>>(8*k))&255)+int((r.rgba>>(8*k))&255)-int((c.rgba>>(8*k))&255);
                    if(channel<0||channel>255)throw std::invalid_argument("native rectangle varying range");
                    fourth.rgba|=uint32_t(channel)<<(8*k);
                }
                if(verts.size()>=max_vertices-frame_.vertices.size())return batch_full();
                uint32_t id=uint32_t(frame_.vertices.size()+verts.size());verts.push_back(fourth);
                expanded.insert(expanded.end(),{indices[i+corner],indices[i+a],indices[i+b],indices[i+b],indices[i+a],id});
            }
        }else if(packet.primitive==13){
            expanded.reserve(size_t(packet.count)/4*6);
            for(uint32_t i=0;i<packet.count;i+=4)
                expanded.insert(expanded.end(),{indices[i],indices[i+1],indices[i+2],indices[i],indices[i+2],indices[i+3]});
        }
        uint32_t index_count=expanded.empty()?(packet.primitive==4?packet.count:3*(packet.count-2)):uint32_t(expanded.size());
        if(verts.size()>max_vertices-frame_.vertices.size()||index_count>max_indices-frame_.indices.size()||frame_.draws.size()>=max_draws)return batch_full();
        std::shared_ptr<const Texture> tex;bool add_texture=false;size_t bytes=0;
        if(p.textured){
            auto desc=texture_fetch(ring,p.texture_slot);
            if(desc.format==TextureFormat::d24s8||desc.min_filter||desc.address_u>Address::mirror_once||desc.address_v>Address::mirror_once)
                throw std::invalid_argument("programmable sampler required");
            tex=cached_texture(ring,desc);
            auto it=std::find(frame_.textures.begin(),frame_.textures.end(),tex);
            d.material=Material::texture;d.tinted=p.tinted;
            if(p.tinted)for(unsigned c=0;c<4;++c)d.tint[c]=as_float(mandatory(ring,0x4400+4*p.tint_constant+p.tint_components[c]));
            d.texture_slot=uint16_t(it-frame_.textures.begin()+1);
            d.filter=desc.filter;d.address_u=desc.address_u;d.address_v=desc.address_v;
            add_texture=it==frame_.textures.end();bytes=texture_storage(*tex);
            if(add_texture&&(frame_.textures.size()>=max_frame_textures||frame_bytes_+bytes>max_texture_bytes))return batch_full();
        }
        d.first=frame_.indices.size();d.count=index_count;
        validate_draw(d);
        grow(frame_.vertices,verts.size(),max_vertices);
        grow(frame_.indices,index_count,max_indices);
        grow(frame_.draws,1,max_draws);
        if(add_texture)grow(frame_.textures,1,max_frame_textures);
        frame_.vertices.insert(frame_.vertices.end(),verts.begin(),verts.end());
        auto emit=[&](uint32_t i){frame_.indices.push_back(uint16_t(indices[i]));};
        if(!expanded.empty())for(auto index:expanded)frame_.indices.push_back(uint16_t(index));
        else if(packet.primitive==4)for(uint32_t i=0;i<packet.count;++i)emit(i);
        else for(uint32_t i=0;i<packet.count-2;++i){
            if(packet.primitive==5){emit(0);emit(i+1);emit(i+2);}
            else if(i&1){emit(i+1);emit(i);emit(i+2);}
            else {emit(i);emit(i+1);emit(i+2);}
        }
        if(add_texture){frame_.textures.push_back(std::move(tex));frame_bytes_+=bytes;}
        frame_.draws.push_back(d);error_.clear();return true;
    }catch(const std::invalid_argument& e){if(programmable_&&!needs_retire_)return draw_programmable(ring,packet);error_=e.what();return false;}
}
Frame XenosDrawBridge::finish(){
    if(!recording_)throw std::logic_error("GPU no frame to finish");
    validate(frame_);
    recording_=false;in_flight_=true;
    return std::exchange(frame_,{});
}
}

namespace vita_recomp::render {
namespace {
uint32_t bits(float f){uint32_t v;std::memcpy(&v,&f,4);return v;}
uint32_t header(uint32_t op,uint32_t count){return 0xc0000000u|((count-1)<<16)|(op<<8);}
void packet(std::vector<uint32_t>& out,uint32_t op,std::initializer_list<uint32_t> values){
    out.push_back(header(op,values.size()));out.insert(out.end(),values);
}
void registers(std::vector<uint32_t>& out,uint32_t reg,std::initializer_list<uint32_t> values){
    out.push_back((uint32_t(values.size()-1)<<16)|reg);out.insert(out.end(),values);
}
void append(std::vector<uint32_t>& out,const std::array<uint32_t,3>& ins){out.insert(out.end(),ins.begin(),ins.end());}
std::array<uint32_t,3> fetch(unsigned dst,unsigned slot,unsigned format,unsigned swiz,unsigned stride){
    return {dst<<12|1u<<19|(slot/3)<<20|(slot%3)<<25,swiz|format<<16,stride};
}
std::array<uint32_t,3> export_max(unsigned dst,unsigned src){
    return {dst|1u<<15|15u<<16|50u<<26,0,src<<16|src<<8|2u<<24|3u<<30};
}
std::array<uint32_t,3> dp4(unsigned component,unsigned temp,unsigned constant){
    return {3u|1u<<(16+component)|50u<<26,0,temp<<16|constant<<8|15u<<24|1u<<31};
}
std::vector<uint32_t> vertex_code(bool arithmetic=false){
    // Two packed 48-bit EXEC instructions: six then two, the second ends.
    uint32_t first=1|(6u<<12)|(5u<<16),second=7|((arithmetic?3u:2u)<<12);
    std::vector<uint32_t> out{first,(1u<<12)|(second<<16),(second>>16)|(2u<<28)};
    append(out,fetch(1,0,57,0xa88,3));
    append(out,fetch(2,1,31,0x688,1));
    for(unsigned c=0;c<4;++c){
        auto ins=dp4(c,1,c);
        if(arithmetic)ins[1]=0x00555500u; // both DP4 inputs cyclically swizzled
        append(out,ins);
    }
    append(out,export_max(62,3));
    if(arithmetic){
        // r4 = r2.yxzw * c4 + c5
        append(out,{4u|15u<<16|50u<<26,0x000d0000u,2u<<16|4u<<8|5u|11u<<24|1u<<31});
    }
    append(out,export_max(0,arithmetic?4:2));
    return out;
}
std::vector<uint32_t> pixel_code(bool tint=false,bool arithmetic=false){
    // EXEC_END with two instructions: texture fetch, then color export.
    std::vector<uint32_t> out{1|((tint?3u:2u)<<12)|(1u<<16),2u<<12,0};
    append(out,{1u|(1u<<12)|(1u<<19)|(1u<<20)|(4u<<26),0x688u|(15u<<12)|(2u<<16),1u<<14});
    if(tint){
        // Temporary r2 = sampled r1 * fragment c3, then MAX alias export.
        append(out,{2u|15u<<16|50u<<26,arithmetic?0x00005500u:0u,1u<<16|3u<<8|1u<<24|1u<<31});
        append(out,export_max(0,2));
    }else append(out,export_max(0,1));
    return out;
}
}
Pm4Fixture::Pm4Fixture():memory_(256*1024),physical_(memory_),ring_(memory_,physical_){
    virt_=physical_.allocate(0x10000,4,0,0xffffffff,4096);
    if(!virt_)throw std::runtime_error("PM4 fixture allocation");
    base_=physical_.physical_address(virt_);
    ring_.initialize(base_,9); // 4096 bytes / 1024 dwords
    ring_.enable_writeback(base_+0x1000,2);ring_.set_draw_sink(&bridge_);
    // Two independent vertex fetch streams, one BE U16 DMA stream.
    float xyz[4][3]={{-1,1,0},{1,1,0},{-1,-1,0},{1,-1,0}};
    uint16_t uv[4][2]={{0,0},{0x4000,0},{0,0x4000},{0x4000,0x4000}};
    for(unsigned i=0;i<4;++i){
        for(unsigned j=0;j<3;++j)memory_.store<uint32_t>(virt_+0x2000+i*12+j*4,bits(xyz[i][j]));
        memory_.store<uint32_t>(virt_+0x2100+i*4,uint32_t(uv[i][0])|(uint32_t(uv[i][1])<<16));
        memory_.store<uint16_t>(virt_+0x2200+i*2,uint16_t(i));
    }
    // 64x64 tiled texture. A deliberately asymmetric RGBA pattern lets the
    // host reference detect wrong bank/pipe, lane endian or orientation.
    for(unsigned y=0;y<64;++y)for(unsigned x=0;x<64;++x){
        uint32_t rgba=(((x/8)^(y/8))&1)?0xffe58430u:0xff28685du;
        if(x<5||y<5)rgba=0xffe7d5a0;
        memory_.store<uint32_t>(virt_+0x4000+xenos_tiled_offset(x,y,64,4),rgba);
    }
    auto vs=vertex_code(),ps=pixel_code();
    // Upload VS via physical IM_LOAD and PS via IM_LOAD_IMMEDIATE.
    for(size_t i=0;i<vs.size();++i)memory_.store<uint32_t>(virt_+0x3000+i*4,vs[i]);
    packet(commands_,0x27,{base_+0x3000,uint32_t(vs.size())});
    commands_.push_back(header(0x2b,uint32_t(ps.size()+2)));commands_.push_back(1);commands_.push_back(ps.size());
    commands_.insert(commands_.end(),ps.begin(),ps.end());
    packet(commands_,0x2d,{1u<<16,(base_+0x2000)|3u,(12u<<2)|2u,(base_+0x2100)|3u,(4u<<2)|2u});
    packet(commands_,0x2d,{(1u<<16)|6u,2u|(2u<<22)|(1u<<31),((base_+0x4000)&0xfffff000u)|6u|(2u<<6),
        63u|(63u<<13),0x688u<<1|1u<<19|1u<<21,0,1u<<9});
    registers(commands_,0x2200,{0x36,0x00010001,0});
    registers(commands_,0x2205,{0,0x3f});
    registers(commands_,0x2208,{4});
    registers(commands_,0x2100,{0xffffff,0,0});
    registers(commands_,0x2104,{15});
    registers(commands_,0x200e,{0,width|(height<<16)});
    registers(commands_,0x2080,{0,0x80000000u,width|(height<<16)});
    registers(commands_,0x210f,{bits(width*.5f),bits(width*.5f),bits(-float(height)*.5f),bits(height*.5f),bits(1),bits(0)});
    // Submit init once; the same shader/fetch state persists across frames.
    for(auto v:commands_){memory_.store<uint32_t>(virt_+4*wptr_,v);wptr_=(wptr_+1)%1024;}
    ring_.submit(wptr_);
    if(ring_.pump().state!=GpuRing::State::idle)throw std::runtime_error("PM4 fixture setup rejected");
    commands_.clear();
}
Frame Pm4Fixture::frame(float phase,bool arithmetic){
    bridge_.begin();
    commands_.clear();
    if(arithmetic!=arithmetic_){
        auto code=vertex_code(arithmetic);
        commands_.push_back(header(0x2b,uint32_t(code.size()+2)));commands_.push_back(0);commands_.push_back(code.size());
        commands_.insert(commands_.end(),code.begin(),code.end());
        if(arithmetic)packet(commands_,0x2d,{16,bits(.5f),bits(.25f),bits(1),bits(1),bits(.25f),bits(.125f),0,0});
        arithmetic_=arithmetic;
    }
    auto matrix=[&](float x,float wave,float z){
        // Four c registers are the four column vectors read by DP4.
        float row[16]={.49f,0,0,x,0,.74f,0,0,0,0,0,z,wave,0,0,1};
        commands_.push_back(header(0x2d,17));commands_.push_back(0);
        for(float v:row)commands_.push_back(bits(v));
    };
    auto upload=[&](bool tint){
        auto code=pixel_code(tint,arithmetic);
        commands_.push_back(header(0x2b,uint32_t(code.size()+2)));
        commands_.push_back(1);commands_.push_back(code.size());
        commands_.insert(commands_.end(),code.begin(),code.end());
    };
    upload(false);
    matrix(-.43f,.20f*std::sin(phase),.55f);
    packet(commands_,0x22,{0,(4u<<16)|6u,base_+0x2200,4u|(1u<<30)});
    upload(true);
    packet(commands_,0x2d,{1024+3*4,bits(1.f),bits(.5f),bits(.25f),bits(1.f)});
    matrix(.43f,-.20f*std::sin(phase),.25f);
    packet(commands_,0x36,{(4u<<16)|6u|(2u<<6)});
    for(auto v:commands_){memory_.store<uint32_t>(virt_+4*wptr_,v);wptr_=(wptr_+1)%1024;}
    ring_.submit(wptr_);
    auto result=ring_.pump();
    if(result.state!=GpuRing::State::idle)throw std::runtime_error("PM4 fixture draw rejected at "+std::to_string(result.header));
    return bridge_.finish();
}
// A separate original, non-title multipass fixture exercises target switching,
// shader events, resolves, cleared depth, and texture reuse from guest RAM.
EdramFixture::EdramFixture(TargetRenderer& renderer)
    :memory_(4*1024*1024),physical_(memory_),ring_(memory_,physical_),backend_(renderer),bridge_(renderer){
    virt_=physical_.allocate(0x20000,4,0,0xffffffff,4096);
    if(!virt_)throw std::runtime_error("EDRAM fixture allocation");
    base_=physical_.physical_address(virt_);
    ring_.initialize(base_,9);ring_.enable_writeback(base_+0x1000,2);ring_.set_draw_sink(&bridge_);
    float xyz[4][3]={{-1,1,0},{1,1,0},{-1,-1,0},{1,-1,0}};
    constexpr uint16_t one=0x3c00;
    uint16_t uv[4][2]={{0,0},{one,0},{0,one},{one,one}};
    for(unsigned i=0;i<4;++i){
        for(unsigned j=0;j<3;++j)memory_.store<uint32_t>(virt_+0x2000+i*12+j*4,bits(xyz[i][j]));
        memory_.store<uint32_t>(virt_+0x2100+i*4,uint32_t(uv[i][0])|(uint32_t(uv[i][1])<<16));
    }
    // Separate patterned RGBA texture. Unequal edges distinguish orientation
    // and R/B swaps after resolve.
    for(unsigned y=0;y<64;++y)for(unsigned x=0;x<64;++x){
        uint32_t rgba=(((x/8)^(y/8))&1)?0xffe58430u:0xff28685du;
        if(x<6)rgba=0xff2840e0u;
        if(y<5)rgba=0xff83d4e0u;
        memory_.store<uint32_t>(virt_+0x4000+xenos_tiled_offset(x,y,64,4),rgba);
    }
    float rectangle[6]={-.5f,-.5f,127.5f,-.5f,-.5f,95.5f};
    for(unsigned i=0;i<6;++i)memory_.store<uint32_t>(virt_+0x2300+i*4,bits(rectangle[i]));
    auto vs=vertex_code();
    for(size_t i=0;i<vs.size();++i)memory_.store<uint32_t>(virt_+0x3000+i*4,vs[i]);
    packet(commands_,0x27,{base_+0x3000,uint32_t(vs.size())});
    registers(commands_,0x2200,{0x36,0x00010001,0});
    registers(commands_,0x2205,{0,0x3f});
    registers(commands_,0x2100,{0xffffff,0,0});
    registers(commands_,0x2104,{15});
    execute();
}
void EdramFixture::execute(){
    for(auto v:commands_){memory_.store<uint32_t>(virt_+4*wptr_,v);wptr_=(wptr_+1)%1024;}
    commands_.clear();ring_.submit(wptr_);
    auto result=ring_.pump();
    if(result.state!=GpuRing::State::idle)
        throw std::runtime_error("EDRAM fixture ring stopped at "+std::to_string(result.header)+" cursor "+std::to_string(ring_.read_pointer()));
}
void EdramFixture::render(float phase,bool clip_composite){
    auto bind_target=[&](const TargetSpec& t){
        registers(commands_,0x2000,{t.pitch,t.color_base,t.depth_base});
        registers(commands_,0x200e,{0,t.width|(t.height<<16)});
        registers(commands_,0x2080,{0,0x80000000u,t.width|(t.height<<16)});
        registers(commands_,0x210f,{bits(t.width*.5f),bits(t.width*.5f),
            bits(-float(t.height)*.5f),bits(t.height*.5f),bits(1),bits(0)});
        registers(commands_,0x2208,{4});
    };
    auto bind_vertices=[&]{
        packet(commands_,0x2d,{1u<<16,(base_+0x2000)|3u,(12u<<2)|2u,(base_+0x2100)|3u,(4u<<2)|2u});
    };
    auto bind_texture=[&](uint32_t addr,uint32_t w,uint32_t h,uint32_t endian){
        uint32_t address=2u|((w/32)<<22)|(1u<<31),filter=1u<<19|1u<<21;
        if(w==128){address|=(2u<<10)|(2u<<13);filter=0;} // exact nearest composition
        packet(commands_,0x2d,{(1u<<16)|6u,address,
            ((base_+addr)&0xfffff000u)|6u|(endian<<6),(w-1)|((h-1)<<13),
            0x688u<<1|filter,0,1u<<9});
    };
    auto upload=[&](bool tint){
        auto ps=pixel_code(tint);
        commands_.push_back(header(0x2b,uint32_t(ps.size()+2)));commands_.push_back(1);
        commands_.push_back(ps.size());commands_.insert(commands_.end(),ps.begin(),ps.end());
    };
    auto matrix=[&](float sx,float sy,float x,float y,float z,float wave=0){
        float row[16]={sx,0,0,x,0,sy,0,y,0,0,0,z,wave,0,0,1};
        commands_.push_back(header(0x2d,17));commands_.push_back(0);
        for(float v:row)commands_.push_back(bits(v));
    };
    auto draw=[&]{packet(commands_,0x36,{(4u<<16)|6u|(2u<<6)});};
    bind_target(small_target);bind_vertices();bind_texture(0x4000,64,64,2);
    registers(commands_,0x2200,{0x36,0x00010001,0});
    upload(false);matrix(.72f,.76f,-.18f,.06f,.2f,.08f*std::sin(phase));draw();
    // This is an actual mid-frame retirement, not an idle bit override.
    packet(commands_,0x26,{0});
    packet(commands_,0x58,{3,(base_+0x1010)|2u,0x6070a0b0});
    upload(true);
    packet(commands_,0x2d,{1024+3*4,bits(.5f),bits(1.f),bits(.25f),bits(1.f)});
    matrix(.72f,.72f,.27f,-.18f,.8f);draw();
    // First target resolves into an actual guest-owned tiled texture.
    float rectangle[6]={-.5f,-.5f,127.5f,-.5f,-.5f,95.5f};
    for(unsigned i=0;i<6;++i)memory_.store<uint32_t>(virt_+0x2300+i*4,bits(rectangle[i]));
    registers(commands_,0x2208,{6});
    registers(commands_,0x2302,{0});
    registers(commands_,0x2318,{0x100300u,base_+0x8000,128u|(96u<<16),6u<<7|2u});
    registers(commands_,0x231d,{0xffffff00u,0xff211b16u,0xff211b16u});
    packet(commands_,0x2d,{1u<<16,(base_+0x2300)|3u,(6u<<2)|2u});
    packet(commands_,0x36,{(3u<<16)|8u|(2u<<6)});
    // A full-screen second target samples the resolved surface, with depth
    // disabled because this is a composition pass.
    bind_target(big_target);bind_vertices();bind_texture(0x8000,128,96,2);
    registers(commands_,0x2200,{0,0x00010001,0});
    upload(false);matrix(1,1,0,0,.5f);
    if(clip_composite){
        // Signed window offset enabled for both viewport and window
        // scissor; intentionally non-tile-aligned boundaries.
        registers(commands_,0x2205,{1u<<16});
        registers(commands_,0x2080,{0x7ff6u|(7u<<16),177u|(106u<<16),487u|(345u<<16)});
        registers(commands_,0x210f,{bits(200),bits(352),bits(-150),bits(228),bits(.5f),bits(.25f)});
    }
    draw();
    if(clip_composite)registers(commands_,0x2205,{0});
    packet(commands_,0x26,{0});
    execute();
    if(fence_value()!=0x6070a0b0||!bridge_.complete())
        throw std::runtime_error("EDRAM fixture did not retire");
}
Texture EdramFixture::frame(float phase){render(phase);return backend_.snapshot(big_target);}
void EdramFixture::present(){
    const auto& t=big_target;
    if(!scanout_){
        scanout_=physical_.allocate(t.width*t.height*4,4,0,0xffffffff,4096);
        if(!scanout_)throw std::runtime_error("frontbuffer allocation");
    }
    auto p=physical_.physical_address(scanout_);
    float rectangle[6]={-.5f,-.5f,float(t.width)-.5f,-.5f,-.5f,float(t.height)-.5f};
    for(unsigned i=0;i<6;++i)memory_.store<uint32_t>(virt_+0x2300+i*4,bits(rectangle[i]));
    registers(commands_,0x2000,{t.pitch,t.color_base,t.depth_base});
    registers(commands_,0x200e,{0,t.width|(t.height<<16)});
    registers(commands_,0x2080,{0,0x80000000u,t.width|(t.height<<16)});
    registers(commands_,0x2208,{6});registers(commands_,0x2302,{0});
    registers(commands_,0x2318,{0x100000u,p,t.width|(t.height<<16),6u<<7|2u});
    packet(commands_,0x2d,{1u<<16,(base_+0x2300)|3u,(6u<<2)|2u});
    packet(commands_,0x36,{(3u<<16)|8u|(2u<<6)});
    auto words=ring_.swap_commands({2u|((t.width/32)<<22)|(1u<<31),scanout_|6u|(2u<<6),
        (t.width-1)|((t.height-1)<<13),0x688u<<1,0,1u<<9},scanout_,6,0,t.width,t.height);
    commands_.insert(commands_.end(),words.begin(),words.end());
    execute();
}
Texture EdramFixture::frontbuffer()const{
    if(!scanout_)throw std::logic_error("frontbuffer not allocated");
    TextureFetch f{};f.physical=physical_.physical_address(scanout_);f.width=big_target.width;
    f.height=big_target.height;f.pitch=f.width;f.endian=2;f.swizzle=0x688;f.tiled=true;
    return read_texture(ring_,f);
}
Texture EdramFixture::resolved_texture()const{
    TextureFetch f{};f.physical=base_+0x8000;f.width=128;f.height=96;f.pitch=128;f.endian=2;
    f.swizzle=0x688;f.tiled=true;return read_texture(ring_,f);
}
Texture EdramFixture::resample_resolve(bool overwrite){
    // Current registers are those of the final composition draw. Write via
    // a guest alias to prove that the exact byte check rejects stale images.
    if(overwrite){
        memory_.store<uint32_t>(0xc0000000u+base_+0x8000+xenos_tiled_offset(0,0,128,4),0xffc0ffeeu);
    }
    packet(commands_,0x36,{(4u<<16)|6u|(2u<<6)});
    packet(commands_,0x26,{0});
    execute();return backend_.snapshot(big_target);
}
uint32_t EdramFixture::fence_value()const{return memory_.load<uint32_t>(virt_+0x1010);}
void EdramFixture::partial_commands(uint32_t dest){
    // Half-pixel coordinates are exact multiples of the resolve alignment
    // after correction. Independent subrectangle and raw copy, R/B swap.
    float rectangle[6]={7.5f,7.5f,47.5f,7.5f,7.5f,31.5f};
    for(unsigned i=0;i<6;++i)memory_.store<uint32_t>(virt_+0x2300+i*4,bits(rectangle[i]));
    const auto& t=small_target;
    registers(commands_,0x2000,{t.pitch,t.color_base,t.depth_base});
    registers(commands_,0x200e,{0,t.width|(t.height<<16)});
    registers(commands_,0x2080,{0,0x80000000u,t.width|(t.height<<16)});
    registers(commands_,0x2208,{6});
    registers(commands_,0x2302,{0});
    registers(commands_,0x2318,{0,dest,128u|(96u<<16),6u<<7|3u|(1u<<24)});
    packet(commands_,0x2d,{1u<<16,(base_+0x2300)|3u,(6u<<2)|2u});
    packet(commands_,0x36,{(3u<<16)|8u|(2u<<6)});
}
Texture EdramFixture::partial_resolve(){
    constexpr uint32_t dest=0x14000;
    std::vector<uint8_t> sentinel(128*96*4,0xa5);
    memory_.write(virt_+dest,sentinel.data(),sentinel.size());
    partial_commands(base_+dest);execute();
    TextureFetch f{};f.physical=base_+dest;f.width=128;f.height=96;f.pitch=128;
    f.endian=3;f.swizzle=0x688;f.tiled=true;return read_texture(ring_,f);
}
bool EdramFixture::reject_overlapping_resolve(){
    partial_commands(base_);
    // Submit once; a failed copy must stop precisely at its draw packet.
    auto expected=(wptr_+commands_.size()-2)%1024;
    for(auto v:commands_){memory_.store<uint32_t>(virt_+4*wptr_,v);wptr_=(wptr_+1)%1024;}
    commands_.clear();ring_.submit(wptr_);
    auto result=ring_.pump();
    return result.state==GpuRing::State::unsupported&&ring_.read_pointer()==expected&&ring_.pending();
}
}
