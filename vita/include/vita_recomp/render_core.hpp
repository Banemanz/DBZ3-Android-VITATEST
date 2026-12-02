#pragma once
#include <stdexcept>
#include <array>
#include <cstdint>
#include <vector>
#include <memory>
#include <cstddef>
#include <optional>
#include <utility>
#include <cstdio>
#include <atomic>
#include <functional>
#include <mutex>
#include "xenos_program.hpp"
#include "render_storage.hpp"
namespace vita_recomp::render {
constexpr uint32_t width=960,height=544,display_pitch=1024;
constexpr uint32_t max_vertices=65535,max_indices=196608,max_draws=1024;
constexpr uint32_t max_frame_textures=64,max_texture_bytes=8*1024*1024;
// Guest intermediates (including 1280x720) are independent of 544p output.
// Retain the previous maximum decoded 4 MiB surface allocation.
constexpr uint32_t max_surface_dimension=2048,max_surface_pixels=1024*1024;
constexpr bool bounded_surface(uint32_t w,uint32_t h) noexcept {
    return w&&h&&w<=max_surface_dimension&&h<=max_surface_dimension&&
           uint64_t((w+7u)&~7u)*h<=max_surface_pixels;
}
struct Vertex {
    // Four contiguous floats for the optional homogeneous GXM stream.
    float x=0,y=0,z=0,w=1;uint32_t rgba=0;float u=0,v=0;
    ShaderVec float_rgba{}; // unquantized native COLOR varying
    ShaderVec aux_uv{}; // third homogeneous UV pair (two reserved lanes)
    constexpr Vertex()=default;
    constexpr Vertex(float x_,float y_,float z_,uint32_t c,float u_,float v_,float w_=1):
        x(x_),y(y_),z(z_),w(w_),rgba(c),u(u_),v(v_){}
};
static_assert(sizeof(Vertex)==60);
using Matrix=std::array<float,16>;
constexpr Matrix identity={1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
enum class Material:uint8_t {color,texture};
// Two independently filtered samples, combined in the native fragment stage.
enum class TextureCombine:uint8_t {none,multiply,minimum,maximum,triple_poly};
enum class Blend:uint8_t {opaque,alpha,additive};
enum class Depth:uint8_t {never,less,equal,less_equal,greater,not_equal,greater_equal,always};
enum class Cull:uint8_t {none,clockwise,counterclockwise};
enum class Filter:uint8_t {point,linear};
enum class Address:uint8_t {clamp,repeat,mirror,mirror_once,halfway,mirror_halfway,border,mirror_border};
struct Viewport {
    float xs, xo, ys, yo, zs, zo;
    bool operator==(const Viewport& b)const noexcept{
        return xs==b.xs&&xo==b.xo&&ys==b.ys&&yo==b.yo&&zs==b.zs&&zo==b.zo;
    }
};
struct Scissor {uint32_t left,top,right,bottom;};
enum class StencilOp:uint8_t {keep,zero,replace,incr,decr,invert,incr_wrap,decr_wrap};
struct StencilFace {
    Depth test=Depth::always;
    StencilOp fail=StencilOp::keep,depth_fail=StencilOp::keep,pass=StencilOp::keep;
    uint8_t reference=0,compare_mask=255,write_mask=0;
    bool operator==(const StencilFace& b)const noexcept {
        return test==b.test&&fail==b.fail&&depth_fail==b.depth_fail&&pass==b.pass&&
               reference==b.reference&&compare_mask==b.compare_mask&&write_mask==b.write_mask;
    }
};
struct Texture;
struct ProgramSampler {std::shared_ptr<const Texture> texture;Filter filter=Filter::point;Address u=Address::clamp,v=Address::clamp;std::optional<Filter> min_filter{};uint32_t border=0;};
struct ProgrammableDraw {
    std::shared_ptr<const ShaderProgram> pixel;
    ShaderUniforms uniforms;
    std::array<ProgramSampler,32> samplers;
    uint16_t varying_mask=0;
    uint32_t first_vertex=0;
    std::vector<ShaderVertex> vertices;
};
// Compile with actual absent/constant varyings and optionally fold immutable
// uniform sampler resources. No content-specific shader signatures.
std::optional<FragmentPlan> prepare_draw_fragment(const ProgrammableDraw&,bool fold_solid_textures=true);
// Independent draw-time validation on real bindings / interpolators.
struct FragmentValidationStats {uint32_t checked=0,scalar_rejects=0,simd_rejects=0;};
FragmentValidationStats fragment_validation_stats() noexcept;
struct FragmentValidation {bool scalar=false,simd=false;};
FragmentValidation validate_draw_fragment(const ProgrammableDraw&,const FragmentPlan&);

constexpr size_t max_program_bytes=8*1024*1024;
struct Draw {
    uint32_t first,count;
    Material material;Blend blend;bool depth_write;
    uint16_t texture_slot=0; // 0: legacy inline texture; 1+: immutable snapshots
    Depth depth=Depth::less_equal;Cull cull=Cull::none;Filter filter=Filter::point;
    Address address_u=Address::clamp,address_v=Address::clamp;
    std::array<float,4> tint{1,1,1,1};
    bool tinted=false;
    Matrix transform=identity; // row-vector: [x y z 1] * matrix, depth [0,w]
    std::optional<Viewport> viewport{};
    std::optional<Scissor> scissor{};
    // Xenos RB_BLENDCONTROL (separate RGB/alpha operations). Existing
    // synthetic fixtures may continue using the three legacy Blend modes.
    std::optional<uint32_t> blend_word{};
    StencilFace stencil_front{},stencil_back{}; // screen-space CCW and CW
    uint8_t color_mask=15; // Xenos R,G,B,A bits (GXM uses A,R,G,B).
    std::shared_ptr<const ProgrammableDraw> programmable{};
    std::optional<Depth> alpha_test{};
    float alpha_ref=0;
    bool clip_position=false; // native float4 position / UV passthrough
    ShaderVec texture_bias{}; // affine texture output after filtering
    bool affine_texture=false;
    bool float_color=false; // float4 homogeneous COLOR profile
    bool depth_clamp=false; // programmable D24 depth when guest clipping is disabled
    TextureCombine texture_combine=TextureCombine::none;
    uint16_t second_texture_slot=0;
    Filter second_filter=Filter::point;
    Address second_u=Address::clamp,second_v=Address::clamp;
    uint16_t third_texture_slot=0;
    Filter third_filter=Filter::point;
    Address third_u=Address::clamp,third_v=Address::clamp;
    // Per-channel polynomial: constant, linear a/b/c, then aa/ab/ac/bb/bc/cc.
    std::array<ShaderVec,10> texture_poly{};
    // In the multi-sample profile float_rgba carries (u0,v0,u1,v1).
};
uint32_t effective_blend_word(const Draw&) noexcept;
bool valid_blend_word(uint32_t) noexcept;
// Immutable GPU-authored generation. CPU observation is a one-time
// transaction shared by every copy of a texture descriptor. A failed
// materializer leaves the source intact for a safe retry.
struct Texture;
// Sample-zero reinterpretation of equally pitched physical EDRAM grids.
// Logarithms are at most one; shifts are applied before division.
struct PhysicalColorView {
    uint8_t source_x=0,source_y=0,dest_x=0,dest_y=0;
    bool all_samples=false;
};
class DeferredTexturePixels {
public:
    using Read=std::function<RenderPixels()>;
    DeferredTexturePixels(size_t count,Read read,std::shared_ptr<const Texture> source={},uint16_t swizzle=0x688,std::optional<PhysicalColorView> physical={},bool point_scale=false):count_(count),read_(std::move(read)),source_(std::move(source)),swizzle_(swizzle),physical_(physical),point_scale_(point_scale) {
        if(!count_||!read_)throw std::invalid_argument("missing deferred texture source");
    }
    size_t size()const noexcept{return count_;}
    std::shared_ptr<const Texture> view_source()const noexcept{return source_.lock();}
    uint16_t view_swizzle()const noexcept{return swizzle_;}
    const std::optional<PhysicalColorView>& physical_view()const noexcept{return physical_;}
    bool point_scale()const noexcept{return point_scale_;}
    bool ready()const noexcept{return ready_.load(std::memory_order_acquire);}
    const RenderPixels& pixels()const{
        if(!ready())std::call_once(once_,[this]{
            auto pixels=read_();
            if(pixels.size()!=count_)throw std::runtime_error("invalid deferred texture extent");
            pixels_=std::move(pixels);
            read_={}; // release native backing only after exact CPU copy
            ready_.store(true,std::memory_order_release);
        });
        return pixels_;
    }
private:
    size_t count_;
    mutable Read read_;
    mutable std::once_flag once_;
    mutable RenderPixels pixels_;
    mutable std::atomic<bool> ready_{false};
    const std::weak_ptr<const Texture> source_;
    const uint16_t swizzle_;
    const std::optional<PhysicalColorView> physical_;
    const bool point_scale_;
};
struct Texture {
    uint32_t width=0,height=0;RenderPixels rgba;
    // D24 sampling retains original 24-bit words and applies descriptor
    // swizzle in the programmable sampler, not via an 8-bit conversion.
    bool depth24=false;uint16_t depth_swizzle=0x688;
    // Only immutable exported color resources may carry a deferred source.
    std::shared_ptr<DeferredTexturePixels> deferred{};
    size_t pixel_count()const noexcept{return deferred?deferred->size():rgba.size();}
    bool cpu_resident()const noexcept{return !deferred||deferred->ready();}
    const RenderPixels& pixels()const{return deferred?deferred->pixels():rgba;}
    // CPU ownership transitions require a mutable, independent image.
    Texture cpu_copy()const{return {width,height,RenderPixels(pixels()),depth24,depth_swizzle};}
    Texture()=default;
    Texture(uint32_t w,uint32_t h,RenderPixels pixels,bool depth=false,uint16_t swizzle=0x688)
        :width(w),height(h),rgba(std::move(pixels)),depth24(depth),depth_swizzle(swizzle){}
    template<class Alloc> Texture(uint32_t w,uint32_t h,const std::vector<uint32_t,Alloc>& pixels,bool depth=false,uint16_t swizzle=0x688)
        :width(w),height(h),rgba(pixels.begin(),pixels.end()),depth24(depth),depth_swizzle(swizzle){}

};
// Preserve logical RGBA semantics while moving sampling channel selection
// to a native fragment program. Only exact byte permutations/constants.
inline uint32_t swizzle_rgba8(uint32_t v,uint16_t swizzle) noexcept {
    uint32_t out=0;
    for(unsigned c=0;c<4;++c){unsigned k=(swizzle>>(3*c))&7;
        out|=(k<4?((v>>(8*k))&255u):k==5?255u:0u)<<(8*c);}
    return out;
}
inline std::shared_ptr<const Texture> channel_texture_view(std::shared_ptr<const Texture> source,uint16_t swizzle){
    if(!source||source->depth24)throw std::invalid_argument("invalid channel view source");
    if(swizzle==0x688)return source;
    for(unsigned c=0;c<4;++c)if(((swizzle>>(3*c))&7)>5)throw std::invalid_argument("invalid channel view lane");
    auto image=std::make_shared<Texture>();image->width=source->width;image->height=source->height;
    auto count=source->pixel_count();
    image->deferred=std::make_shared<DeferredTexturePixels>(count,[source,swizzle,count]{
        RenderPixels output(count);const auto& pixels=source->pixels();
        for(size_t i=0;i<count;++i)output[i]=swizzle_rgba8(pixels[i],swizzle);
        return output;
    },source,swizzle);
    return image;
}
// Exact center-sampled logical expansion of an immutable preview. A GPU
// or scanout consumer may bypass the expanded buffer only when the
// integer-scale composition proof applies; all other consumers see pixels().
std::shared_ptr<const Texture> point_scaled_texture(std::shared_ptr<const Texture>,uint32_t,uint32_t);
inline bool integer_point_scale(const Texture& view,const Texture& source) noexcept {
    return source.width&&source.height&&view.width>=source.width&&view.height>=source.height&&
        view.width%source.width==0&&view.height%source.height==0;
}
// Flatten a bounded chain of exact integer point expansions and channel
// views. Channel selection commutes with integer point expansion. Physical
// grid gathers and fractional/linear sampling still require their own path.
struct PointScaleBinding {
    std::shared_ptr<const Texture> root;
    uint16_t swizzle=0x688;
    unsigned factor=0;
};
inline PointScaleBinding point_scale_binding(const std::shared_ptr<const Texture>& image,
        Filter filter,Address u,Address v) noexcept {
    if(!image||filter!=Filter::point||u!=Address::clamp||v!=Address::clamp)return {};
    auto root=image;uint16_t swizzle=0x688;bool scaled=false;
    for(unsigned i=0;i<16&&root->deferred&&!root->cpu_resident();++i){
        if(root->deferred->physical_view())break;
        auto parent=root->deferred->view_source();
        if(!parent)break;
        if(root->deferred->point_scale()){
            if(!integer_point_scale(*root,*parent))break;
            scaled=true;
        }else{
            if(parent->width!=root->width||parent->height!=root->height)break;
            const auto inner=root->deferred->view_swizzle();uint16_t composed=0;
            for(unsigned c=0;c<4;++c){
                unsigned k=(swizzle>>(3*c))&7;
                if(k<4)k=(inner>>(3*k))&7;
                if(k>5)return {};
                composed|=uint16_t(k<<(3*c));
            }
            swizzle=composed;
        }
        root=std::move(parent);
    }
    if(!scaled||!integer_point_scale(*image,*root))return {};
    const unsigned f=image->width/root->width;
    if((f!=2&&f!=4&&f!=8)||image->height/root->height!=f)return {};
    return {std::move(root),swizzle,f};
}
// UV endpoints for a point-sampled restore quad. For downsampling select
// the first physical sample, not the center of the sample group.
inline std::array<float,2> physical_grid_uv(unsigned dest,unsigned source,unsigned dest_log,unsigned source_log) noexcept {
    const float ratio=float(1u<<dest_log)/float(1u<<source_log);
    const float bias=(ratio>1.f?.5f-.5f*ratio:0.f)/source;
    return {bias,bias+float(dest)*ratio/source};
}
struct Frame {
    std::vector<Vertex> vertices;
    std::vector<uint16_t> indices;
    std::vector<Draw> draws;
    Texture texture;
    std::vector<std::shared_ptr<const Texture>> textures;
};
// Guest EDRAM mappings: 32-bit RGBA and D24S8; samples_log2 governs tile accounting.
// Native rasterization is deliberately single-sample.
struct TargetSpec {
    uint32_t color_base=0,depth_base=0,pitch=0,width=0,height=0;
    uint8_t samples_log2=0;
    bool operator==(const TargetSpec& b)const noexcept{
        return color_base==b.color_base&&depth_base==b.depth_base&&pitch==b.pitch&&width==b.width&&height==b.height&&samples_log2==b.samples_log2;
    }
};
constexpr size_t max_targets=4;
enum class ColorSlot:uint8_t {vacant,reusable,pinned};
// Select a writable color slot. Restoring previous pixels excludes the
// current source; pinned destinations require new storage (copy-on-write).
unsigned choose_color_slot(const std::array<ColorSlot,3>& slots,unsigned current,bool restore);
uint32_t target_tiles(const TargetSpec&);
uint32_t target_max_nonaliased_height(uint32_t pitch,uint8_t samples_log2,uint32_t color,uint32_t depth);
bool targets_overlap(const TargetSpec&,const TargetSpec&);
void validate_target(const TargetSpec&);
// Storage-preserving scene submission. Asynchronous renderers explicitly
// expose pending work and must drain it at guest fences and CPU readback.
class TargetRenderer {
public:
    virtual ~TargetRenderer()=default;
    virtual bool gpu_idle()const noexcept{return true;}
    virtual void wait_gpu(){}
    // Release only reconstructible caches; never authoritative EDRAM or queued work.
    virtual void trim_optional_caches() noexcept {}
    virtual void submit(const TargetSpec&,const Frame&,bool preserve)=0;
    virtual Texture snapshot(const TargetSpec&)=0;
    virtual void clear_depth(const TargetSpec&,float,uint8_t=0){throw std::logic_error("backend depth clear unavailable");}
    virtual bool present(std::shared_ptr<const Texture>){return false;}
    virtual bool present_frame(const Frame&){return false;}
    virtual void discard(const TargetSpec&){throw std::logic_error("backend target discard unavailable");}
    // Capability is opt-in: the native-only fixture retains fail-closed
    // target ownership semantics. AOT can restore a full raw tile image.
    virtual bool edram_transfers() const noexcept{return false;}
    virtual void restore_edram_target(const TargetSpec&){throw std::logic_error("EDRAM transfer unavailable");}
    virtual void clear_region(const TargetSpec&,Scissor,std::optional<uint32_t>,std::optional<std::pair<float,uint8_t>>){throw std::logic_error("partial target clear unavailable");}
    // Optional backend association with the immutable captured CPU image.
    // Guest-visible bytes remain authoritative; backends may discard the
    // association and fall back to uploading the CPU image at any time.
    virtual std::shared_ptr<const Texture> capture(const TargetSpec& spec){
        return std::make_shared<const Texture>(snapshot(spec));
    }
    // Exact full-color resolves can export an immutable native generation
    // without an immediate CPU snapshot where supported.
    virtual std::shared_ptr<const Texture> project_samples(const TargetSpec& spec,uint8_t sample){
        return resolve_samples(spec,sample,false);
    }
    virtual std::shared_ptr<const Texture> resolve_samples(const TargetSpec& spec,uint8_t sample,bool depth){
        (void)sample;if(depth)throw std::logic_error("depth resolve unavailable");return capture(spec);
    }
    // Only a backend that owns immutable producer generations may opt in.
    virtual bool scoped_presentation() const noexcept{return false;}
};
struct ReferenceSurface {
    Texture color;
    std::vector<float> depth;
    std::vector<uint8_t> stencil;
    // Optional per-pixel write masks. Low nibble RGBA, bit4 depth,
    // bits8..15 stencil write bits. Used by physical EDRAM backing.
    std::vector<uint16_t> writes;
};
// Exact representative-depth reconstruction using integer pixel-aligned
// rectangles. Bounded complexity; dense/sloped depth returns no plan.
struct NativeDepthSeed {
    std::pair<float,uint8_t> background;
    Frame geometry;
};
std::optional<NativeDepthSeed> make_native_depth_seed(const ReferenceSurface&,uint32_t w,uint32_t h,
    size_t rectangle_limit=4096);
bool prepend_native_depth_seed(Frame&,const NativeDepthSeed&);
void reference_submit(const Frame&,ReferenceSurface&,uint32_t w,uint32_t h,bool preserve,bool track_writes=false,bool metadata_only=false,bool track_color=false,bool compile_fragments=true,unsigned raster_workers=3);
// Bounded native color-only compositor. Unknown/GPU-only sources reject
// rather than synchronously copying a large native backing.
std::shared_ptr<const Texture> compact_color_submit(const Frame&,uint32_t,uint32_t,
    std::optional<uint32_t>,const std::shared_ptr<const Texture>&);
// Bounded exact memoization for expensive programmable draw packets. Cache
// input planes only when consumed, and replay the independently rasterized
// dirty planes, never a guessed color or a prior frame's framebuffer.
class ReferenceDrawCache {
public:
    ReferenceDrawCache();
    ~ReferenceDrawCache();
    ReferenceDrawCache(const ReferenceDrawCache&)=delete;
    ReferenceDrawCache& operator=(const ReferenceDrawCache&)=delete;
    bool submit(const Frame&,const Draw&,ReferenceSurface&,bool track_writes);
    bool replay_full_color(const Frame&,const Draw&,ReferenceSurface&,bool track_writes);
    size_t hits() const noexcept;
    size_t misses() const noexcept;
    size_t bytes() const noexcept;
    void trim() noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
Frame clear_frame(uint32_t rgba);
// Proof for the leading two triangles: can skip preservation of prior color.
bool fully_overwrites_target(const Frame&) noexcept;
bool fully_overwrites_target(const Frame&,uint32_t width,uint32_t height) noexcept;
// Stronger proof for replacing an aliased logical EDRAM mapping.
bool fully_overwrites_planes(const Frame&) noexcept;
// Color-only admission: the GPU need not load/store any depth attachment.
// The original draw list remains authoritative for CPU depth metadata.
bool detach_unconditional_depth(const Frame&) noexcept;
bool native_color_independent(const Frame&,uint32_t width,uint32_t height) noexcept;
bool native_uniform_depth_pass(const Frame&,const Draw&,float old_z) noexcept;
// A bounded shared three-lane worker pool. Callers supply immutable inputs
// and disjoint outputs; completion (including exceptions) before return.
void native_parallel_ranges(size_t count,size_t minimum,const std::function<void(size_t,size_t)>&);
// Stable lane 0..2 allows per-worker private scratch; fallback is lane 0.
void native_parallel_ranges_indexed(size_t count,size_t minimum,const std::function<void(unsigned,size_t,size_t)>&);
// Independent proof that old depth AND stencil cannot affect the result.
bool fully_overwrites_depth_stencil(const Frame&) noexcept;
struct PlaneClear {uint32_t rgba;float depth;uint8_t stencil;};
// Track uniform color/depth/stencil through full-plane writes (including
// separate depth-only clear draws) without copying EDRAM.
std::optional<PlaneClear> uniform_plane_clear(const Frame&,std::optional<PlaneClear> prior={}) noexcept;
// Exact subset of the metadata-only rectangle raster. A certificate
// carries the precise write mask, including previously untouched lanes.
struct UniformDepthWrite {std::pair<float,uint8_t> value;uint16_t mask;};
std::optional<UniformDepthWrite> uniform_metadata_depth(const Frame&,uint32_t,uint32_t,
    std::optional<std::pair<float,uint8_t>>) noexcept;
Frame texture_frame(Texture image);
Frame texture_frame(std::shared_ptr<const Texture> image);
// Presentation-only point blit: never evaluates a guest fragment or changes EDRAM.
// Caller provides a retired display buffer with at least pitch*height pixels.
void scanout_point(const Texture&,uint32_t* dst,uint32_t w,uint32_t h,uint32_t pitch);
void scanout_point_words(const uint32_t* source,uint32_t source_width,uint32_t source_height,uint32_t source_pitch,
                         uint32_t* destination,uint32_t width,uint32_t height,uint32_t pitch);
void scanout_point_swizzled(const uint32_t* source,uint32_t source_width,uint32_t source_height,uint32_t source_pitch,
                            uint32_t* destination,uint32_t width,uint32_t height,uint32_t pitch,uint16_t swizzle);
uint32_t texture_pitch(uint32_t width);
size_t texture_storage(const Texture&);
const Texture& texture_for(const Frame&,uint16_t slot);
Viewport default_viewport(uint32_t width,uint32_t height);
Scissor effective_scissor(const Draw&,uint32_t width,uint32_t height);
void validate_draw(const Draw&);
// Lower exact pixel scissors into homogeneous geometry clipping for native
// GXM; no reliance on tile-granularity scissor or emulator stencil masks.
Frame clip_scissors(const Frame&,uint32_t width,uint32_t height);
void validate(const Frame&);
// A deterministic independently drawn reference; not an Xenos shader emulator.
Frame test_scene(float phase=0);
Frame status_frame(const uint32_t* pixels,uint32_t pitch);
RenderPixels reference_draw(const Frame&,uint32_t w=width,uint32_t h=height);
#ifdef __vita__
class GxmBackend final:public TargetRenderer {
public:
    explicit GxmBackend(void* restore_framebuffer,bool programmable=false,FILE* log=nullptr);
    ~GxmBackend();
    GxmBackend(const GxmBackend&)=delete;
    GxmBackend& operator=(const GxmBackend&)=delete;
    void draw(const Frame&);
    bool gpu_idle()const noexcept override;
    void wait_gpu() override;
    void benchmark_native(FILE*);
    void prepare_native_movie();
    void present_native_movie_color(std::shared_ptr<const Texture> image);
    void present_native_movie(const void*,unsigned,unsigned);
    void present_native_movie_rgba(const void*,unsigned,unsigned);
    void trim_optional_caches() noexcept override;
    void submit(const TargetSpec&,const Frame&,bool preserve) override;
    void discard(const TargetSpec&) override;
    bool edram_transfers()const noexcept override{return programmable_;}
    void restore_edram_target(const TargetSpec&) override;
    void clear_region(const TargetSpec&,Scissor,std::optional<uint32_t>,std::optional<std::pair<float,uint8_t>>) override;
    std::shared_ptr<const Texture> resolve_samples(const TargetSpec&,uint8_t,bool) override;
    std::shared_ptr<const Texture> project_samples(const TargetSpec&,uint8_t) override;
    Texture snapshot(const TargetSpec&) override;
    void clear_depth(const TargetSpec&,float,uint8_t stencil=0) override;
    std::shared_ptr<const Texture> capture(const TargetSpec&) override;
    bool present(std::shared_ptr<const Texture>) override;
    bool present_frame(const Frame&) override;
    void present_target(const TargetSpec&);
    size_t native_resolve_samples() const noexcept;
    bool software_mode() const noexcept;
    bool scoped_presentation() const noexcept override;
    static unsigned configured_preview_factor() noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    void* restore_;
    bool programmable_;
    FILE* log_;
    Impl& ensure();
};
struct GxmSceneStats {size_t frames,submits,resolves,resolve_hits,native_samples,presents;};
GxmSceneStats show_gxm_scene(GxmBackend&);
GxmSceneStats show_gxm_scene(void* restore_framebuffer);
#endif
}
