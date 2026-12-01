#pragma once
#include "render_core.hpp"
#include <string>
#include <list>
namespace vita_recomp::render {
// Independent texture queries + native scalar ALU. The initial bounded
// execution tier only accepts full-color, depth-independent
// full-target draws, so a rejected native attempt can be overwritten
// exactly by the reference path without corrupting other state.
constexpr unsigned native_graph_max_reads=16;
constexpr unsigned native_graph_max_varying_pairs=9;
struct NativeGraphVertex {
    ShaderVec position{};
    std::array<float,2*native_graph_max_varying_pairs> uv{};
};
struct NativeGraphRead {
    std::shared_ptr<const Texture> texture;
    Filter filter=Filter::point;
    Address u=Address::clamp,v=Address::clamp;
    uint16_t shader_swizzle=0x688;
    std::shared_ptr<const Texture> source{};
    const std::shared_ptr<const Texture>& binding()const noexcept{return source?source:texture;}
};
struct NativeGraphPacket {
    std::vector<uint8_t> vs,ps;
    std::vector<float> constants;
    std::vector<NativeGraphRead> reads;
    std::array<NativeGraphVertex,6> vertices{};
    Viewport viewport{};
    uint32_t width=0,height=0;
    unsigned temp_pairs=0,uniform_reads=0,varying_pairs=0,dependent_reads=0;
    bool perspective=false,packed_temps=true;
};
// Build portable GXP, never executable CPU memory. Rejection is transactional.
std::optional<NativeGraphPacket> compile_native_graph(const Frame&,const Draw&,
    uint32_t width,uint32_t height,std::string* reason=nullptr,bool fold_views=true,bool packed_temps=true);
std::optional<NativeGraphPacket> compile_native_graph_plan(const Frame&,const Draw&,
    const FragmentPlan&,uint32_t width,uint32_t height,std::string* reason=nullptr,bool fold_views=true,bool packed_temps=true);
// Material records retain no texture generations. Exact structural inputs
// (including float bit patterns) select a compiled template; each dispatch
// rebinds the current immutable resources. Uniform texture reads are excluded.
class NativeGraphCache {
public:
    struct Stats {uint64_t hits=0,misses=0,stores=0,evictions=0,bypasses=0;};
    std::optional<NativeGraphPacket> compile(const Frame&,const Draw&,uint32_t,uint32_t,std::string* reason=nullptr,bool fold_views=true,bool packed_temps=true);
    const Stats& stats()const noexcept{return stats_;}
private:
    struct Entry {
        std::shared_ptr<const ShaderProgram> shader;
        std::vector<uint32_t> key;
        NativeGraphPacket packet;
        std::array<uint8_t,native_graph_max_reads> slots{};
    };
    static constexpr size_t capacity=32;
    std::list<Entry> entries_;
    std::vector<uint32_t> scratch_;
    Stats stats_{};
};
// Exact existing reference sampler, used only for proven draw-uniform queries.
ShaderVec native_graph_uniform_sample(const ProgrammableDraw&,const FragmentPlan::Fetch&,float,float);
// Reference oracle samples the *original* shader and bindings at covered
// target pixel centers, not the native compiler's transformed graph.
struct NativeGraphOracle {uint32_t x,y,rgba;};
std::vector<NativeGraphOracle> native_graph_oracle(const Frame&,const Draw&,uint32_t w,uint32_t h);
// A flat real oracle is not sufficient to certify a native program.
// Rebind deterministic diverse images of identical dimensions, recompile
// and accept only the identical emitted binary/constant/geometry profile.
struct NativeGraphChallenge {NativeGraphPacket packet;std::vector<NativeGraphOracle> oracle;};
std::optional<NativeGraphChallenge> native_graph_challenge(const Frame&,const Draw&,
    const NativeGraphPacket&,unsigned variant=0);
}
