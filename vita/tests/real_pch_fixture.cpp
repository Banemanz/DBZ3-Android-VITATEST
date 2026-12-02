// Asset-free functions using the real upstream generated PCH and weak alias ABI.
#include "fixture_pch.h"
#include "vita_recomp/kernel_exports.hpp"

DEFINE_REX_FUNC(fixture_kernel_call) {
    REX_FUNC_PROLOGUE();
    REX_CALL_FUNC(__imp__KeTlsAlloc);
    ctx.r4.u64=0x12345678;
    REX_CALL_FUNC(__imp__KeTlsSetValue);
    REX_CALL_INDIRECT_FUNC(0x82000100);
}
DEFINE_REX_FUNC(fixture_child) {
    REX_FUNC_PROLOGUE();
    ctx.r3.u64=REX_LOAD_U32(0x82000000)+1;
}
DEFINE_REX_FUNC(fixture_entry) {
    REX_FUNC_PROLOGUE();
    // Verify the native recursive mutex and old generated lock interface.
    REX_ENTER_GLOBAL_LOCK();
    REX_ENTER_GLOBAL_LOCK();
    const bool locked=REX_CHECK_GLOBAL_LOCK()==0;
    REX_LEAVE_GLOBAL_LOCK();
    REX_LEAVE_GLOBAL_LOCK();
    const bool unlocked=REX_CHECK_GLOBAL_LOCK()==0x8000;
    REX_STORE_U32(0x82000000,41);
    REX_CALL_INDIRECT_FUNC(0x82000004);
    ctx.r4.u64=REX_QUERY_TIMEBASE();
    ctx.r5.u64=locked&&unlocked?1:0;
}
bool upstream_pch_fixture() {
    using Exec=vita_recomp::Execution<PPCContext>;
    auto exec=std::make_unique<Exec>(4096);
    if(!exec->memory.commit(0x82000000,4096))return false;
    const Exec::Mapping entries[]={{0x82000000,fixture_entry},{0x82000004,fixture_child}};
    if(!exec->install(entries,2))return false;
    PPCContext ctx{};
    exec->call(0x82000000,ctx);
    if(ctx.r3.u64!=42||ctx.r5.u64!=1||REX_QUERY_TIMEBASE()<ctx.r4.u64)return false;
    auto boot=std::make_unique<Exec>(64*4096);
    vita_recomp::KernelAbi kernel(boot->memory);
    vita_recomp::XexLayout layout{};layout.stack_size=8192;layout.tls_slots=64;
    auto th=kernel.bootstrap(layout);kernel.attach(*boot);kernel.bind(ctx);
    const Exec::Mapping import_entries[]={{0x82000000,fixture_kernel_call},
        {0x82000100,vita_recomp::kernel_export(0x83)}};
    if(!boot->install(import_entries,2)||vita_recomp::kernel_export(0xffff))return false;
    boot->call(0x82000000,ctx);
    if(ctx.r3.u64!=50000000||boot->memory.load<uint32_t>(th.dynamic_tls)!=0x12345678)return false;
    // PPC ABI has eight register args and one right-justified stack word.
    auto a=th.stack.base+32;ctx.r1.u64=th.stack.sp-0x70;
    boot->memory.store<uint32_t>(uint32_t(ctx.r1.u64)+0x54,0x1000); // FILE_DELETE_ON_CLOSE
    ctx.r3.u64=a;ctx.r4.u64=0x80000000;ctx.r5.u64=a+16;ctx.r6.u64=a+32;
    ctx.r7.u64=0;ctx.r8.u64=0;ctx.r9.u64=0;ctx.r10.u64=1;
    __imp__NtCreateFile(ctx,boot->token());
    if(ctx.r3.u64!=0xc0000022||boot->memory.load<uint32_t>(a+32)!=0xc0000022)return false;
    // Install runtime wrappers in addition to the existing compiled mappings.
    vita_recomp::install_runtime_exports(*boot,kernel);
    auto& mem=boot->memory;
    const auto name=a+64,out=a+128;
    mem.write(name,"XBOXKRNL.EXE",13);
    ctx.r3.u64=name;ctx.r4.u64=out;__imp__XexGetModuleHandle(ctx,boot->token());
    if(ctx.r3.u64||!mem.load<uint32_t>(out))return false;
    auto handle=mem.load<uint32_t>(out);
    ctx.r3.u64=handle;ctx.r4.u64=0x83;ctx.r5.u64=out;
    __imp__XexGetProcedureAddress(ctx,boot->token());
    if(ctx.r3.u64)return false;
    auto target=mem.load<uint32_t>(out);
    boot->call(target,ctx);
    if(ctx.r3.u64!=50000000||!boot->lookup(0x82000000))return false;
    mem.write(name,"KeQueryPerformanceFrequency",28);
    ctx.r3.u64=handle;ctx.r4.u64=name;ctx.r5.u64=out;
    __imp__XexGetProcedureAddress(ctx,boot->token());
    if(ctx.r3.u64||mem.load<uint32_t>(out)!=target)return false;
    ctx.r3.u64=handle;ctx.r4.u64=0xffff;ctx.r5.u64=out;
    __imp__XexGetProcedureAddress(ctx,boot->token());
    if(ctx.r3.u64!=0xc0000263||mem.load<uint32_t>(out))return false;
    // Explicit linked library with a real guest function, reference lifecycle.
    kernel.register_linked_module({"fixture.dll",0x82000000,0x1000,0,0x10000000,false,{{1,"Entry",0x82000000}}});
    mem.write(name,"fixture.dll",12);
    ctx.r3.u64=name;ctx.r4.u64=0;ctx.r5.u64=0x10000001;ctx.r6.u64=out;
    __imp__XexLoadImage(ctx,boot->token());
    if(ctx.r3.u64!=0xc000007b||mem.load<uint32_t>(out))return false;
    ctx.r3.u64=name;ctx.r4.u64=0;ctx.r5.u64=0x10000000;ctx.r6.u64=out;
    __imp__XexLoadImage(ctx,boot->token());
    if(ctx.r3.u64)return false;
    auto first=mem.load<uint32_t>(out);
    ctx.r3.u64=name;ctx.r4.u64=0;ctx.r5.u64=0;ctx.r6.u64=out;
    __imp__XexLoadImage(ctx,boot->token());
    if(ctx.r3.u64||mem.load<uint32_t>(out)!=first||mem.load<uint16_t>(first+0x40)!=2)return false;
    ctx.r3.u64=first;__imp__XexUnloadImage(ctx,boot->token());
    if(ctx.r3.u64||mem.load<uint16_t>(first+0x40)!=1)return false;
    ctx.r3.u64=first;__imp__XexUnloadImage(ctx,boot->token());
    if(ctx.r3.u64)return false;
    ctx.r3.u64=first;ctx.r4.u64=1;ctx.r5.u64=out;
    __imp__XexGetProcedureAddress(ctx,boot->token());
    if(ctx.r3.u64!=0xc0000008||mem.load<uint32_t>(out))return false;
    ctx.r3.u64=name;ctx.r4.u64=0;ctx.r5.u64=0;ctx.r6.u64=out;
    __imp__XexLoadImage(ctx,boot->token());
    if(ctx.r3.u64||!mem.load<uint32_t>(out)||mem.load<uint32_t>(out)==first)return false;
    auto second=mem.load<uint32_t>(out);
    ctx.r3.u64=second;ctx.r4.u64=1;ctx.r5.u64=out;
    __imp__XexGetProcedureAddress(ctx,boot->token());
    if(ctx.r3.u64||mem.load<uint32_t>(out)!=0x82000000)return false;
    ctx.r3.u64=second;__imp__XexUnloadImage(ctx,boot->token());
    return ctx.r3.u64==0;

}
