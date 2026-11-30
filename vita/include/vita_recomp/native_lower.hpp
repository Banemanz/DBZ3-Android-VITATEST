#pragma once
#include "render_core.hpp"
namespace vita_recomp::render {
// Lower a proven pixel expression and already evaluated vertex positions
// to existing GXM color/texture/tint shaders. Unknown expressions remain
// programmable. No title-specific shader signatures or guessed outputs.
enum class NativeLower : uint8_t { unsupported, supported, invisible };
struct NativeCapabilities {bool clip_uv=false,alpha_cut=false,clip_alpha_cut=false,float_color=false,affine_texture=false,clip_affine_texture=false;};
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
    std::shared_ptr<const Texture> bake_point(const std::shared_ptr<const Texture>&,const FragmentPlan&);
    size_t count()const noexcept{return entries_.size();}
    size_t bake_count()const noexcept{return baked_.size();}
    size_t bake_hits()const noexcept{return bake_hits_;}
private:
    struct Entry {std::weak_ptr<const Texture> source;uint16_t channels;std::shared_ptr<const Texture> view;};
    std::vector<Entry> entries_;
    struct Baked {std::weak_ptr<const Texture> source;FragmentPlan plan;std::shared_ptr<const Texture> view;};
    std::vector<Baked> baked_;
    size_t baked_bytes_=0,bake_hits_=0;
    size_t bytes_=0;
};
NativeLower lower_native_draw(const Frame& source,const Draw&,Frame& destination,Draw& lowered,
                             NativeCapabilities caps={},NativeTextureViews* views=nullptr);
bool native_needs_depth(const Draw&) noexcept;
bool native_writes_depth(const Draw&) noexcept;
}
