#include <rex/ppc/context.h>
#include "vita_recomp/kernel_exports.hpp"

#define VITA_KERNEL_IMPORT(ordinal,name) \
extern "C" void __imp__##name(PPCContext& ctx,uint8_t* token){ \
    auto& exec=vita_recomp::Execution<PPCContext>::from(token); \
    if(!exec.kernel||!exec.kernel->dispatch(ordinal,ctx)) \
        throw std::runtime_error("kernel import not initialized: " #name); \
}
#include "vita_recomp/kernel_imports.def"
#undef VITA_KERNEL_IMPORT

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
    if(!exec.kernel||!exec.kernel->dispatch_xam(ordinal,ctx)) \
        throw std::runtime_error("XAM import not initialized: " #name); \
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
