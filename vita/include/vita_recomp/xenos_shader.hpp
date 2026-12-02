#pragma once
#include "gpu_ring.hpp"
#include <array>
#include <optional>
namespace vita_recomp::render {
// Verified straight-line native specialization, not a general shader compiler.
struct FetchOp {
    uint32_t slot=0,stride=0,format=0,swizzle=0;
    int32_t offset=0;
    uint8_t conversion=0; // signed, integer, alternate signed fraction
    int8_t exponent=0;
};
struct AttributeOp {
    enum Kind:uint8_t {fetch,constant,add,mul,mad,literal,min,max} kind=fetch;
    uint16_t a=0,b=0,c=0; // prior nodes for arithmetic
    uint8_t index=0,lane=0; // fetch or constant index
};
struct NativeShaderPlan {
    FetchOp position;
    std::vector<FetchOp> attribute_fetches;
    std::vector<AttributeOp> attributes;
    std::array<uint16_t,4> attribute_outputs{};
    std::array<uint16_t,4> position_outputs{};
    bool position_expression=false;
    bool pixel_constant=false;
    bool textured=false,matrix=false,tinted=false;
    uint8_t tint_constant=0;
    uint32_t texture_slot=0;
    std::array<uint8_t,4> matrix_constants{};
    std::array<std::array<uint8_t,4>,4> matrix_components{};
    std::array<uint8_t,4> tint_components{0,1,2,3};
};
// True only if bounded straight-line control flow proves no memory export.
bool shader_no_memory_export(const GpuRing::Shader&);
std::optional<NativeShaderPlan> specialize_shader(const GpuRing::Shader& vertex,const GpuRing::Shader& pixel,bool depth_only=false);
}
