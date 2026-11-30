// Asset-free functions using the real upstream generated PCH and weak alias ABI.
#include "fixture_pch.h"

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
    return ctx.r3.u64==42&&ctx.r5.u64==1&&REX_QUERY_TIMEBASE()>=ctx.r4.u64;
}
