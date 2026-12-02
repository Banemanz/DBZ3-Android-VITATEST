#include <rex/ppc/context.h>
#include "vita_recomp/kernel_exports.hpp"
#ifdef VITA_RECOMP_LOCAL_AOT
extern void vita_file_stack_witness(uint32_t);
#define VITA_FILE_STACK(ordinal) if constexpr(ordinal==0xcf||ordinal==0xd2||ordinal==0xdf||ordinal==0xf0||ordinal==0xf1) vita_file_stack_witness(ctx.r1.u32);
#else
#define VITA_FILE_STACK(ordinal)
#endif

#define VITA_KERNEL_IMPORT(ordinal,name) \
extern "C" void __imp__##name(PPCContext& ctx,uint8_t* token){ \
    auto& exec=vita_recomp::Execution<PPCContext>::from(token); \
    if(!exec.kernel)throw std::runtime_error("kernel import not initialized: " #name); \
    VITA_FILE_STACK(ordinal) \
    auto ticket=exec.kernel->trace_begin(#name,uint32_t(ctx.lr),{ctx.r3.u32,ctx.r4.u32,ctx.r5.u32,ctx.r6.u32,ctx.r7.u32}); \
    if(!exec.kernel->dispatch(ordinal,ctx,ordinal==0x1d4?std::optional<double>(ctx.f1.f64):std::nullopt))throw std::runtime_error("kernel import not initialized: " #name); \
    exec.kernel->trace_end(ticket,ctx.r3.u32); \
}
#include "vita_recomp/kernel_imports.def"
#undef VITA_KERNEL_IMPORT
#undef VITA_FILE_STACK

vita_recomp::Execution<PPCContext>::Function vita_recomp::kernel_export(uint16_t ordinal) noexcept {
    switch(ordinal){
#define VITA_KERNEL_IMPORT(id,name) case id:return __imp__##name;
#include "vita_recomp/kernel_imports.def"
#undef VITA_KERNEL_IMPORT
        default:return nullptr;
    }
}

#define VITA_XAM_IMPORT(ordinal,name) \
extern "C" void __imp__##name(PPCContext& ctx,uint8_t* token){ \
    auto& exec=vita_recomp::Execution<PPCContext>::from(token); \
    if(!exec.kernel)throw std::runtime_error("XAM import not initialized: " #name); \
    auto ticket=exec.kernel->trace_begin(#name,uint32_t(ctx.lr),{ctx.r3.u32,ctx.r4.u32,ctx.r5.u32,ctx.r6.u32,ctx.r7.u32}); \
    if(!exec.kernel->dispatch_xam(ordinal,ctx))throw std::runtime_error("XAM import not initialized: " #name); \
    exec.kernel->trace_end(ticket,ctx.r3.u32); \
}
#include "vita_recomp/xam_imports.def"
#undef VITA_XAM_IMPORT
vita_recomp::Execution<PPCContext>::Function vita_recomp::xam_export(uint16_t ordinal) noexcept{
    switch(ordinal){
#define VITA_XAM_IMPORT(id,name) case id:return __imp__##name;
#include "vita_recomp/xam_imports.def"
#undef VITA_XAM_IMPORT
        default:return nullptr;
    }
}

void vita_recomp::install_runtime_exports(Execution<PPCContext>& exec,KernelAbi& kernel){
    using Exec=Execution<PPCContext>;
    constexpr uint32_t krnl=0x6c800000,xam=0x6c801000,page=GuestMemory::page_size;
    if(exec.kernel!=&kernel)throw std::logic_error("attach before runtime exports");
    std::vector<Exec::Mapping> mapping;
    KernelModule::LinkedImage k{"xboxkrnl.exe",krnl,page,0,kernel.module().abi_version(),true,{}};
    KernelModule::LinkedImage x{"xam.xex",xam,page,0,kernel.module().import_version("xam.xex"),true,{}};
    auto add=[&](KernelModule::LinkedImage& im,uint16_t ordinal,const char* name,Exec::Function f){
        if(uint32_t(ordinal)*4>=page||!f)throw std::logic_error("invalid runtime export");
        auto a=im.base+uint32_t(ordinal)*4;
        mapping.push_back({a,f});im.exports.push_back({ordinal,name,a});
    };
#define VITA_KERNEL_IMPORT(id,name) add(k,id,#name,__imp__##name);
#include "vita_recomp/kernel_imports.def"
#undef VITA_KERNEL_IMPORT
#define VITA_XAM_IMPORT(id,name) add(x,id,#name,__imp__##name);
#include "vita_recomp/xam_imports.def"
#undef VITA_XAM_IMPORT
    // Call tokens occupy dedicated read-only memory. They are resolved by
    // the typed dispatch table, not executable ARM code in guest RAM.
    if(!exec.memory.commit(krnl,page*2,false))throw std::runtime_error("runtime export memory budget");
    if(!exec.extend(mapping.data(),mapping.size())){
        exec.memory.unmap(krnl,page*2);throw std::runtime_error("runtime export address collision");
    }
    // Fatal setup error if either registration fails; no partial runtime may
    // be launched. Retain the main and previously registered host mapping.
    kernel.register_linked_module(std::move(k));
    kernel.register_linked_module(std::move(x));
}
