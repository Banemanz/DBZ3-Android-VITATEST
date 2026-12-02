#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace vita_recomp::render {
// At most two extra fixed streams (the first uses the existing serial
// buffer), each with a bounded USER memory footprint. Pure policy shared
// with the independent synthetic fixture; a real GXM gate is still needed.
constexpr uint32_t fixed_flight_budget=1024*1024;
struct FixedFlightSizes {uint32_t vertex,index;};
inline std::optional<FixedFlightSizes> fixed_flight_sizes(size_t vertices,size_t indices,size_t stride) noexcept{
    if(!stride||stride>fixed_flight_budget||vertices>65535||indices>196608)return {};
    const uint64_t v=((uint64_t(vertices)+4)*stride+4095)&~uint64_t(4095);
    const uint64_t i=((uint64_t(indices)+6)*2+4095)&~uint64_t(4095);
    if(v+i>fixed_flight_budget)return {};
    return FixedFlightSizes{uint32_t(v),uint32_t(i)};
}
inline bool fixed_flight_rebuild(FixedFlightSizes wanted,uint32_t old_vertex,uint32_t old_index) noexcept{
    return uint64_t(std::max(wanted.vertex,old_vertex))+std::max(wanted.index,old_index)>fixed_flight_budget;
}
inline bool fixed_flight_admit(bool enabled,bool preserve_enabled,bool defer,bool preserve,
                               bool reset_depth,bool cpu_seed,bool dense_seed,bool legacy) noexcept{
    return enabled&&defer&&!cpu_seed&&!dense_seed&&!legacy&&(!preserve||(preserve_enabled&&!reset_depth));
}
}
