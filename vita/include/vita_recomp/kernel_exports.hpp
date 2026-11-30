#pragma once
// SDK-context-only ABI. Include after the PPCContext declaration.
#include "kernel_abi.hpp"

#define VITA_KERNEL_IMPORT(ordinal,name) extern "C" void __imp__##name(PPCContext&,uint8_t*);
#include "kernel_imports.def"
#undef VITA_KERNEL_IMPORT

namespace vita_recomp {
// Merge returned import functions into the generated host dispatch table
// using the validated XEX thunk addresses. Missing ordinals return nullptr.
Execution<PPCContext>::Function kernel_export(uint16_t ordinal) noexcept;
}
