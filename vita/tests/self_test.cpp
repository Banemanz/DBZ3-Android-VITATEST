#include "self_test.hpp"
#include "vita_recomp/bridge.hpp"
#include "vita_recomp/armv7_fpscr.hpp"
#include "vita_recomp/arithmetic.hpp"
#include "vita_recomp/kernel_memory.hpp"
#include "vita_recomp/kernel_abi.hpp"
#include "vita_recomp/host_services.hpp"
#include "vita_recomp/native_opening.hpp"

#include <array>
#include <cstdarg>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>

// Synthetic generated-function ABI, no game executable or data needed.
#ifdef VITA_RECOMP_REAL_CONTEXT
#include <rex/ppc/context.h>
#include <rex/ppc/intrinsics.h>
#else
struct PPCContext {
    uint32_t last_indirect_target = 0;
    struct { uint64_t u64=0; } r1,r3,r4,r5,r6,r7,r8,r9,r10,r13;
};
#endif
#include "vita_recomp/codegen_adapter.hpp"

using namespace vita_recomp;
using Exec = Execution<PPCContext>;
#ifdef VITA_RECOMP_REAL_CONTEXT
bool upstream_pch_fixture();
#endif

static void increment(PPCContext& ctx, uint8_t* base) {
    ctx.r3.u64 += REX_LOAD_U64(0x82000000);
    REX_STORE_U32(0x8200000c,ctx.r3.u64);
}
static void generated_probe(PPCContext& ctx, uint8_t* base) {
    REX_STORE_U64(0x82000000,0x1234567800000002ull);
    REX_CALL_INDIRECT_FUNC(0x82000400);
    std::memset(REX_VITA_RAW_WRITE(0x82000100,128),0,128);
    auto ptr=REX_VITA_RAW_READ(0x82000100,16);
    ctx.r3.u64 += ptr[0];
}

// An independent, generated-style worker using the same bridge and imports.
// The parent owns a recursive critical section when this worker first runs.
static void scheduler_worker(PPCContext& ctx,uint8_t* base){
    auto& e=Exec::from(base);auto& k=*e.kernel;
    auto p=uint32_t(ctx.r3.u64);
    auto call=[&](uint16_t id,KernelArgs a){
        KernelAbi::Result r;if(!k.invoke(id,a,r))throw std::runtime_error("fixture import");return r.value;
    };
    auto cpu=k.thread();
    REX_STORE_U32(p+16,cpu.kthread);
    REX_STORE_U32(p+20,uint32_t(ctx.r13.u64)==cpu.pcr&&uint32_t(ctx.r1.u64)==cpu.stack.sp);
    REX_STORE_U32(p+24,call(0x154,{0}));
    call(0x125,{p+64});
    call(0x155,{0,0x99887766});
    REX_STORE_U32(p+28,call(0x154,{0}));
    call(0x130,{p+64});
    call(0xf6,{REX_LOAD_U32(p+4),0});
    call(0x101,{});
    call(0x19,{0x4321});
    throw std::logic_error("thread exit returned");
}
static void scheduler_return(PPCContext& ctx,uint8_t* base){
    auto& e=Exec::from(base);
    auto p=uint32_t(ctx.r3.u64);
    KernelAbi::Result r;
    if(!e.kernel->invoke(0xfc,{0xfffffffe,p+32},r)||r.value)throw std::runtime_error("self-suspend failed");
    ctx.r3.u64=0x1234;
}
static void quantum_worker(PPCContext& ctx,uint8_t* base){
    REX_STORE_U32(uint32_t(ctx.r3.u64),1);
}
static void dpc_worker_fixture(PPCContext& ctx,uint8_t* base){
    auto& k=*Exec::from(base).kernel;
    auto p=uint32_t(ctx.r4.u64);
    REX_STORE_U32(p,uint32_t(ctx.r3.u64));
    REX_STORE_U32(p+4,uint32_t(ctx.r5.u64));
    REX_STORE_U32(p+8,uint32_t(ctx.r6.u64));
    REX_STORE_U32(p+12,REX_LOAD_U8(k.thread().pcr+0x18));
    KernelAbi::Result r;
    if(!k.invoke(0x9d,{p+16,0,0},r))throw std::logic_error("DPC event signal failed");
}
static void audio_worker_fixture(PPCContext& ctx,uint8_t* base){
    auto p=REX_LOAD_U32(uint32_t(ctx.r3.u64));
    auto& k=*Exec::from(base).kernel;
    REX_STORE_U32(p+8,REX_LOAD_U32(p+8)+1);
    KernelAbi::Result r;
    if(!k.invoke(0x1f5,{REX_LOAD_U32(p),REX_LOAD_U32(p+4)},r)||r.value)
        throw std::runtime_error("audio fixture submission");
}
static void overlap_issuer_fixture(PPCContext& ctx,uint8_t* base){
    auto p=uint32_t(ctx.r3.u64);
    auto& k=*Exec::from(base).kernel;
    KernelObjects::Result r;
    if(!k.invoke_xam(0x265,{2,p},r)||r.value!=997)throw std::runtime_error("overlap issuer fixture");
    // Second request uses storage on this worker's guest stack.
    auto stack=uint32_t(ctx.r1.u64)-128;
    REX_STORE_U32(stack+12,REX_LOAD_U32(p+44));
    REX_STORE_U32(stack+16,0x82004000);
    if(!k.invoke_xam(0x265,{2,stack},r)||r.value!=997)throw std::runtime_error("stack overlap fixture");
}
static void overlap_apc_fixture(PPCContext& ctx,uint8_t* base){
    auto p=uint32_t(ctx.r5.u64);
    REX_STORE_U32(p+32,uint32_t(ctx.r3.u64));
    REX_STORE_U32(p+36,uint32_t(ctx.r4.u64));
    REX_STORE_U32(p+40,p);
}
static void scheduler_apc(PPCContext& ctx,uint8_t* base){
    auto p=uint32_t(ctx.r3.u64);
    REX_STORE_U32(p+48,uint32_t(ctx.r4.u64));REX_STORE_U32(p+52,uint32_t(ctx.r5.u64));
    REX_STORE_U32(p+56,uint32_t(ctx.r1.u64));
    ctx.r4.u64=0xdeadbeef;
}

struct Checks {
    FILE* out;
    ProbeReport* report;
    int failed=0, total=0;
    void print(const char* format, ...) {
        char line[256]{};
        va_list args;
        va_start(args,format);
        std::vsnprintf(line,sizeof(line),format,args);
        va_end(args);
        if(out) std::fputs(line,out);
        if(report) {
            if(char* newline=std::strchr(line,'\n')) *newline=0;
            report->append(line);
        }
    }
    void expect(const char* name, bool success) {
        ++total;
        failed += !success;
        print("%s %s\n",success?"PASS":"FAIL",name);
        if(report) {
            report->passed += success;
            report->failed += !success;
        }
    }
    template<class F> void fault(const char* name, FaultCode kind, F fn) {
        try { fn(); expect(name,false); }
        catch (const Fault& e) { expect(name,e.code()==kind); }
        catch (...) { expect(name,false); }
    }
};
struct MmioProbe {
    uint32_t address[4]{};
    uint32_t value[4]{};
    unsigned count=0;
    static bool write(void* p,uint32_t a,unsigned n,uint64_t v) {
        auto& s=*static_cast<MmioProbe*>(p);
        if(n!=4 || s.count>=4) return false;
        s.address[s.count]=a; s.value[s.count++]=uint32_t(v); return true;
    }
    static bool read(void* p,uint32_t a,unsigned n,uint64_t& v) {
        auto& s=*static_cast<MmioProbe*>(p);
        for(unsigned i=0;i<s.count;++i)
            if (a==s.address[i] && n==4) { v=s.value[i];return true; }
        return false;
    }
};

