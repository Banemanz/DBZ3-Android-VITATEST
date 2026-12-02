#pragma once
#include "gpu_ring.hpp"
#include <array>
#include <bitset>
#include <memory>
#include <optional>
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
    // Static operand interpretation is independent of live registers and
    // constants. Vertex shaders and reference fragments repeatedly issue these against
    // thousands of inputs; decode once, preserve predicate/address state at runtime.
    struct DecodedOperand {
        uint8_t raw=0,swizzle=0;
        bool temporary=false,relative=false,absolute=false,negative=false;
    };
    struct DecodedIssue {
        std::array<DecodedOperand,3> sources{};
        uint8_t vop=0,sop=0,vm=0,sm=0,maskv=0,masks=0;
        bool export_value=false;
        bool scalar_live=true;
        uint8_t source_read_mask=7;
    };
    // Decode resource operands once, including full/mini vertex fetch
    // state and signed offsets. These remain independent of dynamic index.
    struct DecodedFetch {
        uint16_t swizzle=0,stride=0;
        int32_t offset=0;
        uint8_t source=0,dest=0,slot=0,format=0,conversion=0,index_lane=0;
        int8_t exponent=0,offset_x2=0,offset_y2=0;
        uint8_t mag=0,min=0,coord_u=0,coord_v=0;
        bool vertex=false,mini=false,rounded=false,predicated=false,condition=false,unnormalized=false;
    };
    bool vertex=false,requires_vertex_patch=false,may_discard=false;
    uint16_t varying_mask=0;
    // Conservative mask of interpolators possibly read before a guaranteed full overwrite.
    uint16_t input_read_mask=0xffff;
    // Registers whose original zero/interpolator contents can be read.
    // Hand-built programs default to the complete initialized bank.
    uint64_t initial_register_mask=UINT64_MAX;
    std::bitset<96> vertex_slots;
    uint32_t texture_mask=0;
    // Conservative dependencies for fragment-plan specialization. Full
    // uniform bank remains the fallback for hand-built or relative programs.
    bool static_uniform_dependencies=false;
    std::bitset<256> fragment_constants;
    std::array<uint32_t,8> fragment_booleans{};

    std::vector<Clause> clauses;
    std::vector<Op> ops;
    std::vector<DecodedIssue> decoded_issues;
    std::vector<DecodedFetch> decoded_fetches;
};
std::shared_ptr<const ShaderProgram> decode_program(const GpuRing::Shader&,bool vertex,std::string& error,bool audit_unpatched=false);
ShaderUniforms shader_uniforms(const GpuRing&,bool vertex);
uint32_t active_texture_mask(const ShaderProgram&,const ShaderUniforms&) noexcept;
// Shader environments supplied by the draw bridge and CPU rasterizer.
// Callbacks operate on immutable, validated resource backing.
struct ShaderBindings {
    const ShaderUniforms* uniforms=nullptr;
    const void* context=nullptr;
    ShaderVec (*vertex_fetch)(const void*,unsigned,uint32_t,uint32_t,int32_t,uint32_t,uint8_t,int8_t)=nullptr;
    ShaderVec (*texture_fetch)(const void*,unsigned,float,float,int,int,bool,float,float)=nullptr;
};
ShaderResult execute_program(const ShaderProgram&,const ShaderBindings&,uint32_t vertex_index=0,
                            const ShaderVaryings* interpolators=nullptr,bool vertex_simd=false);
// Native vertex issue plans specialize the control-flow and constant bank
// once per immutable draw. No executable memory, guest addresses or mutable
// uniform pointers are retained. Unsupported dynamic state returns null.
struct NativeVertexPlan;
std::shared_ptr<const NativeVertexPlan> prepare_native_vertex(const ShaderProgram&,const ShaderUniforms&,bool vertex_simd=false);
// Compile a shader once; draw-time uniform bank/boolean values are operands,
// not part of the executable translation. No vertex output or guest pointer
// is retained, so changing matrices, animation and UI vertices reuse it.
std::shared_ptr<const NativeVertexPlan> prepare_native_vertex_template(const ShaderProgram&,bool vertex_simd=false);
ShaderResult execute_native_vertex(const NativeVertexPlan&,const ShaderBindings&,uint32_t vertex_index);
// Per-draw compiled scalar expression graph. Only values contributing to
// a color export (plus executed texture reads) are evaluated. Uniforms,
// source swizzles, constant/boolean control flow and overwritten ALU
// results are resolved once. No executable memory or JIT required.
struct FragmentPlan {
    enum class Op:uint8_t {literal,input,sample,sample_lane,abs,neg,flush,add,mul,max,min,eq,gt,ge,ne,
                          fract,trunc,floor,select_eq,select_ge,select_gt,sat,sub,exp2,log2,log_clamp,
                          reciprocal,reciprocal_clamp,reciprocal_zero,rsqrt,rsqrt_clamp,rsqrt_zero,sqrt,sin,cos,kill_if,mul_prev_guard};
    struct Node {
        Op op;uint16_t a=0,b=0,c=0;float value=0;
    };
    struct Fetch {
        uint8_t slot,mag,min;bool unnormalized;float ox,oy;
        uint16_t guard=UINT16_MAX; // optional compiled predicate controlling the fetch
    };
    std::vector<Node> nodes;
    std::vector<Fetch> fetches;
    std::array<uint16_t,4> color{};
    // Per-lane export predicates; guaranteed mask is kept separately for native lowering.
    std::array<uint16_t,4> written{};
    uint8_t possible_color_mask=0;
    uint16_t inputs=0;
    uint64_t input_lanes=0;
    uint8_t color_mask=0;
    bool may_discard=false;
    // Scratch is allocated once per draw, and only live slots are written.
    ShaderVec evaluate(const ShaderBindings&,const ShaderVaryings&,std::vector<float>& scratch,bool* discarded=nullptr,uint8_t* exported=nullptr)const;
    // Independent opaque fragments share one node-major DAG dispatch. Each
    // resource callback retains its order within a lane. No kills allowed.
    void evaluate4(const ShaderBindings&,const std::array<ShaderVaryings,4>&,
                   std::vector<ShaderVec>& scratch,std::array<ShaderVec,4>& colors,
                   std::array<uint8_t,4>& exported)const;
    static constexpr unsigned wide_lanes=16;
    void evaluate16(const ShaderBindings&,const std::array<ShaderVaryings,wide_lanes>&,
                    std::vector<ShaderVec>& scratch,std::array<ShaderVec,wide_lanes>& colors,
                    std::array<uint8_t,wide_lanes>& exported)const;
};
// Exact scalar semantics shared by the native compiler constant folder.
float evaluate_fragment_scalar(FragmentPlan::Op,float,float=0,float=0);
// Optional specialization of validated immutable draw inputs. Bounds
// are conservative absolute maxima over the entire primitive.
struct FragmentSpecialization {
    uint64_t constant_mask=0;
    ShaderVaryings constants{};
    ShaderVaryings input_bounds{};
    std::array<std::optional<ShaderVec>,32> solid_samplers{};
};
std::optional<FragmentPlan> prepare_fragment(const ShaderProgram&,const ShaderUniforms&,
                                            const FragmentSpecialization* =nullptr);

}
