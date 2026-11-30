#pragma once
#include "gpu_ring.hpp"
#include <array>
#include <optional>
namespace vita_recomp::render {
// Verified straight-line native specialization, not a general shader compiler.
struct FetchOp {
    uint32_t slot=0,stride=0,format=0,swizzle=0;
    int32_t offset=0;
};
struct NativeShaderPlan {
    FetchOp position,varying;
    bool textured=false,matrix=false,tinted=false;
    uint8_t tint_constant=0;
    uint32_t texture_slot=0;
    std::array<uint8_t,4> matrix_constants{};
};
std::optional<NativeShaderPlan> specialize_shader(const GpuRing::Shader& vertex,const GpuRing::Shader& pixel);
}
