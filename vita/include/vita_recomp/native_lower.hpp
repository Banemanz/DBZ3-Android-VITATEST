#pragma once
#include "render_core.hpp"
namespace vita_recomp::render {
// Lower a proven pixel expression and already evaluated vertex positions
// to existing GXM color/texture/tint shaders. Unknown expressions remain
// programmable. No title-specific shader signatures or guessed outputs.
enum class NativeLower : uint8_t { unsupported, supported, invisible };
struct NativeCapabilities {bool clip_uv=false,alpha_cut=false,clip_alpha_cut=false,float_color=false,affine_texture=false,clip_affine_texture=false;uint8_t texture_combine_mask=0;bool affine_wide=false,clip_affine_wide=false;uint8_t texture_combine_flat_mask=0;uint8_t texture_combine_point_mask=0,texture_combine_point_flat_mask=0;std::array<uint8_t,4> mixed_flat{},mixed_perspective{};};
// A target can retain valid native depth even when a CPU color-only
// operation invalidates the native color. Synchronization is independent.
struct HybridValidity {
    bool depth_valid=false,native_color_valid=true,shadow_color_valid=false;
    void cpu_written(bool color,bool depth) noexcept {
        if(color){native_color_valid=false;shadow_color_valid=true;}
        if(depth)depth_valid=false;
    }
    void native_written(bool depth_seeded) noexcept {
        native_color_valid=true;shadow_color_valid=false;
        if(depth_seeded)depth_valid=true;
    }
};
// Remap immutable texture channels once, retaining exact byte values
// through point and bilinear filtering. Bounded across draw batches.
class NativeTextureViews {
public:
    std::shared_ptr<const Texture> get(const std::shared_ptr<const Texture>&,uint16_t channels);
    std::optional<uint32_t> constant_color(const std::shared_ptr<const Texture>&);
    std::shared_ptr<const Texture> bake_point(const std::shared_ptr<const Texture>&,const FragmentPlan&);
    void trim() noexcept{entries_.clear();uniform_textures_.clear();baked_.clear();bytes_=baked_bytes_=0;}
    size_t count()const noexcept{return entries_.size();}
    size_t bake_count()const noexcept{return baked_.size();}
    size_t bake_hits()const noexcept{return bake_hits_;}
private:
    struct Entry {std::weak_ptr<const Texture> source;uint16_t channels;std::shared_ptr<const Texture> view;};
    std::vector<Entry> entries_;
    struct UniformTexture {std::weak_ptr<const Texture> source;std::optional<uint32_t> color;};
    std::vector<UniformTexture> uniform_textures_;
    struct Baked {std::weak_ptr<const Texture> source;FragmentPlan plan;std::shared_ptr<const Texture> view;};
    std::vector<Baked> baked_;
    size_t baked_bytes_=0,bake_hits_=0;
    size_t bytes_=0;
};
NativeLower lower_native_draw(const Frame& source,const Draw&,Frame& destination,Draw& lowered,
                             NativeCapabilities caps={},NativeTextureViews* views=nullptr);
// Color dependency, distinct from writes to a shadow-owned depth plane.
bool native_reads_depth(const Draw&) noexcept;
bool native_needs_depth(const Draw&) noexcept;
// Replace linear queries by point queries only on a proven texel-center
// lattice in flat projected geometry. Transactional: failure changes nothing.
bool native_point_lattice(const Frame&,Draw&,uint32_t width,uint32_t height) noexcept;
// Explicitly approximate testing mode: only proven full-color, depth-free
// programmable postprocessing may be shaded at a lower resolution.
// Explicit speed tier: omit a full-screen, same-source neighborhood
// effect and forward its immutable input instead. The color effect is
// approximate; coverage, sampler identity and texture geometry are proved.
// Turbo is explicitly lossy: collapse a full-coverage single-source dependent
// screen graph to its source, including sample-driven UVs and color math.
std::shared_ptr<const Texture> postprocess_turbo_source(const Frame&,const Draw&,uint32_t width,uint32_t height);
// Reduce detached fixed color batches, including ordinary UI and cinematic
// blends. Original geometry still drives the full-resolution depth journal.
std::optional<Frame> turbo_color_batch(const Frame&,uint32_t width,uint32_t height,
                                      unsigned factor,uint32_t& reduced_width,uint32_t& reduced_height);
std::shared_ptr<const Texture> postprocess_speed_source(const Frame&,const Draw&,uint32_t width,uint32_t height);
std::optional<Frame> postprocess_preview(const Frame&,const Draw&,uint32_t width,uint32_t height,
                                         unsigned factor,uint32_t& reduced_width,uint32_t& reduced_height);
// Preview-only compact color producer: finite, flat, depth-free fixed
// quads, with a scaled viewport/scissor and unchanged texture coordinates.
// This is intentionally approximate; never admits a real mesh or depth.
std::optional<Frame> fixed_color_preview(const Frame&,uint32_t width,uint32_t height,
                                         unsigned factor,uint32_t& reduced_width,uint32_t& reduced_height);
// Exact whole-plane point copy: return the immutable input or its integer
// expansion instead of allocating/submitting another color generation.
std::shared_ptr<const Texture> native_full_color_copy(const Frame&,uint32_t width,uint32_t height,bool single_sample=false);
bool native_writes_depth(const Draw&) noexcept;
// Combine only contiguous, ordered triangle lists with identical fixed
// state and no depth/stencil observer. Backend certification is separate.
bool native_mergeable_draws(const Draw&,const Draw&) noexcept;
struct NativeDrawRun {size_t draw;uint32_t count;};
std::vector<NativeDrawRun> native_draw_runs(const Frame&,bool enabled);
}
