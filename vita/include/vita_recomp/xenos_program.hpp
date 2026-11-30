#pragma once
#include "gpu_ring.hpp"
#include <array>
#include <bitset>
#include <memory>
#include <string>
#include <vector>

namespace vita_recomp::render {
using ShaderVec=std::array<float,4>;
using ShaderVaryings=std::array<ShaderVec,16>;
struct ShaderUniforms {
    std::array<ShaderVec,512> values{};
    std::array<uint32_t,8> booleans{};
};
struct ShaderVertex {
    ShaderVec position{};
    ShaderVaryings varying{};
};
struct ShaderResult {
    ShaderVertex vertex{};
    ShaderVec color{};
    bool discarded=false;
    uint8_t position_mask=0,color_mask=0;
};
// A validated, immutable instruction stream. Decoder does not retain
// guest memory pointers and cannot modify guest resources.
struct ShaderProgram {
    struct Op {uint32_t a,b,c;bool fetch;};
    struct Clause {uint16_t first;uint8_t count,condition,kind;bool end;};
    bool vertex=false,requires_vertex_patch=false,may_discard=false;
    uint16_t varying_mask=0;
    // Conservative mask of interpolators possibly read before a guaranteed full overwrite.
    uint16_t input_read_mask=0xffff;
    std::bitset<96> vertex_slots;
    uint32_t texture_mask=0;
    std::vector<Clause> clauses;
    std::vector<Op> ops;
};
std::shared_ptr<const ShaderProgram> decode_program(const GpuRing::Shader&,bool vertex,std::string& error,bool audit_unpatched=false);
ShaderUniforms shader_uniforms(const GpuRing&,bool vertex);
// Shader environments supplied by the draw bridge and CPU rasterizer.
// Callbacks operate on immutable, validated resource backing.
struct ShaderBindings {
    const ShaderUniforms* uniforms=nullptr;
    const void* context=nullptr;
    ShaderVec (*vertex_fetch)(const void*,unsigned,uint32_t,uint32_t,int32_t,uint32_t,uint8_t,int8_t)=nullptr;
    ShaderVec (*texture_fetch)(const void*,unsigned,float,float,int,int,bool,float,float)=nullptr;
};
ShaderResult execute_program(const ShaderProgram&,const ShaderBindings&,uint32_t vertex_index=0,
                            const ShaderVaryings* interpolators=nullptr);
}
