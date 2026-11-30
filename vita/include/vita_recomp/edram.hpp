#pragma once
#include "xenos_draw.hpp"
#include <bitset>
namespace vita_recomp::render {
// CPU reference renderer and optional programmable compatibility backend.
class ReferenceTargetRenderer final:public TargetRenderer {
public:
    void submit(const TargetSpec&,const Frame&,bool preserve) override;
    Texture snapshot(const TargetSpec&) override;
    void discard(const TargetSpec&) override;
    void clear_depth(const TargetSpec&,float,uint8_t stencil=0) override;
    bool present(std::shared_ptr<const Texture> image) override{
        last_presented_=std::move(image);++presents_;return true;
    }
    const std::shared_ptr<const Texture>& last_presented()const noexcept{return last_presented_;}
    size_t presents()const noexcept{return presents_;}
    size_t submissions()const noexcept{return submissions_;}
private:
    struct Entry {TargetSpec spec;ReferenceSurface surface;};
    std::vector<Entry> targets_;
    size_t submissions_=0,presents_=0;
    std::shared_ptr<const Texture> last_presented_;
};
// Bounded single-sample EDRAM adapter. Persistent target identity, partial
// scene retirement, rectangle resolves to guest-visible tiled texture memory.
class EdramBridge final:public GpuRing::DrawSink {
public:
    explicit EdramBridge(TargetRenderer& backend,bool programmable=false):backend_(backend){targets_.reserve(max_targets);pending_.enable_programmable(programmable);}
    bool draw(const GpuRing&,const GpuRing::DrawPacket&) override;
    bool complete()const noexcept override{return pending_.complete();}
    const char* failure_detail()const noexcept override{return error_.c_str();}
    bool synchronize() override;
    bool present(const GpuRing&,uint32_t,uint32_t,uint32_t) override;
    size_t presents()const noexcept{return presents_;}
    size_t submissions()const noexcept{return submissions_;}
    size_t resolves()const noexcept{return resolves_;}
    size_t target_count()const noexcept{return targets_.size();}
    size_t target_replacements()const noexcept{return replacements_;}
    size_t shader_translations()const noexcept{return pending_.shader_translations();}
    size_t texture_decodes()const noexcept{return pending_.texture_decodes();}
    size_t resolved_texture_hits()const noexcept{return pending_.resolved_texture_hits();}
private:
    struct Entry {TargetSpec spec;bool initialized=false;std::optional<PlaneClear> clear{};};
    TargetRenderer& backend_;
    XenosDrawBridge pending_;
    std::vector<Entry> targets_;
    std::optional<TargetSpec> active_;
    std::string error_;
    size_t submissions_=0,resolves_=0,presents_=0;
    // Keep history even after dropping a mapping. Unrepresented old
    // tiles are not treated as never-written EDRAM on future binds.
    std::bitset<2048> used_tiles_;
    size_t replacements_=0;
    bool tiles_used(const TargetSpec&) const;
    void mark_tiles(const TargetSpec&);
    Entry* find(const TargetSpec&);
    bool resolve(const GpuRing&,const GpuRing::DrawPacket&);
};
// Original multipass PM4 fixture, no title shaders/assets. Produces an
// independently rendered offscreen image, resolves into guest texture memory,
// then samples it in a second render target. Used by host and native GXM.
class EdramFixture {
public:
    explicit EdramFixture(TargetRenderer&);
    void render(float phase,bool clip_composite=false);
    Texture frame(float phase);
    void present();
    Texture frontbuffer()const;
    Texture resolved_texture()const;
    Texture resample_resolve(bool overwrite);
    uint32_t fence_value()const;
    Texture partial_resolve();
    bool reject_overlapping_resolve();
    EdramBridge& bridge(){return bridge_;}
    static constexpr TargetSpec small_target{0,64,128,128,96};
    static constexpr TargetSpec big_target{128,768,960,960,544};
private:
    GuestMemory memory_;
    PhysicalArena physical_;
    GpuRing ring_;
    TargetRenderer& backend_;
    EdramBridge bridge_;
    uint32_t base_=0,virt_=0,wptr_=0,scanout_=0;
    std::vector<uint32_t> commands_;
    void execute();
    void partial_commands(uint32_t dest);
};
}
