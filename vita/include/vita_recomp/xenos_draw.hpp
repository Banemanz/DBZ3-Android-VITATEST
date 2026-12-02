#pragma once
#include "xenos_shader.hpp"
#include "xenos_fetch.hpp"
#include "native_vertex_cache.hpp"
namespace vita_recomp::render {
// Window and screen scissor intersection; screen reset to 8192 is
// a clipping bound, not the dimensions of the allocated render target.
Scissor xenos_scissor(const GpuRing&,uint32_t width,uint32_t height);
// Lower each VTE component independently; preserve homogeneous W for
// perspective interpolation. With guest clipping disabled, only host
// framebuffer bounds clip XY; depth is clamped after interpolation.
struct XenosViewport {
    Viewport guest;
    uint32_t control;
    bool clip_disabled,dx_depth;
    ShaderVec lower(ShaderVec position,uint32_t width,uint32_t height) const;
    Viewport raster(uint32_t width,uint32_t height) const;
};
XenosViewport xenos_viewport(const GpuRing&);

// External framebuffer binding, explicitly opened/retired by the caller.
// Native draw specialization refuses any incompatible shader/state.
class XenosDrawBridge final:public GpuRing::DrawSink{
public:
    void begin(uint32_t clear=0xff16101a,uint32_t w=width,uint32_t h=height,bool seed=true);
    bool draw(const GpuRing&,const GpuRing::DrawPacket&) override;
    void enable_programmable(bool enabled=true){programmable_=enabled;}
    void enable_native_vertex(bool enabled=true){native_vertex_enabled_=enabled;}
    Frame finish();
    bool needs_retire()const noexcept{return needs_retire_;}
    bool can_replace_target() const noexcept{return fully_overwrites_planes(frame_);}
    void cancel() noexcept{frame_={};frame_bytes_=program_bytes_=0;recording_=false;}
    void retire() noexcept {in_flight_=false;}
    // Retain shader translations and hot pooled texture data under ordinary
    // pressure. Fail-safe full eviction remains available before decode.
    void trim_optional_caches() noexcept;
    size_t cached_texture_count() const noexcept{return textures_.size();}
    size_t texture_evictions() const noexcept{return texture_evictions_;}
    size_t cached_texture_bytes() const noexcept{return texture_bytes_;}
    size_t texture_protected_hits()const noexcept{return protected_hits_;}
    size_t canonical_texture_hits()const noexcept{return canonical_hits_;}
    size_t canonical_texture_bytes_saved()const noexcept{return canonical_saved_;}
    bool complete()const noexcept override{return !in_flight_&&frame_.draws.empty();}
    const char* failure_detail()const noexcept override{return error_.c_str();}
    const NativeVertexCache& vertex_cache_stats()const noexcept{return vertex_cache_;}
    size_t native_vertex_draws()const noexcept{return native_vertex_draws_;}
    size_t native_vertex_count()const noexcept{return native_vertex_count_;}
    size_t native_vertex_fallbacks()const noexcept{return native_vertex_fallbacks_;}
    size_t shader_translations()const noexcept{return translations_;}
    size_t texture_decodes()const noexcept{return decodes_;}
    size_t resolved_texture_hits()const noexcept{return resolve_hits_;}
    size_t projected_view_hits()const noexcept{return projected_views_;}
    size_t projected_view_copies()const noexcept{return projected_view_copies_;}
    size_t projected_view_identity()const noexcept{return projected_view_identity_;}
    size_t null_texture_bindings()const noexcept{return null_bindings_;}
    void texture_log(FILE* f) noexcept {texture_log_=f;}
    // Register exact guest bytes after a full-surface resolve (including compensating RB swizzle).
    // Reuse the identity-captured target for scanout if exact guest bytes
    // and the descriptor still match; otherwise perform the ordinary decode.
    std::shared_ptr<const Texture> scanout(const GpuRing& r,const TextureFetch& f){return cached_texture(r,f);}
    bool unchanged_resolve(const TextureFetch&,const uint8_t*,uint32_t,const Texture&) const;
    void remember_resolve(const TextureFetch&,const uint8_t*,uint32_t,std::shared_ptr<const Texture>);
private:
    struct TextureCache {TextureFetch desc;RenderBuffer<uint8_t> bytes;std::shared_ptr<const Texture> texture;bool resolved=false;bool canonical=false;bool hot=false;uint64_t admission_stamp=0;};
    struct ProgramCache {GpuRing::Shader code;bool vertex;std::shared_ptr<const ShaderProgram> program;std::string error;std::array<std::shared_ptr<const NativeVertexPlan>,2> templates{};std::array<bool,2> attempted{};};
    std::vector<ProgramCache> programs_;
    NativeVertexCache vertex_cache_;
    size_t native_vertex_draws_=0,native_vertex_count_=0,native_vertex_fallbacks_=0;
    std::shared_ptr<const ShaderProgram> cached_program(const GpuRing::Shader&,bool vertex);
    std::shared_ptr<const NativeVertexPlan> native_template(const std::shared_ptr<const ShaderProgram>&,bool simd);
    bool draw_programmable(const GpuRing&,const GpuRing::DrawPacket&);
    bool programmable_=false,native_vertex_enabled_=true;
    size_t program_bytes_=0;
    Frame frame_;
    std::string error_;
    bool recording_=false,in_flight_=false,needs_retire_=false;
    uint32_t width_=width,height_=height;
    struct PlanCache {GpuRing::Shader vs,ps;std::optional<NativeShaderPlan> plan;bool depth_only;};
    std::vector<PlanCache> plans_;
    const std::optional<NativeShaderPlan>& cached_plan(const GpuRing::Shader&,const GpuRing::Shader&,bool depth_only);
    std::vector<TextureCache> textures_;
    // Admission history stores no pixel data and owns no allocation.
    // A sampled stamp can influence eviction but never authorize a hit.
    struct TextureGhost {TextureFetch desc{};uint64_t stamp=0;bool valid=false;};
    std::array<TextureGhost,128> texture_ghosts_{};
    size_t texture_ghost_next_=0;
    size_t canonical_hits_=0,canonical_saved_=0,protected_hits_=0;
    void touch_texture(size_t index);
    void evict_for(size_t bytes,size_t budget);
    size_t texture_bytes_=0,texture_evictions_=0,frame_bytes_=0,translations_=0,decodes_=0,resolve_hits_=0,null_bindings_=0;
    // Two bounded alternate views: keep a derived texture stable without
    // retaining unbounded old native generations.
    struct ProjectionView {std::weak_ptr<const Texture> source;uint16_t swizzle;std::shared_ptr<const Texture> image;};
    std::vector<ProjectionView> projection_views_;
    size_t projected_views_=0,projected_view_copies_=0,projected_view_identity_=0;
    FILE* texture_log_=nullptr;
    uint32_t reported_null_=0;
    void cache_texture(const TextureFetch&,const uint8_t*,uint32_t,std::shared_ptr<const Texture>,bool resolved);
    std::shared_ptr<const Texture> cached_texture(const GpuRing&,const TextureFetch&);
};
// Original command stream and shader microcode fixture. No title data.
class Pm4Fixture{
public:
    Pm4Fixture();
    Frame frame(float phase,bool arithmetic=false);
    void retire(){bridge_.retire();}
    size_t shader_translations()const{return bridge_.shader_translations();}
    size_t texture_decodes()const{return bridge_.texture_decodes();}
private:
    GuestMemory memory_;
    PhysicalArena physical_;
    GpuRing ring_;
    XenosDrawBridge bridge_;
    bool arithmetic_=false;
    uint32_t base_=0,virt_=0,wptr_=0;
    std::vector<uint32_t> commands_;
};
}
