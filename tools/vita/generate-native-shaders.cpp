// Build-time generic GXP profiles; no guest code or game-specific shaders.
// Uses oracle-checked open-shacccg Machine IR emitters at the pinned revision.
#include "backend/shader_profiles.hpp"
#include "backend/machine_ir.hpp"
#include "gxp/gxp_writer.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
using namespace vsc::backend;
static void emit(std::ostream& out,const char* name,const IrCompileResult& r){
    if(r.gxp.size()<156||r.gxp[0]!='G'||r.gxp[1]!='X'||r.gxp[2]!='P')
        throw std::runtime_error("invalid GXP profile");
    out<<"alignas(16) inline constexpr unsigned char "<<name<<"[]={";
    for(size_t i=0;i<r.gxp.size();++i){if(i%16==0)out<<"\n";out<<unsigned(r.gxp[i])<<",";}
    out<<"\n};\n";
}
// Texture affine expression, generic sampler and two float4 uniforms.
static bool affine_fragment(IrCompileResult& result){
    namespace u=vsc::usse;namespace g=vsc::gxp;
    ProgramBuilder p;
    if(!p.instruction(u::PhaseSemantic{u::PhaseMode::Main})||!p.nop())return false;
    for(unsigned pair=0;pair<2;++pair){
        u::V32NmadSemantic op{};
        op.op=u::VectorOp::Mul;op.dst={u::RegisterBank::PrimaryAttribute,uint8_t(pair)};
        op.src1={u::RegisterBank::SecondaryAttribute,uint8_t(pair)};op.src2=op.dst;
        op.dest_mask=3;
        op.src1_swizzle={{u::SwizzleChannel::X,u::SwizzleChannel::Y,u::SwizzleChannel::Zero,u::SwizzleChannel::Zero}};
        if(!p.instruction(op))return false;
        op.op=u::VectorOp::Add;op.src1.num=uint8_t(pair+2);
        if(!p.instruction(op))return false;
    }
    u::VpckSemantic output{};output.dst={u::RegisterBank::PrimaryAttribute,0};
    output.src1=output.dst;output.src2={u::RegisterBank::PrimaryAttribute,1};
    output.src_format=u::PackFormat::F32;output.dst_format=u::PackFormat::F16;
    output.dest_mask=15;output.no_schedule=false;output.end=false;
    if(!p.instruction(output))return false;
    const uint8_t interface_block[32]={0,0,0,0,0,0,0,0,0,0,1,4,1,0,1,0,4,0,0,0,0,0xf9,0,0,0,0,0,0,0xc0,0,0,0};
    const uint8_t extension[8]={0x30};
    const uint16_t query[16]={0x0301};
    const g::ParameterContainerDesc containers[]={{14,0,0,8}};
    const g::ParameterDesc parameters[]={{"affineScale",1,0,4,14,0,0,1,0},{"affineBias",1,0,4,14,0,0,1,4},{"affineTexture",2,0,4,0,1,0,1,0}};
    g::ProgramImage image{};
    image.type=g::ProgramType::Fragment;image.minor_version=5;image.sdk_version=0x0300;
    image.program_flags=0x00180801;image.buffer_flags=0x10000000;image.texunit_flags[0]=1;
    image.primary_register_count=4;image.secondary_register_count=8;image.primary_phase_count=1;
    image.default_uniform_buffer_count=8;image.compiler_version_raw=0x00033a90;
    image.interface_block=interface_block;image.interface_block_size=sizeof(interface_block);
    image.fragment_interface_extension=extension;image.fragment_interface_extension_size=sizeof(extension);
    image.sampler_query_info=query;image.sampler_query_info_count=16;
    image.primary_instructions=p.words().data();image.primary_instruction_count=p.words().size();
    image.containers=containers;image.container_count=1;image.parameters=parameters;image.parameter_count=3;
    result.gxp.resize(g::required_size(image));
    return !result.gxp.empty()&&g::write_program(image,result.gxp.data(),result.gxp.size());
}
// Two independently interpolated float2 coordinates packed into one
// float4 stream. POSITION occupies O0/O1, TEXCOORD0 and 1 occupy O2/O3.
// Fragment inputs use nondependent texture fetch descriptors, as in
// open-shacccg's two-texture combine profile.
static bool dual_vertex(IrCompileResult& result,const char* uv_name="dualUV"){
    namespace u=vsc::usse;namespace g=vsc::gxp;
    MachineProgram primary;
    if(!primary.emit<MachineOpcode::Phase>()||
       !primary.emit_config<MachineOpcode::Move>(static_cast<uint8_t>(u::DataType::F32),
           machine_move_config(3,4,3,true,false),
           primary.physical(machine_vertex_output(0),MachineType::F32),
           primary.physical(machine_primary(0),MachineType::F32))||
       !primary.emit<MachineOpcode::Emit>())return false;
    MachineCompileResult code;
    if(!compile_machine_program(primary,code))return false;
    const uint8_t interface_block[32]={0xff,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
        0,0x10,0,0x08,0x09,0,0,0,0,0,0,0,0,0,0,0};
    const g::ParameterDesc parameters[]={{"clipPosition",0,0,4,0,11,0,1,0},{uv_name,0,0,4,0,14,0,1,4}};
    g::ProgramImage image{};image.type=g::ProgramType::Vertex;image.sdk_version=0x0165;
    image.program_flags=0x00090000;image.primary_register_count=8;image.primary_phase_count=1;
    image.compiler_version_raw=0x0002df30;image.vertex_primary_padding_word=true;
    image.interface_block=interface_block;image.interface_block_size=sizeof(interface_block);
    image.primary_instructions=code.words.data();image.primary_instruction_count=code.words.size();
    image.parameters=parameters;image.parameter_count=2;
    result.gxp.resize(g::required_size(image));
    return !result.gxp.empty()&&g::write_program(image,result.gxp.data(),result.gxp.size());
}
static bool dual_fragment(vsc::usse::VectorOp operation,IrCompileResult& result){
    namespace u=vsc::usse;namespace g=vsc::gxp;
    ProgramBuilder p;
    if(!p.instruction(u::PhaseSemantic{u::PhaseMode::Main})||!p.nop())return false;
    for(unsigned pair=0;pair<2;++pair){
        u::V32NmadSemantic op{};op.op=operation;
        op.dst={u::RegisterBank::PrimaryAttribute,uint8_t(pair)};
        op.src1=op.dst;op.src2={u::RegisterBank::PrimaryAttribute,uint8_t(pair+2)};
        op.dest_mask=3;
        op.src1_swizzle={{u::SwizzleChannel::X,u::SwizzleChannel::Y,u::SwizzleChannel::Zero,u::SwizzleChannel::Zero}};
        if(!p.instruction(op))return false;
    }
    u::VpckSemantic output{};output.dst={u::RegisterBank::PrimaryAttribute,0};
    output.src1=output.dst;output.src2={u::RegisterBank::PrimaryAttribute,1};
    output.src_format=u::PackFormat::F32;output.dst_format=u::PackFormat::F16;
    output.dest_mask=15;output.no_schedule=false;output.end=false;
    if(!p.instruction(output))return false;
    const uint8_t interface_block[32]={0,0,0,0,0,0,0,0,0,0,1,4,2,0,2,0,
        4,0,0,0,0,0xf9,0,0,0,0,0,0,0xc0,0,0,0};
    const uint8_t additional_input[16]={0x30,0,0,0,1,0xf9,0,0,1,0,0,0,0xc0,0,0,0};
    const uint8_t extension[8]={0x30};
    const uint16_t query[16]={0x0301,0x0301};
    const g::ParameterDesc parameters[]={{"dualTexture0",2,0,4,0,1,0,1,0},{"dualTexture1",2,0,4,0,1,0,1,1}};
    g::ProgramImage image{};image.type=g::ProgramType::Fragment;image.minor_version=5;image.sdk_version=0x0300;
    image.program_flags=0x00180801;image.texunit_flags[0]=0x11;
    image.primary_register_count=8;image.primary_phase_count=1;image.compiler_version_raw=0x00033a90;
    image.interface_block=interface_block;image.interface_block_size=sizeof(interface_block);
    image.fragment_additional_inputs=1;image.fragment_input_components=4;
    image.fragment_additional_input_records=additional_input;image.fragment_additional_input_records_size=sizeof(additional_input);
    image.fragment_interface_extension=extension;image.fragment_interface_extension_size=sizeof(extension);
    image.sampler_query_info=query;image.sampler_query_info_count=16;
    image.primary_instructions=p.words().data();image.primary_instruction_count=p.words().size();
    image.parameters=parameters;image.parameter_count=2;
    result.gxp.resize(g::required_size(image));
    return !result.gxp.empty()&&g::write_program(image,result.gxp.data(),result.gxp.size());
}
// POSITION + three independent float2 TEXCOORD outputs. A generic
// no-uniform passthrough; 3rd input is padded to a float4 vertex resource.
static bool triple_vertex(IrCompileResult& result){
    namespace u=vsc::usse;namespace g=vsc::gxp;
    MachineProgram p;
    if(!p.emit<MachineOpcode::Phase>()||
       !p.emit_config<MachineOpcode::Move>(static_cast<uint8_t>(u::DataType::F32),
           machine_move_config(3,4,3,true,false),p.physical(machine_vertex_output(0),MachineType::F32),
           p.physical(machine_primary(0),MachineType::F32))||
       !p.emit_config<MachineOpcode::Move>(static_cast<uint8_t>(u::DataType::F32),
           machine_move_config(3,4,0,true,false),p.physical(machine_vertex_output(4),MachineType::F32),
           p.physical(machine_primary(4),MachineType::F32))||!p.emit<MachineOpcode::Emit>())return false;
    MachineCompileResult code;if(!compile_machine_program(p,code))return false;
    const uint8_t iface[32]={0xff,0x0f,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
        0,0x10,0,0x0a,0x49,0,0,0,0,0,0,0,0,0,0,0};
    const g::ParameterDesc parameters[]={{"clipPosition",0,0,4,0,11,0,1,0},
        {"dualUV",0,0,4,0,14,0,1,4},{"thirdUV",0,0,4,0,14,2,1,8}};
    g::ProgramImage im{};im.type=g::ProgramType::Vertex;im.sdk_version=0x0165;
    im.program_flags=0x00090000;im.primary_register_count=12;im.primary_phase_count=1;
    im.compiler_version_raw=0x0002df30;im.vertex_primary_padding_word=true;
    im.interface_block=iface;im.interface_block_size=sizeof(iface);
    im.primary_instructions=code.words.data();im.primary_instruction_count=code.words.size();
    im.parameters=parameters;im.parameter_count=3;result.gxp.resize(g::required_size(im));
    return !result.gxp.empty()&&g::write_program(im,result.gxp.data(),result.gxp.size());
}
// Ten independent float4 coefficients, three texture queries. All PA
// sample values remain untouched until the corresponding output pair
// is complete. Operations are ordinary FP32 USSE, final F16 packing.
static bool triple_fragment(IrCompileResult& result){
    namespace u=vsc::usse;namespace g=vsc::gxp;
    ProgramBuilder p;
    if(!p.instruction(u::PhaseSemantic{u::PhaseMode::Main})||!p.nop())return false;
    auto pa=[](unsigned i){return u::RegisterRef{u::RegisterBank::PrimaryAttribute,uint8_t(i)};};
    auto sa=[](unsigned i){return u::RegisterRef{u::RegisterBank::SecondaryAttribute,uint8_t(i)};};
    auto temp=[](unsigned i){return u::RegisterRef{u::RegisterBank::Temp,uint8_t(i)};};
    auto emit_op=[&](u::VectorOp operation,u::RegisterRef dst,u::RegisterRef a,u::RegisterRef b){
        u::V32NmadSemantic op{};op.op=operation;op.dst=dst;op.src1=a;op.src2=b;op.dest_mask=3;
        op.src1_swizzle={{u::SwizzleChannel::X,u::SwizzleChannel::Y,u::SwizzleChannel::Zero,u::SwizzleChannel::Zero}};
        return p.instruction(op);
    };
    for(unsigned lane=0;lane<2;++lane){
        auto acc=temp(0),term=temp(1);
        if(!emit_op(u::VectorOp::Mul,acc,sa(2+lane),pa(lane)))return false;
        for(unsigned j=1;j<3;++j)
            if(!emit_op(u::VectorOp::Mul,term,sa(2*(j+1)+lane),pa(2*j+lane))||
               !emit_op(u::VectorOp::Add,acc,term,acc))return false;
        unsigned coeff=4;
        for(unsigned j=0;j<3;++j)for(unsigned k=j;k<3;++k,++coeff)
            if(!emit_op(u::VectorOp::Mul,term,pa(2*j+lane),pa(2*k+lane))||
               !emit_op(u::VectorOp::Mul,term,sa(2*coeff+lane),term)||
               !emit_op(u::VectorOp::Add,acc,term,acc))return false;
        if(!emit_op(u::VectorOp::Add,pa(lane),sa(lane),acc))return false;
    }
    u::VpckSemantic output{};output.dst=pa(0);output.src1=pa(0);output.src2=pa(1);
    output.src_format=u::PackFormat::F32;output.dst_format=u::PackFormat::F16;output.dest_mask=15;
    output.no_schedule=false;output.end=false;if(!p.instruction(output))return false;
    const uint8_t iface[32]={0,0,0,0,0,0,0,0,0,0,1,4,3,0,3,0,
        4,0,0,0,0,0xf9,0,0,0,0,0,0,0xc0,0,0,0};
    const uint8_t additional[32]={0x30,0,0,0,1,0xf9,0,0,1,0,0,0,0xc0,0,0,0,
        0x30,0,0,0,2,0xf9,0,0,2,0,0,0,0xc0,0,0,0};
    const uint8_t extension[8]={0x30};const uint16_t queries[16]={0x0301,0x0301,0x0301};
    const g::ParameterContainerDesc containers[]={{14,0,0,40}};
    const g::ParameterDesc parameters[]={{"poly",1,0,4,14,0,0,10,0},
        {"inputTexture0",2,0,4,0,1,0,1,0},{"inputTexture1",2,0,4,0,1,0,1,1},
        {"inputTexture2",2,0,4,0,1,0,1,2}};
    g::ProgramImage im{};im.type=g::ProgramType::Fragment;im.minor_version=5;im.sdk_version=0x0300;
    im.program_flags=0x00180801;im.buffer_flags=0x10000000;im.texunit_flags[0]=0x111;
    im.primary_register_count=12;im.secondary_register_count=40;im.temp_register_count=4;
    im.primary_phase_count=1;im.default_uniform_buffer_count=40;im.compiler_version_raw=0x00033a90;
    im.interface_block=iface;im.interface_block_size=sizeof(iface);
    im.fragment_additional_inputs=2;im.fragment_input_components=4;
    im.fragment_additional_input_records=additional;im.fragment_additional_input_records_size=sizeof(additional);
    im.fragment_interface_extension=extension;im.fragment_interface_extension_size=sizeof(extension);
    im.sampler_query_info=queries;im.sampler_query_info_count=16;
    im.primary_instructions=p.words().data();im.primary_instruction_count=p.words().size();
    im.containers=containers;im.container_count=1;im.parameters=parameters;im.parameter_count=4;
    result.gxp.resize(g::required_size(im));return !result.gxp.empty()&&g::write_program(im,result.gxp.data(),result.gxp.size());
}
int main(int argc,char** argv){
    if(argc!=2)return 2;
    IrCompileResult clip,alpha,color,color_fragment,affine,dual,multiply,minimum,maximum,triple,poly;
    // A one-sampler vertex program must advertise one float2 TEXCOORD.
    // Reusing the two-sampler output map made the stock texture fragment
    // program incompatible on Vita3K (black in the perspective probe).
    if(!compile_vertex_passthrough_varying({"clipPosition",4,0,11,0},{"clipUV",2,4,14,0},
        IrVaryingSemantic::TexCoord,0,0,clip)){
        std::cerr<<clip.error<<"\n";return 1;
    }
    if(!compile_fragment_texture_tint_alpha_discard({"alphaCut",1,0},{"alphaTint",2},{"alphaTexture",0,0,false},0,0,alpha)){
        std::cerr<<alpha.error<<"\n";return 1;
    }
    // Generic float4 clip + float4 COLOR, retaining unquantized varying
    // color and homogeneous W. Compiler checks machine encoding/reflection.
    MachineProgram primary,secondary;
    if(!primary.emit<MachineOpcode::Phase>()||
       !primary.emit_config<MachineOpcode::Move>(static_cast<uint8_t>(vsc::usse::DataType::F32),
           machine_move_config(3,4,3,true,false),
           primary.physical(machine_vertex_output(0),MachineType::F32),
           primary.physical(machine_primary(0),MachineType::F32))||
       !primary.emit<MachineOpcode::Emit>()||
       !compile_vertex_generic_machine(primary,secondary,
           {{"clipPosition",4,0,11,0},{"clipColor",4,4,6,0}}, {}, {},
           IrVaryingSemantic::Color,0,0,color)||
       !compile_fragment_machine_profile(FragmentMachineProfile::VaryingColor,{}, {},0,0,color_fragment)){
        std::cerr<<"clip color: "<<color.error<<"\n";return 1;
    }
    if(!affine_fragment(affine)){std::cerr<<"affine profile encoding failed\n";return 1;}
    if(!dual_vertex(dual)||!dual_fragment(vsc::usse::VectorOp::Mul,multiply)||
       !dual_fragment(vsc::usse::VectorOp::Min,minimum)||!dual_fragment(vsc::usse::VectorOp::Max,maximum)){
        std::cerr<<"dual-sample profile encoding failed\n";return 1;
    }
    if(!triple_vertex(triple)||!triple_fragment(poly)){
        std::cerr<<"triple-sample profile encoding failed\n";return 1;
    }
    std::ofstream out(argv[1]);
    out<<"// Generated by generate-native-shaders.cpp; open-shacccg MIT.\n#pragma once\n";
    emit(out,"clip_uv_gxp",clip);emit(out,"alpha_tint_gxp",alpha);emit(out,"clip_color_gxp",color);emit(out,"float_color_f_gxp",color_fragment);emit(out,"affine_texture_gxp",affine);
    emit(out,"dual_uv_gxp",dual);emit(out,"dual_mul_gxp",multiply);emit(out,"dual_min_gxp",minimum);emit(out,"dual_max_gxp",maximum);
    emit(out,"triple_uv_gxp",triple);emit(out,"triple_poly_gxp",poly);
    std::cout<<"generic clip UV "<<clip.gxp.size()<<" bytes; alpha-test "<<alpha.gxp.size()<<" bytes; float color "<<color.gxp.size()<<"/"<<color_fragment.gxp.size()<<" bytes; affine "<<affine.gxp.size()<<" bytes\n";
    return out?0:1;
}
