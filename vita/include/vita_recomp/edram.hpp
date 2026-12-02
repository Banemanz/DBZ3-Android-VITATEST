#pragma once
#include "xenos_draw.hpp"
#include <bitset>
namespace vita_recomp::render {
// Canonical 32bpp physical EDRAM words, independent of host surfaces.
// Sample order: 0=(0,0),1=(0,1),2=(1,0),3=(1,1).
// RGBA8 resolve writeback, exact Xenos swizzle and guest byte order.
void pack_resolve_rgba8(uint8_t* out,size_t span,const Texture&,uint32_t tiled_pitch,Scissor rect,unsigned endian,bool rb_swap);
size_t edram_sample_address(const TargetSpec&,bool depth,uint32_t x,uint32_t y,unsigned sample=0);
class EdramBacking {
public:
    static constexpr size_t tile_words=80*16,tile_count=2048;
    uint32_t read(size_t address,uint32_t initial)const;
    bool has_tiles(size_t first,size_t count)const noexcept;
    void write(size_t address,uint32_t value,uint32_t mask,uint32_t initial);
    void fill_run(size_t address,size_t count,uint32_t value,uint32_t mask=0xffffffffu,uint32_t initial=0);
    // Conservative proof over every physical word, including pitch
    // padding. A dense/mixed tile falls back to ordinary lane reads.
    std::optional<uint32_t> uniform_tiles(size_t first,size_t count,uint32_t initial)const noexcept;
    // A complete color plane can remain an immutable resource rather than
    // expand into 1280-word physical tiles. Padding is never overwritten.
    static constexpr size_t projection_budget=8*1024*1024;
    bool publish_color(const TargetSpec&,std::shared_ptr<const Texture>,std::vector<uint8_t> masks={});
    std::shared_ptr<const Texture> prepare_color(const TargetSpec&,bool* all_samples=nullptr);
    void materialize_range(size_t first,size_t count);
    size_t projected_count()const noexcept{return projections_.size();}
    size_t projected_bytes()const noexcept{return projected_bytes_;}
    size_t projection_hits()const noexcept{return projection_hits_;}
    size_t projection_grid_hits()const noexcept{return projection_grid_hits_;}
    size_t projection_materializations()const noexcept{return projection_materializations_;}
    size_t projection_replacements()const noexcept{return projection_replacements_;}
    size_t projection_tiles_retired()const noexcept{return projection_tiles_retired_;}
    size_t projection_tiles_materialized()const noexcept{return projection_tiles_materialized_;}
    size_t bytes()const noexcept{return sizeof(tiles_)+dense_count_*sizeof(Dense)+projected_bytes_;}
    size_t solid_tiles()const noexcept{return solid_count_;}
    size_t dense_tiles()const noexcept{return dense_count_;}
private:
    friend class ReferenceTargetRenderer;
    uint32_t read_unprojected(size_t,uint32_t)const noexcept;
    void write_unprojected(size_t,uint32_t,uint32_t,uint32_t);
    struct Dense {std::array<uint32_t,tile_words> words{};std::bitset<tile_words> valid;};
    struct Tile {std::unique_ptr<Dense> dense;uint32_t word=0;bool solid=false;};
    std::array<Tile,tile_count> tiles_{};
    size_t dense_count_=0,solid_count_=0;
    Dense& materialize(Tile&);
    struct Projection {
        TargetSpec spec;std::shared_ptr<const Texture> image;size_t charge;
        std::bitset<tile_count> live;
        std::vector<uint8_t> masks; // empty = complete physical plane
    };
    std::vector<Projection> projections_;
    size_t projected_bytes_=0,projection_hits_=0,projection_grid_hits_=0,projection_materializations_=0,projection_replacements_=0;
    size_t projection_tiles_retired_=0,projection_tiles_materialized_=0;
    void retire_tile(size_t tile);
    void materialize_tile(size_t projection,size_t tile);
    void erase_empty_projections() noexcept;
    void materialize_projection(size_t);
    void write_run(size_t,const uint32_t*,size_t);
    void drop_covered_tiles(const TargetSpec&) noexcept;

};

// CPU reference renderer and optional programmable compatibility backend.
class ReferenceTargetRenderer final:public TargetRenderer {
public:
    explicit ReferenceTargetRenderer(bool tile_backing=false):backing_(tile_backing?std::make_unique<EdramBacking>():nullptr){}
    bool edram_transfers()const noexcept override{return bool(backing_);}
    void trim_optional_caches() noexcept override{replay_cache_.trim();for(auto& e:targets_)e.depth_image.reset();spare_surface_.reset();}
    void restore_edram_target(const TargetSpec&) override;
    void clear_region(const TargetSpec&,Scissor,std::optional<uint32_t>,std::optional<std::pair<float,uint8_t>>) override;
    std::shared_ptr<const Texture> resolve_samples(const TargetSpec&,uint8_t,bool) override;
    // Hybrid renderer: native color is authoritative until a CPU transition.
    void prepare_native(const TargetSpec&,bool preserve);
    void adopt_native_color(const TargetSpec&,Texture);
    void adopt_full_color_lease(const TargetSpec&,std::shared_ptr<const Texture>);
    bool can_archive_native_color(const TargetSpec&);
    bool discard_native_color(const TargetSpec&,std::shared_ptr<const Texture>);
    size_t backing_projections()const noexcept{return backing_?backing_->projected_count():0;}
    size_t backing_projected_bytes()const noexcept{return backing_?backing_->projected_bytes():0;}
    size_t backing_projection_grid_hits()const noexcept{return backing_?backing_->projection_grid_hits():0;}
    size_t backing_projection_hits()const noexcept{return backing_?backing_->projection_hits():0;}
    size_t backing_projection_materializations()const noexcept{return backing_?backing_->projection_materializations():0;}
    size_t backing_projection_replacements()const noexcept{return backing_?backing_->projection_replacements():0;}
    size_t backing_projection_tiles_retired()const noexcept{return backing_?backing_->projection_tiles_retired():0;}
    size_t backing_projection_tiles_materialized()const noexcept{return backing_?backing_->projection_tiles_materialized():0;}
    size_t backing_color_restores()const noexcept{return color_restores_;}
    size_t backing_depth_restores()const noexcept{return depth_restores_;}
    // Full-coverage native shader wrote every sample lane; color readback
    // remains deferred until an actual CPU consumer requests it.
    void mark_full_native_color(const TargetSpec&);
    std::optional<std::pair<float,uint8_t>> uniform_depth(const TargetSpec&);
    std::optional<NativeDepthSeed> native_depth_seed(const TargetSpec&);
    std::optional<uint32_t> uniform_color(const TargetSpec&) const;
    std::shared_ptr<const Texture> capture(const TargetSpec&) override;
    void update_metadata(const TargetSpec&,const Frame&);
    // Defer reference coverage until a CPU/physical consumer actually needs
    // depth or unwritten MSAA lanes. Full-plane clears can retire it for free.
    void defer_metadata(const TargetSpec&,const Frame&);
    // A pure depth/stencil operation may remain entirely in the logical
    // plane: no GPU scene, color handoff, or deferred pixel raster.
    bool try_uniform_depth_only(const TargetSpec&,const Frame&);
    bool try_defer_depth_only(const TargetSpec&,const Frame&);
    size_t backing_solid_tiles()const noexcept{return backing_?backing_->solid_tiles():0;}
    size_t backing_dense_tiles()const noexcept{return backing_?backing_->dense_tiles():0;}
    size_t deferred_metadata_count() const noexcept;
    size_t uniform_depth_fast() const noexcept{return uniform_depth_fast_;}
    size_t uniform_depth_resolves() const noexcept{return uniform_depth_resolves_;}
    size_t metadata_replayed() const noexcept{return metadata_replayed_;}
    size_t metadata_dropped() const noexcept{return metadata_dropped_;}
    size_t replay_hits() const noexcept{return replay_cache_.hits();}
    size_t replay_misses() const noexcept{return replay_cache_.misses();}
    size_t replay_bytes() const noexcept{return replay_cache_.bytes();}
    bool replay_full_color(const TargetSpec&,const Frame&);
    bool all_color_samples_written(const TargetSpec&) const;
    size_t backing_bytes()const noexcept{return backing_?backing_->bytes():0;}
    void submit(const TargetSpec&,const Frame&,bool preserve) override;
    Texture snapshot(const TargetSpec&) override;
    void discard(const TargetSpec&) override;
    void clear_depth(const TargetSpec&,float,uint8_t stencil=0) override;
    bool present(std::shared_ptr<const Texture> image) override{
        last_presented_=std::move(image);++presents_;return true;
    }
    bool present_frame(const Frame& frame) override{
        ReferenceSurface surface;
        reference_submit(frame,surface,width,height,false);
        return present(std::make_shared<const Texture>(std::move(surface.color)));
    }
    const std::shared_ptr<const Texture>& last_presented()const noexcept{return last_presented_;}
    size_t presents()const noexcept{return presents_;}
    size_t submissions()const noexcept{return submissions_;}
private:
    struct Entry {
        TargetSpec spec;ReferenceSurface surface;
        std::vector<Frame> pending;size_t pending_bytes=0;
        bool full_color=false;
        std::optional<uint32_t> uniform_color{};
        std::weak_ptr<const Texture> uniform_image{};
        std::optional<std::pair<float,uint8_t>> uniform_depth{{1.f,0}};
        bool depth_known=true,depth_all_samples=true,depth_mask_full=false;
        uint16_t depth_uniform_mask=0;
        std::shared_ptr<const Texture> depth_image{};
        // Restored exact-layout physical color may be sampled directly.
        // The dense reference color array is only a placeholder until CPU observation.
        std::shared_ptr<const Texture> color_seed{};
        bool color_seed_all_samples=true;
        bool color_backing_pending=false,depth_backing_pending=false;
    };
    std::vector<Entry> targets_;
    std::optional<ReferenceSurface> spare_surface_;
    ReferenceDrawCache replay_cache_;
    void raster(const Frame&,Entry&,bool preserve);
    std::unique_ptr<EdramBacking> backing_;
    Entry& open_target(const TargetSpec&);
    void archive(Entry&,bool color_projected=false);
    void materialize_color(Entry&);
    void materialize_depth(Entry&);
    size_t color_restores_=0,depth_restores_=0;
    void flush_metadata(Entry&);
    void drop_metadata(Entry&);
    void invalidate_depth(Entry&);
    void uniform_depth_write(Entry&,std::pair<float,uint8_t>,uint16_t);
    size_t uniform_depth_fast_=0,uniform_depth_resolves_=0;
    size_t metadata_replayed_=0,metadata_dropped_=0;
    size_t submissions_=0,presents_=0;
    std::shared_ptr<const Texture> last_presented_;
};
// Bounded single-sample EDRAM adapter. Persistent target identity, partial
// scene retirement, rectangle resolves to guest-visible tiled texture memory.
class EdramBridge final:public GpuRing::DrawSink {
public:
    explicit EdramBridge(TargetRenderer& backend,bool programmable=false,FILE* log=nullptr):backend_(backend),log_(log){targets_.reserve(max_targets);pending_.enable_programmable(programmable);pending_.texture_log(log);}
    bool draw(const GpuRing&,const GpuRing::DrawPacket&) override;
    bool complete()const noexcept override{return pending_.complete()&&backend_.gpu_idle();}
    const char* failure_detail()const noexcept override{return error_.c_str();}
    bool synchronize() override;
    bool address_free_event(uint32_t) override;
    bool prepare_present() override;
    bool coherence_event() override;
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
    struct Entry {TargetSpec spec;bool initialized=false;std::optional<PlaneClear> clear{};uint64_t age=0;};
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
    uint64_t age_=0;
    FILE* log_=nullptr;
    uint64_t draw_us_=0,submit_us_=0,resolve_us_=0,present_us_=0;
    unsigned timed_frames_=0,sync_calls_=0;
    size_t last_diag_decodes_=0,last_diag_resolve_hits_=0,last_diag_submissions_=0;
    size_t address_free_events_=0,address_free_pending_=0;
    size_t scoped_swaps_=0,scoped_swaps_pending_=0,scoped_coherence_=0,scoped_coherence_pending_=0;
    unsigned resolve_trace_frame_=~0u;
    std::array<unsigned,2> black_scanout_{},scanout_count_{};
    uint64_t wait_us_=0,last_present_us_=0,wall_us_=0;
    Entry* bind_transfer(const TargetSpec&,bool restore);
    bool tiles_used(const TargetSpec&) const;
    void mark_tiles(const TargetSpec&);
    Entry* find(const TargetSpec&);
    void trim_optional_caches() noexcept;
    void allocation_log(const char* stage) const noexcept;
    bool submit_pending();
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