int run_vita_self_tests(FILE* out, ProbeReport* report) {
    if(report) *report=ProbeReport{};
    Checks t{out,report};
    constexpr size_t p=GuestMemory::page_size;
    t.print("VITA_RECOMP_PROBE 1 pointer_bits=%u\n",unsigned(sizeof(void*)*8));
    try {
        auto e = std::make_unique<Exec>(8*p);
        auto& m=e->memory;
        t.expect("sparse map at low, image and top",m.commit(0x10000,p)&&m.commit(0x82000000,2*p)&&m.commit(0xfffff000,p));
        t.expect("reject overlap and unaligned",!m.commit(0x82001000,p)&&!m.commit(0x10001,p));
        t.expect("reject MMIO commit and overflow",!m.commit(0x7f000000,p)&&!m.commit(0xfffff000,2*p));
        t.expect("zero initialization",m.load<uint64_t>(0x82000000)==0);
        m.store<uint64_t>(0x82000001,0x0123456789abcdefull);
        const uint8_t be[]={1,0x23,0x45,0x67,0x89,0xab,0xcd,0xef};
        t.expect("unaligned big endian 64",!std::memcmp(m.raw_read(0x82000001,8),be,8)
                 &&m.load<uint64_t>(0x82000001)==0x0123456789abcdefull);
        m.store<uint16_t>(0x10002,0xbeef);
        m.store<uint8_t>(0x10000,0x42);
        t.expect("scalar widths",m.load<uint8_t>(0x10000)==0x42&&m.load<uint16_t>(0x10002)==0xbeef);
        m.store<uint32_t>(0x82000ffe,0x11223344);
        t.expect("cross-page store",m.load<uint32_t>(0x82000ffe)==0x11223344);
        t.expect("raw contiguous crossing",m.raw_read(0x82000ffe,4)[3]==0x44);
        t.expect("separate backing",m.commit(0x82002000,p));
        m.store<uint64_t>(0x82001ffc,0xffeeddccbbaa9988ull);
        t.expect("scatter pages scalar fallback",m.load<uint64_t>(0x82001ffc)==0xffeeddccbbaa9988ull);
        t.fault("reject noncontiguous raw span",FaultCode::range,[&]{m.raw_read(0x82001ffc,8);});
        m.check_read(0x82001ffc,8,4);m.check_write(0x82001ffc,8,4);
        t.expect("ABI validation supports scattered RAM",m.load<uint64_t>(0x82001ffc)==0xffeeddccbbaa9988ull);
        t.expect("protect page",m.protect(0x82002000,p,false));
        t.fault("read-only cross-page store",FaultCode::protection,[&]{m.store<uint64_t>(0x82001ffc,0);});
        t.expect("failed store leaves prefix intact",m.load<uint32_t>(0x82001ffc)==0xffeeddcc);
        t.fault("raw alignment",FaultCode::unaligned,[&]{m.raw_read(0x82000001,16,16);});
        t.fault("raw readonly write",FaultCode::protection,[&]{m.raw_write(0x82002000,16);});
        t.fault("unmapped memory",FaultCode::unmapped,[&]{m.load<uint32_t>(0x40000000);});
        t.fault("wrapping memory access",FaultCode::range,[&]{m.load<uint32_t>(0xfffffffe);});
        m.store<uint8_t>(0xffffffff,0x09);
        t.expect("last byte address",m.load<uint8_t>(0xffffffff)==9);
        t.expect("physical alias commit",commit_physical(m,0,2*p));
        m.store<uint32_t>(0xa0001004,0x98765432);
        t.expect("A C E alias offset",m.load<uint32_t>(0xc0001004)==0x98765432&&m.load<uint32_t>(0xe0000004)==0x98765432);
        t.expect("alias no duplicate backing",m.committed_bytes()==7*p);
        t.expect("budget exhaustion",!m.commit(0x20000,2*p));
        t.expect("protect alias independently",m.protect(0xc0001000,p,false)&&!m.alias(0x60000000,0xc0001000,p,true));
        t.fault("alias readonly",FaultCode::protection,[&]{m.store<uint32_t>(0xc0001004,0);});
        t.expect("unmap source keeps alias",m.unmap(0xa0000000,2*p)&&m.load<uint32_t>(0xe0000004)==0x98765432);
        t.expect("last alias releases backing",m.unmap(0xc0000000,2*p)&&m.unmap(0xe0000000,p)&&m.committed_bytes()==5*p);
        t.expect("commit again",commit_physical(m,0x1000,p));
        t.expect("physical map rollback",m.commit(0xc0002000,p)&&!commit_physical(m,0x2000,p)&&m.committed_bytes()==7*p);
        t.fault("rollback freed original",FaultCode::unmapped,[&]{m.load<uint32_t>(0xa0002000);});
        t.fault("ordinary MMIO faults",FaultCode::mmio,[&]{m.load<uint32_t>(0x7fc80000);});
        t.fault("missing MMIO handler",FaultCode::mmio,[&]{m.mm_load<uint32_t>(0x7fc80000);});
        MmioProbe io;
        m.set_mmio({&io,MmioProbe::read,MmioProbe::write});
        m.mm_store<uint64_t>(0x7fc80000,0x12345678abcdef01ull);
        t.expect("MMIO qword high word first",io.count==2&&io.address[1]==0x7fc80004&&io.value[0]==0x12345678&&m.mm_load<uint64_t>(0x7fc80000)==0x12345678abcdef01ull);
        t.expect("MMIO fallback RAM",m.mm_load<uint8_t>(0x10000)==0x42);
        t.fault("MMIO boundary",FaultCode::range,[&]{m.mm_store<uint64_t>(0x7ffffffc,0);});
        t.expect("register indirect functions",e->install(std::array<Exec::Mapping,2>{{
            {0x82000400,increment},{0x82000100,generated_probe}}}.data(),2));
        t.expect("reject duplicate function table",!e->install(std::array<Exec::Mapping,2>{{
            {0x82000400,increment},{0x82000400,generated_probe}}}.data(),2));
        PPCContext ctx{};
        e->call(0x82000100,ctx);
        t.expect("generated macro roundtrip",ctx.r3.u64==0x1234567800000002ull&&ctx.last_indirect_target==0x82000400&&m.load<uint32_t>(0x8200000c)==2);
        t.fault("missing indirect function",FaultCode::bad_function,[&]{e->call(0x91000000,ctx);});
        t.expect("string across scattered pages",m.read_string(0x82001ffc,4)==std::string("\xff\xee\xdd\xcc",4));
        {
            auto sched=std::make_unique<Exec>(2*1024*1024);
            auto& mem=sched->memory;
            constexpr uint32_t scratch=0x82000000;
            mem.commit(scratch,p);
            XexLayout l{};l.stack_size=4*p;l.tls_slots=64;
            KernelAbi k(mem);auto parent=k.bootstrap(l);k.attach(*sched);
            const Exec::Mapping workers[]={{0x82001000,scheduler_worker},{0x82002000,scheduler_return},{0x82003000,scheduler_apc}};
            sched->install(workers,3);
            auto call=[&](uint16_t id,KernelArgs a){
                KernelAbi::Result r;if(!k.invoke(id,a,r))throw std::runtime_error("scheduler fixture import");return r.value;
            };
            call(0x152,{});call(0x155,{0,0xaabbccdd});
            call(0xd1,{scratch+4,0,1,0});
            auto event=mem.load<uint32_t>(scratch+4);
            call(0x12e,{scratch+64});call(0x125,{scratch+64});
            t.expect("create suspended guest thread",call(0xd,{scratch,0,scratch+8,0,0x82001000,scratch,1})==0);
            auto worker=mem.load<uint32_t>(scratch);
            call(0x101,{});
            t.expect("suspended worker cannot run",mem.load<uint32_t>(scratch+16)==0);
            t.expect("resume previous suspend count",call(0xf5,{worker,scratch+12})==0&&mem.load<uint32_t>(scratch+12)==1);
            call(0x101,{});
            auto thread=mem.load<uint32_t>(scratch+16);
            t.expect("worker independent stack PCR and TLS",thread!=parent.kthread&&mem.load<uint32_t>(scratch+20)==1&&mem.load<uint32_t>(scratch+24)==0);
            t.expect("worker blocks on parent critical section",mem.load<uint32_t>(scratch+28)==0&&mem.load<uint32_t>(scratch+88)==parent.kthread);
            call(0x130,{scratch+64});
            t.expect("infinite event wait runs guest worker",call(0xfd,{event,0,0,0})==0&&mem.load<uint32_t>(scratch+28)==0x99887766);
            t.expect("parent TLS survives native worker",call(0x154,{0})==0xaabbccdd);
            t.expect("thread exit signals guest dispatcher",call(0xfd,{worker,0,0,0})==0&&mem.load<uint32_t>(thread+0x140)==0x4321&&mem.load<uint8_t>(thread+0xbe)==1);
            call(0xcf,{worker});call(0xcf,{event});
            // New thread reaps the exited task and can reuse its address slot.
            t.expect("thread reuses released state slot",call(0xd,{scratch,0,scratch+8,0,0x82002000,scratch,0})==0&&
                     k.objects().thread_address(mem.load<uint32_t>(scratch))==thread);
            auto worker2=mem.load<uint32_t>(scratch);
            call(0x101,{});
            t.expect("self suspension yields to parent",mem.load<uint8_t>(thread+0xbc)==1&&mem.load<uint8_t>(thread+0xbe)==0);
            call(0xf5,{worker2,scratch+12});
            t.expect("self suspension resumes with prior count",call(0xfd,{worker2,0,0,0})==0&&mem.load<uint32_t>(scratch+32)==0&&mem.load<uint32_t>(thread+0x140)==0x1234);
            call(0xcf,{worker2});
            PPCContext waiting{};k.bind(waiting);
            call(0xe3,{0xfffffffe,0x82003000,scratch,0x1111,0x2222});
            t.expect("APC pending flag and no early callback",mem.load<uint8_t>(parent.kthread+0x8a)==1&&mem.load<uint32_t>(scratch+48)==0);
            mem.store<uint64_t>(scratch+40,0);
            waiting.r3.u64=0;waiting.r4.u64=1;waiting.r5.u64=scratch+40;
            t.expect("alertable delay dispatches user APC",k.dispatch(0x5a,waiting)&&waiting.r3.u64==0xc0&&
                waiting.r4.u64==1&&mem.load<uint32_t>(scratch+48)==0x1111&&mem.load<uint32_t>(scratch+52)==0x2222&&
                mem.load<uint32_t>(scratch+56)==parent.stack.sp-256&&mem.load<uint8_t>(parent.kthread+0x8a)==0);
            waiting.r3.u64=0;waiting.r4.u64=1;waiting.r5.u64=scratch+40;
            t.expect("alertable delay without APC reports success",k.dispatch(0x5a,waiting)&&waiting.r3.u64==0);
            auto start=GuestScheduler::Clock::now();mem.store<uint64_t>(scratch+40,uint64_t(-20000ll));
            auto idle_before=k.scheduler().idle_snapshot().polls;
            t.expect("cooperative delay respects deadline",call(0x5a,{0,0,scratch+40})==0&&GuestScheduler::Clock::now()-start>=std::chrono::milliseconds(2));
            t.expect("scheduler bounded idle wait progressed",k.scheduler().idle_snapshot().polls>idle_before);
            // A pure compiled-code loop with function entries, no waiting import.
            const Exec::Mapping newer[]={{0x82001000,quantum_worker},{0x82002000,dpc_worker_fixture},{0x82003000,audio_worker_fixture},{0x82004000,overlap_apc_fixture},{0x82005000,overlap_issuer_fixture}};
            t.expect("replace independent callback mappings",sched->install(newer,5));
            call(0xd,{scratch,0,0,0,0x82001000,scratch+100,0});
            auto quantum_handle=mem.load<uint32_t>(scratch);
            {
                auto hold=rex::thread::global_critical_region::AcquireDirect();
                for(unsigned i=0;i<Exec::quantum*2;++i)sched->checkpoint();
                t.expect("generated scheduling suppressed under global lock",mem.load<uint32_t>(scratch+100)==0);
            }
            call(0x85,{});
            for(unsigned i=0;i<Exec::quantum*2;++i)sched->checkpoint();
            t.expect("generated scheduling suppressed at raised IRQL",mem.load<uint32_t>(scratch+100)==0);
            call(0xb3,{0});
            for(unsigned i=0;i<Exec::quantum;++i)sched->checkpoint();
            t.expect("function entry quantum schedules guest worker",mem.load<uint32_t>(scratch+100)==1);
            call(0xcf,{quantum_handle});
            // Simulate an intra-function generated polling loop: there
            // are no calls to another generated function during the wait.
            mem.store<uint32_t>(scratch+100,0);
            call(0xd,{scratch,0,0,0,0x82001000,scratch+100,0});
            auto loop_handle=mem.load<uint32_t>(scratch);
            k.trace_imports(true);
            auto end=std::chrono::steady_clock::now()+std::chrono::milliseconds(250);
            while(!mem.load<uint32_t>(scratch+100)&&std::chrono::steady_clock::now()<end)
                sched->checkpoint(0x82001004);
            auto snapshot=k.progress_snapshot();
            t.expect("generated loop safe point allows worker progress without function calls",
                mem.load<uint32_t>(scratch+100)==1&&snapshot.site==0x82001004&&snapshot.yields>0);
            k.trace_imports(false);
            call(0xcf,{loop_handle});

            const uint32_t timer=scratch+128,dpc=scratch+192,dpc_result=scratch+256,event_ptr=dpc_result+16;
            auto set_timer=[&](uint16_t ordinal,uint32_t ptr,uint64_t due,uint32_t period_or_dpc,uint32_t dpc_ptr=0){
                PPCContext tc{};k.bind(tc);tc.r3.u64=ptr;tc.r4.u64=due;
                tc.r5.u64=period_or_dpc;tc.r6.u64=dpc_ptr;
                if(!k.dispatch(ordinal,tc))throw std::logic_error("timer dispatch");
                return uint32_t(tc.r3.u64);
            };
            call(0x75,{timer,1,1});
            t.expect("synchronization timer guest layout",mem.load<uint8_t>(timer)==9&&mem.load<uint8_t>(timer+2)==1&&mem.load<uint32_t>(timer+8)==timer+8);
            t.expect("PPC64 negative due time not truncated",set_timer(0xa6,timer,uint64_t(-20000ll),0)==0&&mem.load<uint64_t>(timer+16)==uint64_t(-20000ll));
            start=GuestScheduler::Clock::now();
            t.expect("timer wakes only blocked guest",call(0xb0,{timer,0,0,0,0})==0&&mem.load<uint8_t>(timer+3)==0&&mem.load<uint32_t>(timer+4)==0&&
                GuestScheduler::Clock::now()-start>=std::chrono::microseconds(1000));
            call(0x75,{timer,0,1});
            t.expect("absolute elapsed notification timer",set_timer(0xa6,timer,0,0)==0&&call(0xb0,{timer,0,0,0,0})==0&&mem.load<uint32_t>(timer+4)==1);
            t.expect("rearm clears prior timer signal",set_timer(0xa6,timer,uint64_t(-10000000ll),0)==0&&mem.load<uint32_t>(timer+4)==0);
            t.expect("set existing timer returns prior inserted state",set_timer(0xa6,timer,uint64_t(-10000000ll),0)==1);
            t.expect("cancel active timer and reject duplicate cancel",call(0x54,{timer})==1&&call(0x54,{timer})==0&&mem.load<uint8_t>(timer+3)==0);
            call(0x75,{timer,1,1});
            set_timer(0xa7,timer,uint64_t(-20000ll),2);
            t.expect("periodic timer delivers repeated synchronization signals",call(0xb0,{timer,0,0,0,0})==0&&call(0xb0,{timer,0,0,0,0})==0&&mem.load<uint8_t>(timer+3)==1);
            call(0x54,{timer});

            call(0x70,{event_ptr,1,0});
            call(0x6f,{dpc,0x82002000,dpc_result});
            t.expect("DPC initialized in guest memory",mem.load<uint16_t>(dpc)==19&&mem.load<uint32_t>(dpc+12)==0x82002000&&mem.load<uint32_t>(dpc+16)==dpc_result);
            t.expect("DPC duplicate and removal semantics",call(0x7b,{dpc,11,22})==1&&call(0x7b,{dpc,33,44})==0&&call(0x8e,{dpc})==1&&call(0x8e,{dpc})==0);
            t.expect("DPC callback wakes event at dispatch IRQL",call(0x7b,{dpc,33,44})==1&&call(0xb0,{event_ptr,0,0,0,0})==0&&
                mem.load<uint32_t>(dpc_result)==dpc&&mem.load<uint32_t>(dpc_result+4)==33&&mem.load<uint32_t>(dpc_result+8)==44&&mem.load<uint32_t>(dpc_result+12)==2);
            t.expect("timer DPC wakes a different dispatcher object",set_timer(0xa6,timer,uint64_t(-20000ll),dpc)==0&&
                call(0xb0,{event_ptr,0,0,0,0})==0&&mem.load<uint32_t>(dpc_result+4)==0&&mem.load<uint32_t>(dpc_result+8)==0);

            // Audio fixture: independent PCM planes and callback descriptor.
            const uint32_t samples=scratch+0x10000,ad=scratch+320,client=scratch+352;
            t.expect("audio guest buffer mapped",mem.commit(samples,2*p));
            mem.store<uint32_t>(samples,0x3f800000); // front left = 1
            mem.store<uint32_t>(samples+256*4,0xbf800000); // front right = -1
            mem.store<uint32_t>(samples+4,0x7fc00000); // NaN
            mem.store<uint32_t>(samples+3*256*4+4,0x3f800000); // LFE ignored
            mem.store<uint32_t>(samples+2*256*4+8,0x3f800000); // center
            auto decoded=AudioTransport::decode(mem,samples);
            t.expect("BE planar audio stereo fold and nonfinite guard",decoded[0]>19000&&decoded[0]<19300&&decoded[1]==-decoded[0]&&
                decoded[2]==0&&decoded[3]==0&&decoded[4]>13500&&decoded[4]==decoded[5]);
            t.expect("speaker configuration and unity category gain",call(0x1ff,{ad+8})==0&&mem.load<uint32_t>(ad+8)==0x00010001&&
                call(0x1f8,{0,ad+12})==0&&mem.load<uint32_t>(ad+12)==0x3f800000);
            t.expect("manual audio test sink enabled",k.audio().enable_manual_output());
            mem.store<uint32_t>(ad,0x82003000);mem.store<uint32_t>(ad+4,client);
            mem.store<uint32_t>(client+4,samples);
            t.expect("audio register creates callback guest worker",call(0x1f3,{ad,client})==0);
            auto audio_handle=mem.load<uint32_t>(client);
            for(unsigned i=0;i<AudioTransport::queue_limit+3;++i)k.scheduler().yield();
            t.expect("audio callback fills bounded queue using wrapped context",
                (audio_handle&0xffff0000)==0x41550000&&k.audio().queued(audio_handle)==AudioTransport::queue_limit&&
                mem.load<uint32_t>(client+8)==AudioTransport::queue_limit);
            t.expect("full queue returns backpressure without dropping",call(0x1f5,{audio_handle,samples})==0x800700aa&&k.audio().queued(audio_handle)==AudioTransport::queue_limit);
            auto output=k.audio().mix();
            t.expect("audio mixer outputs actual submitted PCM",output==decoded&&k.audio().queued(audio_handle)==AudioTransport::queue_limit-1);
            t.expect("audio unregister rejects stale handle",call(0x1f4,{audio_handle})==0&&call(0x1f5,{audio_handle,samples})==0x80070057);
            t.expect("audio queue cleared on unregister",k.audio().mix()==AudioTransport::Frame{});
            auto xam=[&](uint16_t id,KernelArgs a){
                KernelObjects::Result r;if(!k.invoke_xam(id,a,r))throw std::runtime_error("XAM fixture import");return r.value;
            };
            const uint32_t ov=scratch+512, ep=scratch+600;
            call(0xd1,{ep,0,0,1});
            auto ev=mem.load<uint32_t>(ep);
            call(0xda,{ev,ep+4,0});auto dupe=mem.load<uint32_t>(ep+4);
            mem.store<uint32_t>(ov+12,ev);mem.store<uint32_t>(ov+16,0x82004000);
            t.expect("overlapped device failure returns pending before completion",
                xam(0x265,{2,ov})==997&&mem.load<uint32_t>(ov)==997&&mem.load<uint32_t>(ov+32)==0);
            t.expect("duplicate in-flight overlapped request rejected",xam(0x265,{2,ov})==87);
            call(0xcf,{ev});
            waiting.r3.u64=dupe;waiting.r4.u64=0;waiting.r5.u64=1;waiting.r6.u64=0;
            t.expect("deferred completion APC on issuing guest thread",
                k.dispatch(0xfd,waiting)&&waiting.r3.u64==0xc0&&mem.load<uint32_t>(ov+32)==1167&&
                mem.load<uint32_t>(ov+36)==0&&mem.load<uint32_t>(ov+40)==ov);
            t.expect("closed original event retained through completion",
                call(0xfd,{dupe,0,0,0})==0&&mem.load<uint32_t>(ov)==1167&&
                mem.load<uint32_t>(ov+24)==0x8007048f);
            call(0xcf,{dupe});
            t.expect("closed completion event rejects request before work",xam(0x265,{2,ov})==6);
            call(0xd1,{ep,0,0,0});ev=mem.load<uint32_t>(ep);
            call(0xd1,{ep+4,0,0,0});auto stack_ev=mem.load<uint32_t>(ep+4);
            mem.store<uint32_t>(ov+12,ev);mem.store<uint32_t>(ov+32,0);mem.store<uint32_t>(ov+44,stack_ev);
            call(0xd,{ep+8,0,0,0,0x82005000,ov,0});auto issuer=mem.load<uint32_t>(ep+8);
            t.expect("overlap issuer exits with request in global and stack storage",
                call(0xfd,{issuer,0,0,0})==0&&call(0xfd,{stack_ev,0,0,0})==0);
            auto issuer_address=k.objects().thread_address(issuer);call(0xcf,{issuer});
            call(0xd,{ep+8,0,0,0,0x82001000,scratch+100,0});
            auto reused=mem.load<uint32_t>(ep+8);
            t.expect("retired issuer callback cannot migrate to reused slot",
                k.objects().thread_address(reused)==issuer_address&&call(0xfd,{ev,0,0,0})==0&&
                mem.load<uint32_t>(ov)==1167&&mem.load<uint32_t>(ov+32)==0&&call(0xfd,{reused,0,0,0})==0);
            call(0xcf,{reused});call(0xcf,{ev});call(0xcf,{stack_ev});

            PPCContext nc{};k.bind(nc);nc.r3.u64=uint64_t(1)<<40;nc.r4.u64=2;
            t.expect("64-bit notification mask dispatch",k.dispatch_xam(0x28a,nc)&&nc.r3.u64!=0);
            auto listener=uint32_t(nc.r3.u64);
            call(0xda,{listener,ep+4,0});auto ldup=mem.load<uint32_t>(ep+4);
            constexpr uint32_t n1=(40u<<25)|(2u<<16)|1,n2=n1+1;
            t.expect("notification filtering and enqueue",
                k.post_notification(1,22)&&k.post_notification((40u<<25)|(3u<<16)|1,33)&&
                k.post_notification(n1,111)&&k.post_notification(n2,222)&&call(0xfd,{listener,0,0,0})==0);
            t.expect("matching notification consumed through duplicate",
                xam(0x28b,{ldup,n2,ep+8,ep+12})==1&&mem.load<uint32_t>(ep+8)==n2&&mem.load<uint32_t>(ep+12)==222);
            t.expect("FIFO notification preserves remaining record",
                xam(0x28b,{listener,0,ep+8,ep+12})==1&&mem.load<uint32_t>(ep+8)==n1&&mem.load<uint32_t>(ep+12)==111);
            mem.store<uint64_t>(ep+16,0);
            t.expect("drained notification listener no longer signals",
                xam(0x28b,{ldup,0,ep+8,ep+12})==0&&mem.load<uint32_t>(ep+8)==0&&
                call(0xfd,{listener,0,0,ep+16})==0x102);
            call(0xcf,{ldup});call(0xcf,{listener});

        }
        {
            auto gm=std::make_unique<GuestMemory>(512*1024);KernelAbi k(*gm);
            XexLayout l{};l.stack_size=8192;l.tls_slots=64;k.bootstrap(l);
            auto call=[&](uint16_t id,KernelArgs a){KernelAbi::Result r;
                if(!k.invoke(id,a,r))throw std::runtime_error("batch ABI fixture import");
                return r.value;};
            auto data=call(0xba,{0,8192,4,0,0xffffffff,0});
            gm->write(data+4095,"abc",3);
            call(0x192,{data+4095,2,data+4097,1,0,0,data+32,20});
            const uint8_t sha_abc[20]={0xa9,0x99,0x3e,0x36,0x47,0x06,0x81,0x6a,0xba,0x3e,0x25,0x71,0x78,0x50,0xc2,0x6c,0x9c,0xd0,0xd8,0x9d};
            t.expect("XeCryptSha actual SHA-1 spans page boundary and buffers",
                !std::memcmp(gm->raw_read(data+32,20),sha_abc,20));
            call(0x192,{0,0,0,0,0,0,data+32,20});
            const uint8_t sha_empty[20]={0xda,0x39,0xa3,0xee,0x5e,0x6b,0x4b,0x0d,0x32,0x55,0xbf,0xef,0x95,0x60,0x18,0x90,0xaf,0xd8,0x07,0x09};
            t.expect("XeCryptSha empty input",!std::memcmp(gm->raw_read(data+32,20),sha_empty,20));
            t.expect("virtual L2 balanced recursive ownership",call(0x6b,{})==0&&call(0x6b,{})==0);
            call(0x6c,{});call(0x6c,{});
            bool unlock_fault=false;try{call(0x6c,{});}catch(const std::runtime_error&){unlock_fault=true;}
            t.expect("virtual L2 rejects unbalanced release",unlock_fault);
            t.expect("title object checks existing object only",call(0x109,{k.thread().kthread})==1&&call(0x109,{0x12345678})==0);
            KernelObjects::Result result;
            t.expect("asynchronous XAM message has real local dispatcher",
                k.invoke_xam(0x1f7,{0xfc,0x58004,0,data+64,4},result)&&result.value==0&&gm->load<uint32_t>(data+64)==1);
            t.expect("XAM unknown app reports invalid argument",
                k.invoke_xam(0x1f7,{0xf0,0x58004,0,data+64,4},result)&&result.value==0x80070057);
            t.expect("headless sign-in preserves actual signed-out state",
                k.invoke_xam(0x2bc,{0,0},result)&&result.value==1223&&k.platform().offline_id()==0);
            t.expect("achievement query reports signed-out absence",
                k.invoke_xam(0x2ee,{0,0,0,0,0,1,data+68,data+72},result)&&result.value==1245);
            bool exit=false;try{k.invoke_xam(0x1a9,{},result);}catch(const KernelAbi::TitleExit&){exit=true;}
            t.expect("title exit is explicit nonreturning transition",exit);
        }
        // XMA and Xenos coexist even before graphics initialization.
        {
            auto gm=std::make_unique<GuestMemory>(512*1024);
            KernelAbi k(*gm);XexLayout l{};l.stack_size=8192;l.tls_slots=64;k.bootstrap(l);
            auto call=[&](uint16_t id,KernelArgs a){KernelAbi::Result r;
                if(!k.invoke(id,a,r))throw std::runtime_error("XMA fixture import");
                return r.value;};
            const uint32_t scratch=call(0xba,{0,4096,4,0,0xffffffff,0});
            constexpr uint32_t mm=XmaDevice::mmio_base;
            gm->mm_store<uint32_t>(mm+0x1804,0x02000000);
            t.expect("XMA worker lock register accepts real guest byte order",gm->mm_load<uint32_t>(mm+0x1804)==0x02000000);
            gm->mm_store<uint32_t>(mm+0x1804,0x03000000);
            t.expect("XMA worker unlock returns to running state",gm->mm_load<uint32_t>(mm+0x1804)==0x03000000);
            t.expect("XMACreateContext returns allocated guest memory",call(0x224,{scratch})==0);
            uint32_t ctx=gm->load<uint32_t>(scratch),phys=call(0xbe,{ctx});
            t.expect("XMA context pool register matches physical mapping",phys==__builtin_bswap32(gm->mm_load<uint32_t>(mm+0x1800)));
            uint32_t mapped=call(0xc2,{2,phys,64,0x404});
            gm->store<uint32_t>(mapped,0x00300009);
            t.expect("MmMapIoSpace aliases live XMA context physical memory",mapped&&gm->load<uint32_t>(ctx)==0x00300009);
            gm->mm_store<uint32_t>(mm+0x1804,0x02000000);
            gm->mm_store<uint32_t>(mm+0x1940,0x01000000);
            t.expect("XMA kicks remain queued while lock is held",gm->mm_load<uint32_t>(mm+0x1940)==0x01000000);
            gm->mm_store<uint32_t>(mm+0x1a40,0x01000000);
            gm->mm_store<uint32_t>(mm+0x1804,0x03000000);
            t.expect("XMA context lock cancels pending work",gm->mm_load<uint32_t>(mm+0x1940)==0);
            gm->mm_store<uint32_t>(mm+0x1a80,0x01000000);
            t.expect("XMA clear invalidates buffers and resets bit cursor",gm->load<uint32_t>(ctx)==9&&gm->load<uint32_t>(ctx+8)==32);
            t.expect("XMA release rejects stale context and zeroes storage",call(0x226,{ctx})==0&&call(0x226,{ctx})!=0&&gm->load<uint32_t>(ctx)==0);
            t.expect("XMA context slot may be reused with clean state",call(0x224,{scratch})==0&&gm->load<uint32_t>(scratch)==ctx);
            auto current=gm->mm_load<uint32_t>(mm+0x1818);
            t.expect("XMA current context index advances",current!=gm->mm_load<uint32_t>(mm+0x1818));
            t.expect("Xenos initializes beside XMA",call(0x1c3,{call(0xbe,{scratch}),3})==0&&
                gm->mm_load<uint32_t>(mm+0x1804)==0x03000000);
            call(0x1dc,{});
            t.expect("Xenos shutdown leaves XMA MMIO installed",gm->mm_load<uint32_t>(mm+0x1804)==0x03000000);
            t.fault("unknown XMA register remains unsupported",FaultCode::mmio,[&]{(void)gm->mm_load<uint32_t>(mm+0x18fc);});
#ifdef VITA_RECOMP_XMA_CODEC
            t.expect("Pinned XMA frame decoder is linked",k.xma().codec_available());
            // Deliberately malformed synthetic frame header (zero length).
            // Validate real decoder context open and error publication, not silence.
            auto buf=call(0xba,{0,4096,4,0,0xffffffff,0}),outbuf=call(0xba,{0,4096,4,0,0xffffffff,0});
            gm->store<uint32_t>(buf,0x04000800);
            gm->store<uint32_t>(ctx,(4u<<22)|(1u<<20)|1);
            gm->store<uint32_t>(ctx+4,(1u<<31)|(3u<<27)|(1u<<20));
            gm->store<uint32_t>(ctx+8,32);
            gm->store<uint32_t>(ctx+20,call(0xbe,{buf}));
            gm->store<uint32_t>(ctx+28,call(0xbe,{outbuf}));
            gm->mm_store<uint32_t>(mm+0x1940,0x01000000);
            t.expect("Malformed compressed input publishes XMA parser error",(gm->load<uint32_t>(ctx+8)>>26)==36);
#endif
        }
        // Independent command transport fixture, no real title command lists.
        {
            auto gm=std::make_unique<GuestMemory>(512*1024);
            KernelAbi k(*gm);XexLayout l{};l.stack_size=8192;l.tls_slots=64;k.bootstrap(l);
            auto call=[&](uint16_t id,KernelArgs a){KernelAbi::Result r;
                if(!k.invoke(id,a,r))throw std::runtime_error("GPU fixture import");
                return r.value;};
            auto virt=call(0xba,{0,4096,4,0,0xffffffff,0});
            auto phys=call(0xbe,{virt});
            auto& gpu=k.gpu();
            t.expect("VdInitializeRingBuffer creates actual transport",call(0x1c3,{phys,3})==0&&gpu.active());
            t.expect("VdEnableRingBufferRPtrWriteBack maps physical word",call(0x1b6,{phys+0x80,2})==0&&gm->load<uint32_t>(virt+0x80)==0);
            auto type0=[](uint32_t reg,uint32_t n){return ((n-1)<<16)|reg;};
            auto type3=[](uint32_t op,uint32_t n){return 0xc0000000u|((n-1)<<16)|(op<<8);};
            auto put=[&](uint32_t offset,std::initializer_list<uint32_t> values){
                for(auto v:values){gm->store<uint32_t>(virt+(offset++%16)*4,v);}
            };
            auto reg=[&](uint32_t index){uint32_t value=0;if(!gpu.read_register(index,value))throw std::logic_error("GPU register not valid");return value;};
            constexpr uint32_t mmio=GpuRing::mmio_base;
            uint32_t missing_reset=0;
            t.expect("CPU reads reset register bank without marking draw state initialized",
                gm->mm_load<uint32_t>(mmio+4*0x2000)==0&&!gpu.read_register(0x2000,missing_reset));
            t.fault("outside GPU register aperture rejected",FaultCode::mmio,[&]{(void)gm->mm_load<uint32_t>(mmio+0x10000);});
            put(0,{type0(0x2000,2),0x11223344,0xbbccddaa,0x40000000u|(0x151u<<11)|0x150u,0x1234,0x5678,0x80000000u,type3(0x10,1),0});
            gm->mm_store<uint32_t>(mmio+4*GpuRing::reg_write,9);
            t.expect("MMIO submission consumes type 0/1/2 and NOP packets",gpu.read_pointer()==9&&reg(0x2000)==0x11223344&&reg(0x2001)==0xbbccddaa&&reg(0x150)==0x1234&&reg(0x151)==0x5678);
            t.expect("real big endian read pointer writeback and MMIO register",gm->load<uint32_t>(virt+0x80)==9&&gm->mm_load<uint32_t>(mmio+4*GpuRing::reg_read)==9);
            put(9,{type0(0x2010,2),0xaaaa});gpu.submit(11);
            uint32_t missing=0;
            t.expect("incomplete ring packet cannot partially mutate registers",gpu.pump().state==GpuRing::State::incomplete&&gpu.read_pointer()==9&&!gpu.read_register(0x2010,missing));
            put(11,{0xbbbb});gpu.submit(12);
            t.expect("completed packet resumes exact cursor",gpu.pump().state==GpuRing::State::idle&&reg(0x2010)==0xaaaa&&reg(0x2011)==0xbbbb&&gpu.read_pointer()==12);
            put(12,{type3(0x10,2),0,0,type0(0x2020,1),0x76543210});gpu.submit(1);
            t.expect("ring packet wraps across last dword",gpu.pump().state==GpuRing::State::idle&&gpu.read_pointer()==1&&reg(0x2020)==0x76543210);
            gm->store<uint32_t>(virt+0x100,1);
            put(1,{type3(0x3c,5),0x13,(phys+0x100)|2,0x12345678,0xffffffff,0});
            gpu.submit(7);
            t.expect("GPU memory WAIT blocks without consuming or spinning",gpu.pump().state==GpuRing::State::blocked&&gpu.read_pointer()==1&&gm->load<uint32_t>(virt+0x80)==1);
            gm->store<uint32_t>(virt+0x100,0x12345678);
            {
                auto hold=rex::thread::global_critical_region::AcquireDirect();
                k.checkpoint();
                t.expect("GPU hardware progresses during a guest critical region without guest switch",
                    gpu.read_pointer()==7&&gm->load<uint32_t>(virt+0x80)==7);
            }
            k.scheduler().yield();
            t.expect("scheduler respects completed GPU memory WAIT",gpu.read_pointer()==7&&gm->load<uint32_t>(virt+0x80)==7);
            const uint32_t words[]={type0(0x1030,1),0xabcde123,type3(0x21,3),0x1030,0xff00ffff,0x00550000,
                                    type3(0x3e,2),0x1030,(phys+0x104)|2};
            for(unsigned i=0;i<9;++i)gm->store<uint32_t>(virt+0x200+i*4,words[i]);
            put(7,{type3(0x3f,2),phys+0x200,9});gpu.submit(10);
            t.expect("indirect buffer suspends parent cursor under command budget",gpu.pump(3).state==GpuRing::State::budget&&gpu.read_pointer()==7);
            t.expect("indirect register RMW and register-to-memory execute before parent completion",gpu.pump().state==GpuRing::State::idle&&gpu.read_pointer()==10&&
                reg(0x1030)==0xab55e123&&gm->load<uint32_t>(virt+0x104)==0xab55e123);
            put(10,{type3(0x3d,3),(phys+0x108),0x11223344,0xaabbccdd});gpu.submit(14);
            t.expect("GPU memory write endian modes and consecutive dwords",gpu.pump().state==GpuRing::State::idle&&
                gm->load<uint32_t>(virt+0x108)==0x44332211&&gm->load<uint32_t>(virt+0x10c)==0xddccbbaa);
            put(14,{type3(0x22,1),0});gpu.submit(0);
            t.expect("unsupported draw packet remains unacknowledged",gpu.pump().state==GpuRing::State::unsupported&&
                gpu.read_pointer()==14&&gm->load<uint32_t>(virt+0x80)==14);
            call(0xbd,{0,virt});
            bool stale=false;try{gpu.pump();}catch(const std::invalid_argument&){stale=true;}
            t.expect("freed physical ring backing cannot be consumed",stale);
        }
        // Startup GPU ABI and ME initialization, independent synthetic packet.
        {
            auto gm=std::make_unique<GuestMemory>(512*1024);
            KernelAbi k(*gm);XexLayout l{};l.stack_size=8192;l.tls_slots=64;k.bootstrap(l);
            struct Sink:GpuRing::DrawSink{
                bool ready=false;
                bool draw(const GpuRing&,const GpuRing::DrawPacket&)override{return false;}
                bool complete()const noexcept override{return ready;}
            } sink;
            auto call=[&](uint16_t id,KernelArgs a){KernelAbi::Result r;
                if(!k.invoke(id,a,r))throw std::runtime_error("GPU startup fixture import");
                return r.value;};
            auto v=call(0xba,{0,4096,4,0,0xffffffff,0}),p=call(0xbe,{v});
            auto& gpu=k.gpu();sink.ready=true;gpu.set_draw_sink(&sink);
            t.expect("GPU engines and HSIO require real sink",call(0x1c2,{})==1&&call(0x1c6,{})==1);
            call(0x1c3,{p,3});call(0x1b6,{p+128,2});
            t.expect("virtual micro-engine program counter initial value",
                gm->mm_load<uint32_t>(GpuRing::mmio_base+4*0x44b)==0);
            gm->store<uint32_t>(v,0xc0014800);gm->store<uint32_t>(v+4,0x1234);gm->store<uint32_t>(v+8,0x5678);
            t.expect("ME init verifier checks packet framing",
                call(0x1df,{v,3})==0&&call(0x1df,{v,2})==0xc000000d);
            sink.ready=false;gpu.submit(3);
            t.expect("ME init waits for backend and does not consume early",
                gpu.pump().state==GpuRing::State::blocked&&gpu.read_pointer()==0&&gpu.micro_engine_config().empty());
            sink.ready=true;
            t.expect("ME init retains actual payload and acknowledges ring",
                gpu.pump().state==GpuRing::State::idle&&gpu.micro_engine_config()==std::vector<uint32_t>{0x1234,0x5678}
                &&gm->load<uint32_t>(v+128)==3);
            t.expect("virtual 960x544 viewport status",gm->mm_load<uint32_t>(GpuRing::mmio_base+4*0x1961)==((960u<<16)|544));
            gpu.set_vblank(true);
            t.expect("vblank status is latched only during display IRQ",gm->mm_load<uint32_t>(GpuRing::mmio_base+4*0x1951)==1);
            gpu.set_vblank(false);
            t.expect("vblank status clears after display IRQ",gm->mm_load<uint32_t>(GpuRing::mmio_base+4*0x1951)==0);
            call(0x1dc,{});
            t.expect("GPU shutdown clears initialization",!gpu.active()&&gpu.micro_engine_config().empty());
            // GPU scratch writeback and COHER_STATUS_HOST are ordered
            // register side effects, not inert shadow words.
            call(0x1c3,{p,6});call(0x1b6,{p+0x400,6});
            auto type0=[](uint32_t r,uint32_t n){return r|((n-1)<<16);};
            auto type3=[](uint32_t op,uint32_t n){return 0xc0000000u|((n-1)<<16)|(op<<8);};
            auto append=[&](std::initializer_list<uint32_t> w){
                auto at=gpu.write_pointer();
                for(auto word:w){gm->store<uint32_t>(v+4*at,word);at=(at+1)%128;}
                gpu.submit(at);
            };
            auto reg=[&](uint32_t r){uint32_t value=0;if(!gpu.read_register(r,value))throw std::logic_error("scratch reg");return value;};
            append({type0(0x1dc,2),0x81,p+0x500,
                type0(0x578,1),0x12345678,
                type3(0x3c,5),0x13,(p+0x500)|2,0x12345678,0xffffffff,0});
            sink.ready=false;
            t.expect("scratch fence waits for older GPU work before register or RAM mutation",
                gpu.pump().state==GpuRing::State::blocked&&gpu.read_pointer()==3&&reg(0x578)==0&&
                gm->load<uint32_t>(v+0x500)==0&&gm->load<uint32_t>(v+0x400)==3);
            sink.ready=true;
            t.expect("scratch writeback unblocks dependent WAIT immediately",
                gpu.pump().state==GpuRing::State::idle&&reg(0x578)==0x12345678&&
                gm->load<uint32_t>(v+0x500)==0x12345678&&gpu.read_pointer()==11);
            append({0x40000000u|(0x150u<<11)|0x57fu,0xaabbccdd,0x42,
                    type3(0x21,3),0x578,0xffff0000,0x99,
                    type3(0x55,2),0x578,0x13579bdf,
                    type3(0x45,6),7,0x150,0,0,0x57f,0xabcdef12});
            t.expect("type 1, RMW, SET_CONSTANT2 and COND_WRITE share scratch writeback semantics",
                gpu.pump().state==GpuRing::State::idle&&reg(0x578)==0x13579bdf&&reg(0x57f)==0xabcdef12&&
                gm->load<uint32_t>(v+0x500)==0x13579bdf&&gm->load<uint32_t>(v+0x51c)==0xabcdef12);
            append({type0(0x1dc,1),0,type0(0x578,1),0x55});
            t.expect("masked off scratch register never modifies guest RAM",
                gpu.pump().state==GpuRing::State::idle&&reg(0x578)==0x55&&gm->load<uint32_t>(v+0x500)==0x13579bdf);
            append({type0(0xa2f,3),0x20,p+0x500,0x03000000,
                type3(0x3c,5),3,0xa31,0,0x80000000u,0});
            sink.ready=false;
            t.expect("cache coherency remains busy until ordered raster work retires",
                gpu.pump().state==GpuRing::State::blocked&&reg(0xa31)==0x83000000u&&
                gpu.wait_status().address==0xa31&&gpu.wait_status().mask==0x80000000u);
            sink.ready=true;
            t.expect("coherency barrier retires then clears status before comparison",
                gpu.pump().state==GpuRing::State::idle&&reg(0xa31)==0);
            append({type3(0x3c,5),0x13,(p+0x504)|2,7,0xff,0});
            t.expect("blocked memory waits expose actual operand without retiring",
                gpu.pump().state==GpuRing::State::blocked&&gpu.wait_status().header==type3(0x3c,5)&&
                gpu.wait_status().value==0&&gpu.wait_status().reference==7);
            gm->store<uint32_t>(v+0x504,7);
            t.expect("externally satisfied fence resumes without synthetic success",
                gpu.pump().state==GpuRing::State::idle&&gpu.wait_status().state==GpuRing::State::idle);
            gpu.set_vblank(true);gpu.set_vblank(false);gpu.set_vblank(true);gpu.set_vblank(false);
            append({type3(0x58,3),0x80000002u,(p+0x508)|2,0xdeadbeef});
            t.expect("EVENT_WRITE_SHD counter writes actual vblank count",
                gpu.pump().state==GpuRing::State::idle&&gm->load<uint32_t>(v+0x508)==2);
            // Registered source-1 callback retains the exact CPU mask order;
            // source-0 vblank gives the wait a real high interrupt level.
            call(0x1c2,{});
            std::vector<uint8_t> cpus;bool cpu_state=true,vblank_seen=false;
            k.thread_runner([](uint32_t n){return n==0x1234;},[&](uint32_t,const std::array<uint32_t,4>& a){
                const auto& thread=k.thread();
                cpu_state&=a[1]==0x2345&&gm->load<uint8_t>(thread.kthread+0xbf)==thread.active_cpu&&
                    gm->load<uint8_t>(thread.pcr+0x10c)==thread.active_cpu&&
                    gm->load<uint32_t>(thread.pcr+0x110)==(1u<<thread.active_cpu)&&gm->load<uint8_t>(thread.pcr+0x18)==2;
                if(a[0]==1)cpus.push_back(uint8_t(thread.active_cpu));
                if(a[0]==0)vblank_seen=true;
                return 0u;
            });
            call(0x1d5,{0x1234,0x2345});
            append({type3(0x54,1),0x24,type3(0x3c,5),3,0x1951,1,1,0});
            gpu.pump();
            auto deadline=GuestScheduler::Clock::now()+std::chrono::milliseconds(200);
            k.scheduler().wait([&]()->std::optional<uint32_t>{
                if(cpus.size()==2&&vblank_seen&&!gpu.pending())return 0u;
                return {};
            },deadline);
            t.expect("ordered IRQ CPU masks and vblank wait resolve through real guest callback scheduling",
                cpus==std::vector<uint8_t>{2,5}&&cpu_state&&vblank_seen&&!gpu.pending());
            call(0x1d5,{0,0});k.scheduler().yield();
            // Rejected multi-register packet cannot mutate preceding words.
            append({type0(0x1dc,2),1,p,type0(0x578,2),1,2});
            t.expect("scratch destination may not overlap active command ring",
                gpu.pump().state==GpuRing::State::unsupported&&reg(0x578)==0x55);
        }
        // Reservation and per-thread TLS semantics needed by actual imports.
        auto vm_mem=std::make_unique<GuestMemory>(4*p);
        VirtualArena arena(*vm_mem,0x10000,0x50000);
        auto vm=arena.reserve(1);
        t.expect("virtual reserve has no backing and 64 KiB granularity",vm==0x10000&&vm_mem->committed_bytes()==0);
        t.expect("fixed reserve overlap rejected",arena.reserve(65536,vm)==0);
        auto upper=arena.reserve(4096,0,true);
        t.expect("top-down reserve",upper==0x40000);
        t.expect("commit a subset",arena.commit(vm+4096,2*p)&&vm_mem->committed_bytes()==2*p);
        vm_mem->store<uint32_t>(vm+4096,0x42);
        t.expect("recommit preserves data",arena.commit(vm+4096,p)&&vm_mem->load<uint32_t>(vm+4096)==0x42);
        VirtualArena::Query q{};
        t.expect("query coalesced committed pages",arena.query(vm+4096,q)&&q.bytes==2*p&&q.state==VirtualArena::PageState::read_write);
        t.expect("commit separate reservation",arena.commit(upper,p,false));
        t.expect("budget rollback across existing committed ranges",!arena.commit(vm,4*p)&&vm_mem->committed_bytes()==3*p);
        t.fault("rollback leaves page unmapped",FaultCode::unmapped,[&]{vm_mem->load<uint32_t>(vm);});
        t.expect("decommit subset",arena.decommit(vm+4096,2*p)&&vm_mem->committed_bytes()==p);
        t.expect("release reserved region and read-only backing",arena.release(vm)&&arena.release(upper)&&vm_mem->committed_bytes()==0);
        {
            constexpr uint32_t gran=65536;
            auto backing=std::make_unique<GuestMemory>(3*gran);
            VirtualArena heap(*backing,0x40000000,0x40100000,gran);
            auto base=heap.reserve(3*gran);
            t.expect("large-page commit allocates independently reclaimable backing",base&&heap.commit(base,3*gran)&&backing->committed_bytes()==3*gran);
            backing->store<uint64_t>(base+gran-4,0x1122334455667788ull);
            backing->check_write(base+gran-4,8,4);
            t.expect("multi-block VM accepts crossing guest stores",backing->load<uint64_t>(base+gran-4)==0x1122334455667788ull);
            t.expect("partial decommit returns pooled slot",heap.decommit(base+gran,gran)&&backing->committed_bytes()==2*gran&&backing->load<uint32_t>(base+gran-4)==0x11223344&&backing->backing_stats().retained==3*gran&&backing->backing_stats().available==gran);
            t.expect("recommit reuses zeroed pooled storage",heap.commit(base+gran,gran)&&backing->load<uint32_t>(base+gran)==0&&backing->backing_stats().retained==3*gran&&backing->backing_stats().available==0);
            t.expect("recommit changes protection without erasing bytes",heap.commit(base,gran,false)&&backing->load<uint32_t>(base+gran-4)==0x11223344);
            t.fault("recommitted protection is enforced",FaultCode::protection,[&]{backing->store<uint32_t>(base,1);});
            t.expect("decommit and release all reclaimable chunks",heap.release(base)&&backing->committed_bytes()==0&&backing->backing_stats().retained==0);
            // A slot with a surviving alias must not be reused prematurely.
            t.expect("commit pooled backing for alias lifetime",backing->commit_chunked(0x40000000,3*gran));
            backing->store<uint32_t>(0x40010000,0xabcdef01);
            t.expect("alias pooled slice",backing->alias(0x90000000,0x40010000,gran,true));
            t.expect("original unmap preserves aliased slot",backing->unmap(0x40010000,gran)&&backing->backing_stats().available==0&&backing->load<uint32_t>(0x90000000)==0xabcdef01);
            t.expect("last alias releases slot",backing->unmap(0x90000000,gran)&&backing->backing_stats().available==gran);
            t.expect("new address reuses slot without stale contents",backing->commit_chunked(0x40100000,gran)&&backing->load<uint32_t>(0x40100000)==0&&backing->backing_stats().retained==3*gran);
            t.expect("pool released after all aliases and slots removed",backing->unmap(0x40000000,gran)&&backing->unmap(0x40020000,gran)&&backing->unmap(0x40100000,gran)&&backing->backing_stats().retained==0);
        }
#ifndef __vita__
        {
            // Reproduce the actual startup-sized allocation pressure, but
            // with synthetic guest pages only: 99.5 MiB live backing and
            // the 150 MiB commit-only large-page CRT request.
            constexpr size_t mib=1024*1024,prior=104337408;
            constexpr uint32_t gran=65536,scratch=0x82000000;
            auto mem=std::make_unique<GuestMemory>(256*mib);
            mem->commit(scratch,p);
            KernelAbi k(*mem);XexLayout layout{};
            layout.image.entry=0x82001000;layout.stack_size=2*p;layout.tls_slots=64;
            k.bootstrap(layout);
            t.expect("startup pressure synthetic committed backing",mem->commit(0x90000000,prior-mem->committed_bytes())&&mem->committed_bytes()==prior);
            auto call=[&](uint16_t id,KernelArgs a){KernelAbi::Result r;if(!k.invoke(id,a,r))throw std::runtime_error("startup heap fixture import");return r.value;};
            const uint32_t bp=scratch+32,sp=scratch+36;
            mem->store<uint32_t>(bp,0);mem->store<uint32_t>(sp,0x09600430);
            k.trace_imports(true);
            auto begin=std::chrono::steady_clock::now();
            auto rc=call(0xcc,{bp,sp,0x60801000,4,0});
            auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-begin).count();
            auto base=mem->load<uint32_t>(bp),size=mem->load<uint32_t>(sp);
            auto stats=mem->backing_stats();
            t.expect("150 MiB CRT request succeeds on first attempt",rc==0&&size==0x09610000&&mem->committed_bytes()==prior+size);
            t.expect("large virtual heap uses bounded backing segments",stats.segments<40&&stats.retained==mem->committed_bytes()&&stats.available==0);
            t.print("BULK VM startup request elapsed=%u ms bytes=%u segments=%u\n",unsigned(elapsed),size,unsigned(stats.segments));
            mem->store<uint32_t>(base,0xdeadbeef);mem->store<uint32_t>(base+size-4,0xaabbccdd);
            t.expect("full span writable at both ends",mem->load<uint32_t>(base)==0xdeadbeef&&mem->load<uint32_t>(base+size-4)==0xaabbccdd);
            mem->store<uint32_t>(bp,base+gran);mem->store<uint32_t>(sp,gran);
            t.expect("large heap reusable decommit",call(0xdc,{bp,sp,0x4000,0})==0&&mem->backing_stats().available==gran);
            mem->store<uint32_t>(bp,0);mem->store<uint32_t>(sp,gran);
            t.expect("reuses decommitted capacity across reservation",call(0xcc,{bp,sp,0x60801000,4,0})==0&&mem->backing_stats().retained==stats.retained&&mem->load<uint32_t>(mem->load<uint32_t>(bp))==0);
            auto extra=mem->load<uint32_t>(bp);
            mem->store<uint32_t>(bp,base);mem->store<uint32_t>(sp,0);
            t.expect("release initial heap leaves other reservation mapped",call(0xdc,{bp,sp,0x8000,0})==0&&mem->committed_bytes()==prior+gran&&mem->load<uint32_t>(extra)==0);
            mem->store<uint32_t>(bp,extra);mem->store<uint32_t>(sp,0);
            t.expect("final release returns backing to prior level",call(0xdc,{bp,sp,0x8000,0})==0&&mem->backing_stats().retained==prior&&mem->committed_bytes()==prior);
        }
#endif
        {
            auto km=std::make_unique<GuestMemory>(256*p);
            const uint32_t scratch=0x82000000;
            km->commit(scratch,p);
            km->store<uint32_t>(scratch,0xabcdef01);
            XexLayout layout{};
            layout.image.entry=0x82001000;layout.stack_size=2*p;layout.tls_slots=64;
            layout.tls_raw_address=scratch;layout.tls_raw_size=4;layout.tls_data_size=16;
            KernelAbi kernel(*km);
            auto th=kernel.bootstrap(layout);
            PPCContext kc{};kernel.bind(kc);
#ifdef VITA_RECOMP_REAL_CONTEXT
            auto expected_csr=kc.fpscr.getcsr();
            PPCFPSCRRegister::Platform::InitHostExceptions(expected_csr);
            t.expect("fresh guest context seeds host FP policy",kc.fpscr.csr==expected_csr);
#endif
            t.expect("PPC r13 PCR and stack binding",kc.r13.u64==th.pcr&&kc.r1.u64==th.stack.sp&&!(kc.r1.u64&15));
            t.expect("PCR and KTHREAD guest pointers",km->load<uint32_t>(th.pcr)==th.tls&&
                km->load<uint32_t>(th.pcr+0x100)==th.kthread&&km->load<uint32_t>(th.kthread+0x68)==th.dynamic_tls&&
                km->load<uint32_t>(th.kthread+0x150)==layout.image.entry);
            t.expect("static TLS initialization",km->load<uint32_t>(th.tls)==0xabcdef01&&
                km->load<uint32_t>(th.tls+4)==0&&th.dynamic_tls==th.tls+16);
            t.expect("host pointers not exposed",km->load<uint64_t>(th.pcr+0x38)==0);
            auto call=[&](uint16_t id,uint32_t a=0,uint32_t b=0,uint32_t c=0,uint32_t d=0,uint32_t e=0,uint32_t f=0){
                kc.r3.u64=a;kc.r4.u64=b;kc.r5.u64=c;kc.r6.u64=d;kc.r7.u64=e;kc.r8.u64=f;
                if(!kernel.dispatch(id,kc))throw std::runtime_error("unexpected unimplemented test ordinal");
                return uint32_t(kc.r3.u64);
            };
            t.expect("unknown import does not mutate PPC context",!kernel.dispatch(0xffff,kc)&&kc.r13.u64==th.pcr);
            {
                const uint32_t fmt=scratch+0x800,output=scratch+0xa00,vaargs=scratch+0xb00,txt=scratch+0xc00;
                auto write_ascii=[&](uint32_t p,const char* text){km->write(p,text,std::strlen(text)+1);};
                auto write_wide=[&](uint32_t p,const std::u16string& text){
                    for(size_t i=0;i<=text.size();++i)km->store<uint16_t>(p+uint32_t(i*2),i<text.size()?uint16_t(text[i]):0);
                };
                auto wide_equals=[&](uint32_t p,const std::u16string& v){
                    for(size_t i=0;i<=v.size();++i)if(km->load<uint16_t>(p+uint32_t(i*2))!=(i<v.size()?uint16_t(v[i]):0))return false;
                    return true;
                };
                auto run=[&](uint16_t id,std::array<uint64_t,8> r){
                    kc.r3.u64=r[0];kc.r4.u64=r[1];kc.r5.u64=r[2];kc.r6.u64=r[3];
                    kc.r7.u64=r[4];kc.r8.u64=r[5];kc.r9.u64=r[6];kc.r10.u64=r[7];
                    if(!kernel.dispatch(id,kc))throw std::logic_error("format import missing");
                    return kc.r3.u64;
                };
                write_ascii(fmt,"%s %08X %I64d %.2f %%");
                write_ascii(txt,"guest");
                uint64_t d;double val=1.25;std::memcpy(&d,&val,8);
                const std::string expected="guest 000000AF -4294967297 1.25 %";
                t.expect("guest printf type-safe integer, float and string formatting",
                    run(0x13b,{output,fmt,txt,0xaf,uint64_t(-4294967297ll),d})==expected.size()&&
                    km->read_string(output,expected.size()+1)==expected+std::string(1,'\0'));
                write_ascii(fmt,"%d %d %d %d %d %d %I64X %d");
                auto old_sp=kc.r1.u64;kc.r1.u64=th.stack.sp-0x100;
                km->store<uint64_t>(uint32_t(kc.r1.u64)+0x50,0x123456789abcdef0ull);
                km->store<uint64_t>(uint32_t(kc.r1.u64)+0x58,8);
                const std::string slots="1 2 3 4 5 6 123456789ABCDEF0 8";
                t.expect("PPC64 variadic stack slots preserve both halves",run(0x13b,{output,fmt,1,2,3,4,5,6})==slots.size()&&
                    km->read_string(output,slots.size())==slots);
                kc.r1.u64=old_sp;
                write_ascii(fmt,"%*.*s:%hhd:%hu:%p");
                km->store<uint64_t>(vaargs,uint64_t(-6ll));km->store<uint64_t>(vaargs+8,3);km->store<uint64_t>(vaargs+16,txt);
                km->store<uint64_t>(vaargs+24,255);km->store<uint64_t>(vaargs+32,65535);km->store<uint64_t>(vaargs+40,0x123);
                const std::string vs="gue   :-1:65535:00000123";
                t.expect("va_list BE slots, dynamic width/precision and guest pointer width",run(0x14e,{output,fmt,vaargs})==vs.size()&&km->read_string(output,vs.size())==vs);
                write_ascii(fmt,"abcdef");
                km->store<uint8_t>(output+4,0xa5);
                t.expect("bounded snprintf truncates without overwriting sentinel",run(0x13a,{output,4,fmt})==UINT64_MAX&&km->read_string(output,4)=="abcd"&&km->load<uint8_t>(output+4)==0xa5);
                t.expect("vsnprintf returns required count on truncation",run(0x14d,{output,4,fmt,vaargs})==6&&km->read_string(output,4)=="abcd"&&km->load<uint8_t>(output+4)==0xa5);
                t.expect("exact-width snprintf result is not NUL-terminated",run(0x13a,{output,6,fmt})==6&&km->read_string(output,6)=="abcdef");
                t.expect("bounded successful snprintf is terminated",run(0x13a,{output,7,fmt})==6&&km->load<uint8_t>(output+6)==0);
                write_wide(fmt,u"%s %S %04x");
                write_wide(txt,u"\u03a9");
                const uint32_t narrow=txt+32;write_ascii(narrow,"ok");
                km->store<uint64_t>(vaargs,txt);km->store<uint64_t>(vaargs+8,narrow);km->store<uint64_t>(vaargs+16,42);
                const std::u16string w=u"\u03a9 ok 002a";
                t.expect("UTF16 wide format and mixed-width strings",run(0x151,{output,fmt,vaargs})==w.size()&&wide_equals(output,w));
                t.expect("wide count uses UTF16 units",run(0x14f,{fmt,vaargs})==w.size());
                write_ascii(fmt,"%n");
                km->store<uint32_t>(txt,0xdeadbeef);
                t.expect("printf rejects unsupported percent-n without arbitrary write",run(0x13b,{output,fmt,txt})==UINT64_MAX&&km->load<uint32_t>(txt)==0xdeadbeef&&km->load<uint8_t>(output)==0);
                write_ascii(fmt,"%999999999s");
                t.expect("format rejects excessive field width",run(0x13b,{output,fmt,txt})==UINT64_MAX);
                write_ascii(fmt,"%I64d");
                t.expect("signed minimum full precision",run(0x13b,{output,fmt,0x8000000000000000ull})==20&&km->read_string(output,20)=="-9223372036854775808");
            }
            t.expect("guest TLS allocate and set",call(0x152)==0&&call(0x155,0,0x12345678)==1&&
                km->load<uint32_t>(th.dynamic_tls)==0x12345678&&call(0x154,0)==0x12345678);
            t.expect("guest TLS free and reuse",call(0x153,0)==1&&call(0x152)==0&&call(0x154,0)==0&&call(0x155,64,1)==0);
            t.expect("native system time and frequency",call(0x83)==50000000&&call(0x84,scratch+16)==scratch+16&&
                km->load<uint64_t>(scratch+16)>116444736000000000ull);
            uint32_t bp=scratch+32,sp=scratch+36;
            km->store<uint32_t>(bp,0);km->store<uint32_t>(sp,4096);
            size_t before=km->committed_bytes();
            t.expect("NtAllocateVirtualMemory reserve only",call(0xcc,bp,sp,0x2000,4)==0&&km->committed_bytes()==before&&
                km->load<uint32_t>(sp)==65536);
            uint32_t va=km->load<uint32_t>(bp);
            km->store<uint32_t>(sp,p);
            t.expect("NtAllocateVirtualMemory fixed commit",call(0xcc,bp,sp,0x1000,4)==0&&km->committed_bytes()==before+p);
            t.expect("NtQueryVirtualMemory reports committed extent",call(0xee,va,scratch+64,0)==0&&
                km->load<uint32_t>(scratch+64)==va&&km->load<uint32_t>(scratch+80)==0x1000&&km->load<uint32_t>(scratch+76)==p);
            call(0x126,va,16,0x11223344);
            t.expect("RtlFillMemoryUlong endian and compare",km->load<uint32_t>(va+12)==0x11223344&&call(0x11b,va,16,0x11223344)==4);
            km->store<uint32_t>(sp,p);
            t.expect("NtFreeVirtualMemory decommit",call(0xdc,bp,sp,0x4000)==0&&km->committed_bytes()==before);
            km->store<uint32_t>(sp,0);
            t.expect("NtFreeVirtualMemory release",call(0xdc,bp,sp,0x8000)==0&&km->load<uint32_t>(sp)==65536);
            km->store<uint32_t>(bp,0);km->store<uint32_t>(sp,1024*1024);
            t.expect("CRT heap large-page reserve",call(0xcc,bp,sp,0x60002000,4)==0&&
                km->load<uint32_t>(bp)>=0x40000000&&km->load<uint32_t>(bp)<0x60000000&&
                km->load<uint32_t>(sp)==1024*1024&&km->committed_bytes()==before);
            auto heap=km->load<uint32_t>(bp);
            km->store<uint32_t>(sp,4096);
            t.expect("CRT heap large-page commit",call(0xcc,bp,sp,0x60001000,4)==0&&
                km->load<uint32_t>(sp)==65536&&km->committed_bytes()==before+65536&&km->load<uint32_t>(heap+65532)==0);
            km->store<uint32_t>(heap+32768,0xdeadbeef);
            km->store<uint32_t>(bp,heap+32768);km->store<uint32_t>(sp,4);
            t.expect("fixed heap commit follows address page size and preserves contents",call(0xcc,bp,sp,0x1000,4)==0&&
                km->load<uint32_t>(bp)==heap&&km->load<uint32_t>(sp)==65536&&km->load<uint32_t>(heap+32768)==0xdeadbeef);
            t.expect("large heap extent query",call(0xee,heap+32768,scratch+64,0)==0&&
                km->load<uint32_t>(scratch+64)==heap&&km->load<uint32_t>(scratch+76)==65536&&
                km->load<uint32_t>(scratch+80)==0x1000&&call(0xc5,heap)==1024*1024);
            km->store<uint32_t>(bp,heap+32768);km->store<uint32_t>(sp,4);
            t.expect("large heap partial decommit rounds full page",call(0xdc,bp,sp,0x4000)==0&&
                km->load<uint32_t>(bp)==heap&&km->load<uint32_t>(sp)==65536&&km->committed_bytes()==before);
            km->store<uint32_t>(sp,0);
            t.expect("release CRT heap reservation",call(0xdc,bp,sp,0x8000)==0&&
                km->load<uint32_t>(sp)==1024*1024&&km->committed_bytes()==before);
            // Fixed commit on a previously unused virtual address reserves it;
            // debug-memory is a devkit hint rather than rejection.
            km->store<uint32_t>(bp,0x40101234);km->store<uint32_t>(sp,p);
            t.expect("fixed CRT commit-only with debug hint",call(0xcc,bp,sp,0x60801000,4,1)==0&&
                km->load<uint32_t>(bp)==0x40100000&&km->load<uint32_t>(sp)==65536&&km->committed_bytes()==before+65536);
            km->store<uint32_t>(sp,0);
            t.expect("release implicit reservation",call(0xdc,bp,sp,0x8000)==0&&km->committed_bytes()==before);
            km->store<uint32_t>(bp,0);km->store<uint32_t>(sp,0x70000000);
            t.expect("oversize CRT request fails without changing in/out words",call(0xcc,bp,sp,0x60801000,4)==0xc0000017&&
                km->load<uint32_t>(bp)==0&&km->load<uint32_t>(sp)==0x70000000&&km->committed_bytes()==before);
            uint32_t pa=call(0xba,0,p,4,0,0xffffffff,0);
            uint32_t phys=call(0xbe,pa);
            t.expect("MmAllocatePhysicalMemoryEx physical translation",pa>=0xe0000000&&phys==pa-0xe0000000+4096&&call(0xc5,pa)==p);
            km->store<uint32_t>(pa,0x55667788);
            t.expect("physical allocations share A C E backing",km->load<uint32_t>(0xa0000000+phys)==0x55667788&&
                km->load<uint32_t>(0xc0000000+phys)==0x55667788&&km->committed_bytes()==before+p);
            uint32_t large=call(0xba,0,p,0x20000002,0x10000,0x2ffff,65536);
            t.expect("physical 64 KiB constrained readonly allocation",large>=0xa0010000&&large<=0xa0020000&&call(0xc4,large)==2);
            t.fault("readonly physical aliases",FaultCode::protection,[&]{km->store<uint32_t>(0xc0000000+call(0xbe,large),1);});
            call(0xbd,0,pa);call(0xbd,0,large);
            t.expect("physical release invalidates all views",km->committed_bytes()==before&&call(0xbe,pa)==0);
            km->write(scratch+128,"abc",4);call(0x12c,scratch+144,scratch+128);
            t.expect("RtlInitAnsiString guest descriptor",km->load<uint16_t>(scratch+144)==3&&
                km->load<uint16_t>(scratch+146)==4&&km->load<uint32_t>(scratch+148)==scratch+128);
            // Kernel object and pool semantics execute on both Linux and Vita.
            uint32_t out=scratch+256,prev=scratch+260,time=scratch+264;
            auto arg=[&](uint16_t id,KernelArgs a){KernelAbi::Result result;if(!kernel.invoke(id,a,result))throw std::runtime_error("unsupported test API");return result.value;};
            km->store<uint64_t>(time,0);
            t.expect("manual reset event creation",arg(0xd1,{out,0,0,1})==0);
            auto manual=km->load<uint32_t>(out);
            t.expect("manual event persists across waits",arg(0xfd,{manual,0,0,time})==0&&arg(0xfd,{manual,0,0,time})==0);
            t.expect("clear event polls timeout",arg(0xce,{manual})==0&&arg(0xfd,{manual,0,0,time})==0x102);
            t.expect("set event previous state",arg(0xf6,{manual,prev})==0&&km->load<uint32_t>(prev)==0);
            t.expect("auto reset event creation",arg(0xd1,{out,0,1,1})==0);
            auto automatic=km->load<uint32_t>(out);
            t.expect("auto reset consumes signal",arg(0xfd,{automatic,0,0,time})==0&&arg(0xfd,{automatic,0,0,time})==0x102);
            t.expect("unsignaled indefinite wait explicit",arg(0xfd,{automatic,0,0,0})==0xc00000bb);
            t.expect("semaphore create and count",arg(0xd5,{out,0,1,2})==0);
            auto semaphore=km->load<uint32_t>(out);
            km->store<uint32_t>(scratch+272,semaphore);km->store<uint32_t>(scratch+276,automatic);
            t.expect("wait all does not partially consume",arg(0xfe,{2,scratch+272,0,0,0,time})==0x102&&arg(0xfd,{semaphore,0,0,time})==0);
            t.expect("semaphore release previous and overflow",arg(0xf3,{semaphore,2,prev})==0&&km->load<uint32_t>(prev)==0&&arg(0xf3,{semaphore,1,prev})==0xc000012b);
            t.expect("wait any returns index",arg(0xfe,{2,scratch+272,1,0,0,time})==0);
            t.expect("duplicate shares signal object",arg(0xda,{manual,out,1})==0&&arg(0xfd,{manual,0,0,time})==0xc0000008);
            auto duplicate=km->load<uint32_t>(out);
            t.expect("duplicate lives after source close",arg(0xfd,{duplicate,0,0,time})==0);
            arg(0xcf,{duplicate});arg(0xcf,{automatic});arg(0xcf,{semaphore});
            t.expect("close reclaims guest dispatcher memory",km->committed_bytes()==before);
            auto cs=scratch+320;
            arg(0x12f,{cs,513});arg(0x125,{cs});arg(0x125,{cs});
            t.expect("critical section recursion and owner",km->load<uint32_t>(cs+20)==2&&km->load<uint32_t>(cs+24)==th.kthread&&km->load<uint8_t>(cs+1)==3);
            arg(0x130,{cs});arg(0x130,{cs});
            t.expect("critical section fully released",km->load<uint32_t>(cs+16)==UINT32_MAX&&km->load<uint32_t>(cs+24)==0);
            t.expect("try enter succeeds",arg(0x141,{cs})==1);arg(0x130,{cs});
            auto spin=scratch+360;
            t.expect("KfAcquireSpinLock records PCR and raises IRQL",arg(0xb1,{spin})==0&&
                km->load<uint32_t>(spin)==th.pcr&&km->load<uint8_t>(th.pcr+0x18)==2);
            t.expect("try spinlock refuses same owner",arg(0xae,{spin})==0);
            // Non-blocking imports must work at elevated IRQL. Blocking
            // imports must still reject before accessing the object args.
            auto rejected=[&](uint16_t id){
                try{(void)arg(id,{});}catch(const std::runtime_error& e){
                    return std::string(e.what())=="blocking import in guest critical region";
                }
                return false;
            };
            t.expect("nonblocking kernel import under raised IRQL",arg(0x66,{})==1);
            t.expect("IRQL guard retains blocking import set",rejected(0x5a)&&rejected(0xaf)&&rejected(0xb0)&&
                rejected(0xfd)&&rejected(0xfe)&&rejected(0xfc)&&rejected(0x101)&&rejected(0x125));
            arg(0xb4,{spin,0});
            t.expect("spinlock release restores IRQL",km->load<uint32_t>(spin)==0&&km->load<uint8_t>(th.pcr+0x18)==0);
            {
                auto hold=rex::thread::global_critical_region::AcquireDirect();
                t.expect("native guest global lock guard retains wait",rejected(0xfd));
                t.expect("nonblocking import under guest global lock",arg(0x66,{})==1);
            }
            t.expect("IRQL raise returns previous level",arg(0x85,{})==0&&arg(0xae,{spin})==1);
            arg(0x89,{spin});arg(0xb3,{0});
            t.expect("raised spinlock release keeps independent IRQL",km->load<uint32_t>(spin)==0&&km->load<uint8_t>(th.pcr+0x18)==0);
            auto a=arg(0xb,{15,0x41424344,1}),b=arg(0xb,{47,0,0});
            t.expect("pool slabs share backing",a&&b>a&&!(a&15)&&km->committed_bytes()==before+65536);
            km->store<uint32_t>(a,0x12345678);arg(0xf,{a});
            auto c=arg(0xb,{15,0,1});
            t.expect("pool reuse zeroes requested allocation",c==a&&km->load<uint32_t>(c)==0);
            arg(0xf,{b});arg(0xf,{c});
            t.expect("pool releases empty slabs",km->committed_bytes()==before);
            uint32_t text=scratch+500,wide=scratch+520,desc=scratch+540,ad=scratch+548;
            km->write(text,"ABCD",4);
            t.expect("RTL bounded ANSI to UTF16",arg(0x133,{wide,8,prev,text,4})==0&&km->load<uint32_t>(prev)==8&&km->load<uint16_t>(wide+6)=='D');
            km->store<uint16_t>(desc,8);km->store<uint16_t>(desc+2,8);km->store<uint32_t>(desc+4,wide);
            t.expect("RTL allocates UTF8 string",arg(0x142,{ad,desc,1})==0&&km->load<uint16_t>(ad)==4&&km->read_string(km->load<uint32_t>(ad+4),4)=="ABCD");
            arg(0x127,{ad});
            t.expect("RTL free clears descriptor",km->load<uint64_t>(ad)==0&&km->committed_bytes()==before);
            km->write(text+8,"abcd",4);
            t.expect("RTL case-insensitive compare",arg(0x11d,{text,4,text+8,4,1})==0&&arg(0x11d,{text,4,text+8,4,0})!=0);
            uint32_t fields=scratch+576;
            uint16_t dt[]={2000,2,29,12,34,56,789,0};
            for(unsigned i=0;i<8;++i)km->store<uint16_t>(fields+i*2,dt[i]);
            t.expect("RTL Gregorian FILETIME leap date",arg(0x13f,{fields,time})==1);
            arg(0x140,{time,fields+16});
            t.expect("RTL FILETIME roundtrip",km->load<uint16_t>(fields+16)==2000&&km->load<uint16_t>(fields+20)==29&&km->load<uint16_t>(fields+28)==789&&km->load<uint16_t>(fields+30)==2);
            km->store<uint16_t>(fields,1900);
            t.expect("RTL rejects invalid leap date",arg(0x13f,{fields,time})==0&&arg(0x135,{0xc0000008})==6);
            GamepadState gp{0x1000,0,0,100,-100,0,0};
            kernel.platform().input_provider([](void* p,GamepadState& g){g=*static_cast<GamepadState*>(p);return true;},&gp);
            KernelObjects::Result xr;
            auto xam=[&](uint16_t id,KernelArgs args){return kernel.platform().invoke(id,args,xr)&&xr.value==0;};
            uint32_t input=scratch+400;
            t.expect("XAM gamepad serialization",xam(0x191,{0,1,input})&&km->load<uint16_t>(input+4)==0x1000&&km->load<uint16_t>(input+10)==uint16_t(-100));
            auto packet=km->load<uint32_t>(input);
            t.expect("XAM packet stable when unchanged",xam(0x191,{0,1,input})&&km->load<uint32_t>(input)==packet);
            gp.buttons=0x2000;
            t.expect("XAM packet changes on input",xam(0x191,{0,1,input})&&km->load<uint32_t>(input)==packet+1);
            NativeOpeningHandoff intro(true);
            t.expect("native opening accepts only verified session",intro.open("game:/us/opening.sfd",9,1000000)&&intro.read(9,4,524288,524288));
            kernel.platform().input_filter(+[](void* p,GamepadState& g){static_cast<NativeOpeningHandoff*>(p)->filter(g.buttons);},&intro);
            gp.buttons=0;
            t.expect("native opening capability/null state do not consume input",xam(0x190,{0,1,input})&&xam(0x191,{0,1,0})&&intro.phase()==NativeOpeningHandoff::Phase::ready);
            t.expect("native opening pulse through actual XInput ABI",xam(0x191,{0,1,input})&&km->load<uint16_t>(input+4)==0x10);
            t.expect("native opening returns physical state",xam(0x191,{0,1,input})&&km->load<uint16_t>(input+4)==0&&intro.phase()==NativeOpeningHandoff::Phase::finished);
            kernel.platform().input_filter(nullptr);
            km->store<uint32_t>(scratch+0x990,0xaabbccdd);
            t.expect("Winsock offline startup negotiates BE 2.0 and preserves vendor field",
                kernel.invoke_xam(1,{1,2,scratch+0x800},xr)&&xr.value==0&&km->load<uint16_t>(scratch+0x800)==2&&
                km->load<uint16_t>(scratch+0x802)==0x202&&km->load<uint32_t>(scratch+0x990)==0xaabbccdd);
            t.expect("Winsock offline cleanup balances startup",
                kernel.invoke_xam(2,{1},xr)&&xr.value==0&&kernel.invoke_xam(2,{1},xr)&&xr.value==10093);
            t.expect("no implicit live account",kernel.invoke_xam(0x210,{0},xr)&&xr.value==0);
            kernel.platform().offline_profile(0x1000000000001234ull,"LocalPlayer");
            t.expect("local offline profile serialized",kernel.invoke_xam(0x227,{0,0,scratch+880},xr)&&xr.value==0&&
                km->load<uint64_t>(scratch+880)==0x1000000000001234ull&&km->load<uint32_t>(scratch+892)==1&&
                km->read_string(scratch+904,11)=="LocalPlayer");
            t.expect("offline profile rejects online XUID",kernel.invoke_xam(0x20a,{0,2,scratch+928},xr)&&xr.value==0x80070525&&km->load<uint64_t>(scratch+928)==0);
            t.expect("XAM pool allocation",kernel.invoke_xam(0x1ea,{0,128,scratch+936},xr)&&xr.value==0&&km->load<uint32_t>(scratch+936)!=0);
            t.expect("XAM pool release",kernel.invoke_xam(0x1ec,{km->load<uint32_t>(scratch+936)},xr)&&xr.value==0);
            t.expect("native 544p mode ABI",xam(0x3d1,{input})&&km->load<uint32_t>(input)==960&&km->load<uint32_t>(input+4)==544&&km->load<uint32_t>(input+20)==0x42700000);
            const auto cfg=scratch+0xd00;
            kernel.platform().language(2);
            t.expect("XConfig uses same language as XAM",arg(0x10,{3,9,cfg,4,cfg+4})==0&&
                km->load<uint32_t>(cfg)==2&&km->load<uint16_t>(cfg+4)==4&&kernel.invoke_xam(0x3cd,{},xr)&&xr.value==2);
            t.expect("XConfig size-only and insufficient-buffer contracts",arg(0x10,{3,0xb,0,0,cfg+4})==0&&
                km->load<uint16_t>(cfg+4)==4&&arg(0x10,{3,0xb,cfg,2,cfg+4})==0xc0000023&&km->load<uint32_t>(cfg)==2);
            t.expect("XConfig rejects unsupported categories and settings",arg(0x10,{1,0,cfg,4,cfg+4})==0xc00000ef&&
                arg(0x10,{3,0x19,cfg,4,cfg+4})==0xc00000f0);
            t.expect("virtual AV profile consistent with native stereo and NTSC-U",arg(0x10,{3,0xb,cfg,4,cfg+4})==0&&
                km->load<uint32_t>(cfg)==0x00010001&&kernel.invoke_xam(0x3cb,{},xr)&&xr.value==6&&
                kernel.invoke_xam(0x3cc,{},xr)&&xr.value==0xff);
            t.expect("Unicode uppercase BMP Latin Greek Cyrillic and preserved surrogate",arg(0x149,{0xe9})==0xc9&&
                arg(0x149,{0x3c9})==0x3a9&&arg(0x149,{0x44f})==0x42f&&arg(0x149,{0xd800})==0xd800&&arg(0x149,{0xdf})==0xdf);


        }
        TlsSlots tls;
        TlsSlots::Thread a{},b{};
        auto slot=tls.allocate();
        t.expect("TLS is guest-thread local",slot==0&&tls.set(a,slot,9)&&tls.set(b,slot,42)&&tls.get(a,slot)==9&&tls.get(b,slot)==42);
        t.expect("TLS free and reuse invalidates every thread",tls.release(slot)&&tls.allocate()==slot&&tls.get(a,slot)==0&&tls.get(b,slot)==0);
        bool full=true;
        for(unsigned j=1;j<64;++j)full &= tls.allocate()==j;
        t.expect("TLS slot exhaustion",full&&tls.allocate()==TlsSlots::invalid);
        // Randomized deterministic endian/unaligned loads across two pages.
        std::mt19937 rng(20261130);
        bool good=true;
        std::array<uint8_t,2*p> model{};
        m.write(0x82000000,model.data(),model.size());
        for(unsigned i=0;i<20000;++i) {
            unsigned off=rng()%(model.size()-8+1);
            uint64_t value=(uint64_t(rng())<<32)|rng();
            m.store<uint64_t>(0x82000000+off,value);
            for(unsigned j=0;j<8;++j) model[off+j]=uint8_t(value>>(56-j*8));
            unsigned read_off=rng()%(model.size()-8+1);
            uint64_t ref=0;
            for(unsigned j=0;j<8;++j) ref=(ref<<8)|model[read_off+j];
            good &= m.load<uint64_t>(0x82000000+read_off)==ref;
        }
        t.expect("20000 randomized reference operations",good);
        t.expect("randomized full byte comparison",!std::memcmp(m.raw_read(0x82000000,model.size()),model.data(),model.size()));
        bool mapping=true;
        for(unsigned i=0;i<4;++i) mapping &= Armv7Fpscr::HostToGuest[Armv7Fpscr::GuestToHost[i]>>22]==i;
        t.expect("ARMv7 FPSCR rounding mapping",mapping);
#if defined(__arm__) && !defined(__aarch64__)
        const auto orig=Armv7Fpscr::getcsr();
        auto set=(orig&~Armv7Fpscr::RoundMaskVal)|Armv7Fpscr::GuestToHost[1];
        Armv7Fpscr::setcsr(set);
        const bool round_ok=(Armv7Fpscr::getcsr()&Armv7Fpscr::RoundMaskVal)==Armv7Fpscr::GuestToHost[1];
        Armv7Fpscr::setcsr(orig);
        t.expect("real ARMv7 FPSCR",round_ok);
#endif
        bool high_ok=multiply_high_unsigned(~uint64_t{0},~uint64_t{0})==~uint64_t{1}
            && multiply_high_signed_bits(~uint64_t{0},~uint64_t{0})==0
            && multiply_high_signed_bits(uint64_t{1}<<63,2)==~uint64_t{0};
        for(unsigned i=0;i<2000;++i) {
            uint64_t a=(uint64_t(rng())<<32)|rng(), b=(uint64_t(rng())<<32)|rng();
            uint64_t hi=0,lo=0,add_hi=0,add_lo=a;
            for(unsigned bit=0;bit<64;++bit) {
                if ((b>>bit)&1) { uint64_t next=lo+add_lo; hi+=add_hi+(next<lo); lo=next; }
                add_hi=(add_hi<<1)|(add_lo>>63); add_lo<<=1;
            }
            high_ok &= multiply_high_unsigned(a,b)==hi;
        }
        t.expect("64-bit high-product ARMv7 fallback",high_ok);
#ifdef VITA_RECOMP_REAL_CONTEXT
        t.expect("upstream generated PCH guest call, timebase and locking",upstream_pch_fixture());
        // Exercise the actual SDK PPCContext, SIMD helper and byte-swizzled RAM path.
        alignas(16) uint8_t vec[16], result[16];
        for(unsigned i=0;i<16;++i) vec[i]=uint8_t(i);
        m.write(0x82000100,vec,16);
        auto v=simde_mm_load_si128(reinterpret_cast<const simde__m128i*>(m.raw_read(0x82000100,16,16)));
        auto reversed=simde_mm_shuffle_epi8(v,simde_mm_load_si128(reinterpret_cast<const simde__m128i*>(VectorMaskL)));
        simde_mm_store_si128(reinterpret_cast<simde__m128i*>(result),reversed);
        bool vector_ok=true;
        for(unsigned i=0;i<16;++i) vector_ok &= result[i]==15-i;
        t.expect("real ReXGlue SIMD byte order",vector_ok);
        bool shift_ok=true;
        for(unsigned s=1;s<8;++s) {
            auto count=simde_mm_set1_epi8(char(s));
            auto shifted=rex::ppc::simde_mm_vsl(v,count);
            simde_mm_store_si128(reinterpret_cast<simde__m128i*>(result),shifted);
            for(unsigned i=0;i<16;++i)
                shift_ok &= result[i]==uint8_t((vec[i]<<s)|(i?vec[i-1]>>(8-s):0));
        }
        t.expect("real ReXGlue SIMD cross-lane shift",shift_ok);
        bool roundtrip=true;
        const auto saved_csr=ctx.fpscr.getcsr();
        ctx.fpscr.InitHost();
        for(unsigned i=0;i<4;++i) {
            ctx.fpscr.storeFromGuest(i);
            roundtrip &= ctx.fpscr.loadFromHost()==i;
        }
        ctx.fpscr.setcsr(saved_csr);
        t.expect("real ReXGlue FPSCR roundtrip",roundtrip);
        t.expect("real context retains 64-bit registers and 128-bit vectors",
                 sizeof(ctx.r3)==8 && sizeof(ctx.v0)==16 && alignof(PPCContext)>=16);
#endif
        // Fixed workload; report host-only observations, not an FPS prediction.
        const auto start=std::chrono::steady_clock::now();
        uint32_t sum=0;
        for(uint32_t i=0;i<1000000;++i) {
            auto a=0x82000000+(i&1023)*4;
            auto v=m.load<uint32_t>(a);
            m.store<uint32_t>(a,v+i);
            sum+=v;
        }
        const auto micros=std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now()-start).count();
        t.print("BENCH 1000000 load/store pairs: %lld us checksum=%08x\n",(long long)micros,unsigned(sum));
        t.print("MEM backing=%llu metadata_estimate=%llu mapped_pages=%llu\n",(unsigned long long)m.committed_bytes(),(unsigned long long)m.metadata_bytes(),(unsigned long long)m.mapped_pages());
    } catch (const std::exception& ex) {
        t.print("Unexpected exception: %s\n",ex.what());
        t.expect("no unexpected exception",false);
    }
    t.print("RESULT %d/%d passed\n",t.total-t.failed,t.total);
    if(out) std::fflush(out);
    return t.failed;
}
