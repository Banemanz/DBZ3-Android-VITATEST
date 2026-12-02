// Independent SPIR-V compiler probes. No title or extracted shader data.
#include <openshacccg/compiler.h>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using Words=std::vector<uint32_t>;
enum Op:uint32_t {Name=5,MemoryModel=14,EntryPoint=15,ExecutionMode=16,Capability=17,
    TypeVoid=19,TypeFloat=22,TypeVector=23,TypeMatrix=24,TypePointer=32,TypeFunction=33,Constant=43,
    Function=54,FunctionEnd=56,Variable=59,Load=61,Store=62,Decorate=71,
    CompositeConstruct=80,FMul=133,MatrixTimesVector=145,Label=248,Return=253};
void inst(Words& words,Op op,const Words& args){
    words.push_back((uint32_t(args.size()+1)<<16)|op);
    words.insert(words.end(),args.begin(),args.end());
}
void str_inst(Words& words,Op op,Words args,const std::string& name,const Words& tail={}){
    size_t offset=args.size();args.resize(offset+(name.size()+4)/4,0);
    for(size_t i=0;i<name.size();++i)args[offset+i/4]|=uint32_t(uint8_t(name[i]))<<((i%4)*8);
    args.insert(args.end(),tail.begin(),tail.end());
    inst(words,op,args);
}
Words module(bool fragment){
    // IDs are explicit, stable, and local to this independently authored module.
    // Vertex: mat4 * vec4(position.xyz,1) -> Position, UV -> TEXCOORD0.
    // Fragment: two color varyings -> component-wise multiplication.
    Words w{0x07230203,0x00010000,0,32,0};
    inst(w,Capability,{1}); // Shader
    inst(w,MemoryModel,{0,1}); // Logical GLSL450
    str_inst(w,EntryPoint,{fragment?4u:0u,20},"main",fragment?Words{10,11,12}:Words{10,11,12,13});
    if(fragment)inst(w,ExecutionMode,{20,7}); // OriginUpperLeft
    str_inst(w,Name,{10},fragment?"colorA":"inputPosition");
    str_inst(w,Name,{11},fragment?"colorB":"inputTexcoord");
    str_inst(w,Name,{12},fragment?"outColor":"position");
    if(!fragment){str_inst(w,Name,{13},"outTexcoord");str_inst(w,Name,{14},"wvp");}
    inst(w,Decorate,{10,30,0});inst(w,Decorate,{11,30,1});
    inst(w,Decorate,{12,fragment?30u:11u,0}); // Location or BuiltIn Position
    if(!fragment)inst(w,Decorate,{13,30,0});
    inst(w,TypeVoid,{1});inst(w,TypeFloat,{2,32});
    inst(w,TypeVector,{3,2,4});inst(w,TypeVector,{4,2,2});
    if(!fragment){inst(w,TypeVector,{15,2,3});inst(w,TypeMatrix,{16,3,4});}
    inst(w,TypePointer,{5,1,fragment?3u:15u});inst(w,TypePointer,{6,1,fragment?3u:4u});
    inst(w,TypePointer,{7,3,3});inst(w,TypePointer,{8,3,4});
    if(!fragment)inst(w,TypePointer,{17,2,16});
    inst(w,TypeFunction,{9,1});
    if(!fragment)inst(w,Constant,{2,18,0x3f800000});
    inst(w,Variable,{5,10,1});inst(w,Variable,{6,11,1});inst(w,Variable,{7,12,3});
    if(!fragment){inst(w,Variable,{8,13,3});inst(w,Variable,{17,14,2});}
    inst(w,Function,{1,20,0,9});inst(w,Label,{21});
    inst(w,Load,{fragment?3u:15u,22,10});inst(w,Load,{fragment?3u:4u,23,11});
    if(fragment){inst(w,FMul,{3,24,22,23});inst(w,Store,{12,24});}
    else{inst(w,Load,{16,24,14});inst(w,CompositeConstruct,{3,25,22,18});
         inst(w,MatrixTimesVector,{3,26,24,25});inst(w,Store,{12,26});inst(w,Store,{13,23});}
    inst(w,Return,{});inst(w,FunctionEnd,{});
    return w;
}
void compile(const Words& words,bool fragment,const std::string& prefix,bool expect_failure=false){
    VscSpirvRequest req{};req.words=words.data();req.word_count=words.size();
    req.entrypoint="main";req.stage=fragment?VSC_STAGE_FRAGMENT:VSC_STAGE_VERTEX;
    VscCompileResult result{};
    int rc=vsc_compile_spirv(&req,&result);
    struct Cleanup{VscCompileResult& r;~Cleanup(){vsc_destroy_result(nullptr,&r);}} cleanup{result};
    if(expect_failure){
        if(rc==0||result.gxp_data||result.gxp_size)throw std::runtime_error("invalid module returned shader bytes");
        std::cout<<"PASS malformed SPIR-V rejected without GPU code\n";
        return;
    }
    for(size_t i=0;i<result.diagnostic_count;++i)std::cerr<<result.diagnostics[i].message<<"\n";
    if(rc||result.gxp_size<156||!result.gxp_data||std::memcmp(result.gxp_data,"GXP\0",4))
        throw std::runtime_error("compiler did not produce GXP");
    std::ofstream spv(prefix+".spv",std::ios::binary),gxp(prefix+".gxp",std::ios::binary);
    // SPIR-V files are explicitly little endian on any host.
    for(uint32_t x:words)for(unsigned i=0;i<4;++i)spv.put(char(x>>(i*8)));
    gxp.write(reinterpret_cast<const char*>(result.gxp_data),result.gxp_size);
    if(!spv||!gxp)throw std::runtime_error("write output");
    std::cout<<"PASS "<<prefix<<" "<<result.gxp_size<<" bytes GXP\n";
}
int main(int argc,char** argv){
    if(argc!=2){std::cerr<<"usage: compile-open-shader output-directory\n";return 2;}
    try{
        std::string out=argv[1];
        compile(module(false),false,out+"/matrix-uv");
        compile(module(true),true,out+"/color-product");
        auto invalid=module(false);invalid[0]=0;
        compile(invalid,false,"",true);
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
