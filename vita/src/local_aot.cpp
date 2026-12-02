#include "vita_recomp/native_opening.hpp"
#include "vita_recomp/native_movie_lifecycle.hpp"
#include "vita_recomp/movie_install.hpp"
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/image_info.h>
#include "vita_recomp/local_aot.hpp"
#include "vita_recomp/kernel_exports.hpp"
#include "vita_recomp/media_install.hpp"
#include "vita_recomp/owned_image.hpp"
#include "vita_recomp/edram.hpp"
#include "vita_recomp/d3d_fence.hpp"
#include "vita_recomp/d3d_ring.hpp"
#include "vita_recomp/d3d_kickoff.hpp"
#include "vita_recomp/d3d_native_submit.hpp"
#include "vita_recomp/stack_witness.hpp"
#include "vita_recomp/d3d_blocker.hpp"
#include "vita_recomp/host_services.hpp"
#include <memory>
#include <atomic>
#include <thread>
#include <chrono>
#include <algorithm>
#ifdef __vita__
#include <psp2/kernel/sysmem.h>
#endif
extern const rex::PPCImageInfo PPCImageConfig;
namespace {thread_local uint32_t file_stack_pointer=0;}
void vita_file_stack_witness(uint32_t sp){file_stack_pointer=sp;}

namespace vita_recomp {
#ifdef VITA_RECOMP_HARDWARE_MOVIE
bool run_native_sfd_on(const char*,render::GxmBackend&,FILE*,unsigned);
bool run_hardware_movie_on(const char*,render::GxmBackend&,FILE*);
#endif
namespace {
using HookExec=Execution<PPCContext>;
// Only installed for the SHA-256 verified US owner image, after imports
// and layout are bound. No interception in the synthetic runtime.
std::atomic<HookExec*> hook_owner{nullptr};
#ifdef VITA_RECOMP_HARDWARE_MOVIE
struct MovieHook {
    HookExec* exec=nullptr;
    render::GxmBackend* graphics=nullptr;
    const std::string* destination=nullptr;
    FILE* log=nullptr;
    NativeMovieLifecycle lifecycle;
};
MovieHook* movie_hook=nullptr;
struct MovieHookScope {
    MovieHookScope(MovieHook& h){movie_hook=&h;}
    ~MovieHookScope(){movie_hook=nullptr;}
};
#endif

std::array<std::atomic<uint32_t>,16> d3d_calls{};
std::array<std::atomic<uint32_t>,16> d3d_fast{};
std::atomic<uint32_t> d3d_native_words{0};
std::array<std::atomic<uint32_t>,2> d3d_tail_calls{},d3d_tail_fast{};
std::atomic<uint32_t> blocker_fast{0},blocker_waits{0},blocker_wakes{0},blocker_fallback{0};
std::array<std::atomic<uint32_t>,7> blocker_sites{};
constexpr std::array<uint32_t,6> blocker_lrs{0x82230B60,0x82230C04,0x822311A8,0x82239A8C,0x82243774,0x822430B8};
struct BlockerTracker {
    HookExec* owner=nullptr;uint32_t address=0,lr=0;D3dBlockerSnapshot snapshot{};unsigned repeats=0;
};
thread_local BlockerTracker poll_tracker;
bool fast_blocker(HookExec& exec,PPCContext& ctx){
    const uint32_t address=ctx.r3.u32,lr=uint32_t(ctx.lr);
    auto index=std::find(blocker_lrs.begin(),blocker_lrs.end(),lr)-blocker_lrs.begin();
    blocker_sites[index].fetch_add(1,std::memory_order_relaxed);
    auto& mem=exec.memory;
    // SDK timeout threshold lives in verified image data, not host time.
    const auto timeout=mem.load<uint32_t>(0x82379744u);
    auto result=fast_d3d_blocker(mem,address,ctx.r13.u32,timeout);
    if(!result){++blocker_fallback;return false;}
    if(*result==1&&index<6&&!guest_global_lock_held()&&exec.kernel->scheduler().current()&&
           mem.load<uint8_t>(exec.kernel->thread().pcr+0x18)<2){
        auto snapshot=read_d3d_blocker(mem,address);
        auto& p=poll_tracker;
        if(p.owner==&exec&&p.address==address&&p.lr==lr&&p.snapshot==snapshot)++p.repeats;
        else {p={&exec,address,lr,snapshot,0};}
        // Do not spin hundreds of times after the same hardware state.
        // Wake immediately when the real command ring/SDK completion
        // changes; otherwise bound the wait at one millisecond. The SDK
        // caller still tests its original condition after this hook.
        if(p.repeats>=3){
            auto& gpu=exec.kernel->gpu();
            const auto rptr=gpu.read_pointer(),wptr=gpu.write_pointer();
            const auto frames=gpu.presented_frames();
            ++blocker_waits;
            auto wake=exec.kernel->scheduler().wait([&]()->std::optional<uint32_t>{
                if(gpu.read_pointer()!=rptr||gpu.write_pointer()!=wptr||gpu.presented_frames()!=frames)return 0u;
                try{if(!(read_d3d_blocker(mem,address)==snapshot))return 0u;}
                catch(const Fault&){return 0u;}
                return {};
            },GuestScheduler::after_ticks(10000));
            if(wake==0)++blocker_wakes;
            result=fast_d3d_blocker(mem,address,ctx.r13.u32,timeout);
            if(!result){++blocker_fallback;return false;}
        }
    }
    ctx.r3.u64=*result;++blocker_fast;return true;
}
struct HookScope {
    explicit HookScope(HookExec& e){
        for(auto& v:d3d_calls)v.store(0);
        for(auto& v:d3d_fast)v.store(0);
        blocker_fast=blocker_waits=blocker_wakes=blocker_fallback=0;d3d_native_words=0;
        for(auto& v:d3d_tail_calls)v=0;
        for(auto& v:d3d_tail_fast)v=0;
        for(auto& v:blocker_sites)v.store(0);
        hook_owner.store(&e,std::memory_order_release);
    }
    ~HookScope(){hook_owner.store(nullptr,std::memory_order_release);}
};

class AotWatchdog {
    KernelAbi& kernel_;FILE* log_;std::atomic<bool> stopping_{false};std::thread thread_;
public:
    AotWatchdog(KernelAbi& k,FILE* f):kernel_(k),log_(f){
        if(!log_)return;
        // Host-only reader. Atomic snapshots make this safe even while a
        // guest worker is blocked inside a native GPU/audio/IO call.
        try{thread_=std::thread([this]{
            using namespace std::chrono;
            auto next=steady_clock::now()+seconds(2);
            uint32_t previous=0,unchanged=0;
            while(!stopping_.load(std::memory_order_relaxed)){
                std::this_thread::sleep_for(milliseconds(100));
                auto now=steady_clock::now();
                if(now<next||stopping_.load(std::memory_order_relaxed))continue;
                next=now+seconds(2);
                auto s=kernel_.progress_snapshot();
                unchanged=s.sequence==previous?unchanged+1:0;previous=s.sequence;
                // Report first stall promptly, then every ~10s while
                // unchanged. Avoid flooding logs during slow emulation.
                if(unchanged>1&&unchanged%5)continue;
                std::fprintf(log_,
                    "AOT HEARTBEAT seq=%u stalled=%us phase=%u T%08x pc=%08x lr=%08x import=%s imports=%u mmio=%08x gpu=%u/%u frames=%u yields=%u\n",
                    s.sequence,unchanged*2,s.phase,s.thread,s.site,s.lr,s.import?s.import:"-",
                    s.imports,s.mmio,s.gpu_read,s.gpu_write,s.frames,s.yields);
                std::fprintf(log_,
                    "VM calls=%u failures=%u last=%08x base=%08x size=%08x flags=%08x debug=%u backing=%u peak=%u retained=%u native=%u reusable=%u segments=%u why=%u cached=%u metadata=%u idle=%u wait=%u suspended=%u\n",
                    s.alloc_calls,s.alloc_fail,s.alloc_status,s.alloc_base,s.alloc_size,s.alloc_flags,s.alloc_debug,
                    s.backing,s.alloc_peak,s.backing_retained,s.backing_native,s.backing_reusable,s.backing_segments,s.alloc_reason,s.alloc_cached,s.metadata,s.idle_polls,s.waiting,s.suspended);
                const auto audio=kernel_.audio().stats();const auto fragment=render::fragment_validation_stats();
                std::fprintf(log_,"AUDIO ready=%u submitted=%u nonzero=%u mixed=%u underruns=%u errors=%u FRAGMENT checked=%u scalar_rejects=%u simd_rejects=%u\n",
                    unsigned(kernel_.audio().healthy()),audio.submitted,audio.nonzero,audio.mixed,audio.underruns,audio.output_errors,
                    fragment.checked,fragment.scalar_rejects,fragment.simd_rejects);
                std::fprintf(log_,"AUDIO BATCH blocks=%u native_batches=%u callbacks=%u writes=%u idle_skips=%u\n",AudioTransport::output_batch,audio.batches,audio.callbacks,audio.native_writes,audio.idle_skips);
                const auto xma=XmaDevice::stats();
                std::fprintf(log_,"XMA NATIVE work=%u decode=%u decode_us32=%u work_us32=%u\n",xma.work_calls,xma.decode_calls,xma.decode_us,xma.work_us);
                std::fprintf(log_,"D3D HOOK block=%u/%u query=%u/%u draw=%u swap=%u resolve=%u kickoff=%u/%u sync=%u begin=%u ring=%u/%u inline=%u/%u blocker=%u clear=%u\n",
                    d3d_fast[0].load(),d3d_calls[0].load(),d3d_fast[1].load(),d3d_calls[1].load(),
                    d3d_calls[2].load(),d3d_calls[3].load(),d3d_calls[4].load(),d3d_fast[5].load(),d3d_calls[5].load(),
                    d3d_calls[6].load(),d3d_calls[7].load(),d3d_fast[8].load(),d3d_calls[8].load(),d3d_fast[9].load(),d3d_calls[9].load(),d3d_calls[10].load(),d3d_calls[11].load());
                std::fprintf(log_,"D3D NATIVE SUBMIT begin=%u/%u indexed=%u/%u regs=%u/%u constants=%u/%u fetch=%u/%u special=%u/%u words=%u\n",
                    d3d_fast[7].load(),d3d_calls[7].load(),d3d_fast[2].load(),d3d_calls[2].load(),
                    d3d_fast[12].load(),d3d_calls[12].load(),d3d_fast[13].load(),d3d_calls[13].load(),
                    d3d_fast[14].load(),d3d_calls[14].load(),d3d_fast[15].load(),d3d_calls[15].load(),d3d_native_words.load());
                std::fprintf(log_,"D3D NATIVE TAIL begin=%u/%u indexed=%u/%u\n",d3d_tail_fast[0].load(),d3d_tail_calls[0].load(),d3d_tail_fast[1].load(),d3d_tail_calls[1].load());
                std::fprintf(log_,"D3D BLOCKER native=%u waits=%u wakes=%u fallback=%u sites=%u,%u,%u,%u,%u,%u,other:%u\n",
                    blocker_fast.load(),blocker_waits.load(),blocker_wakes.load(),blocker_fallback.load(),
                    blocker_sites[0].load(),blocker_sites[1].load(),blocker_sites[2].load(),blocker_sites[3].load(),
                    blocker_sites[4].load(),blocker_sites[5].load(),blocker_sites[6].load());
                if(s.gpu_wait.state!=GpuRing::State::idle)
                    std::fprintf(log_,"GPU WAIT state=%u header=%08x address=%08x value=%08x ref=%08x mask=%08x info=%08x\n",
                        unsigned(s.gpu_wait.state),s.gpu_wait.header,s.gpu_wait.address,s.gpu_wait.value,
                        s.gpu_wait.reference,s.gpu_wait.mask,s.gpu_wait.info);
                std::fflush(log_);
            }
        });}catch(...){std::fprintf(log_,"AOT WATCHDOG unavailable\n");std::fflush(log_);}
    }
    ~AotWatchdog(){stopping_.store(true,std::memory_order_relaxed);if(thread_.joinable())thread_.join();}
};
}
void run_local_aot(const std::string& root,const std::string& destination,render::TargetRenderer& backend,FILE* log,bool native_movie_enabled,bool quick_intro_skip){
    // Never execute on mere extracted-file presence; retain importer receipt
    // validation and the exact executable hash in load_verified_owned_image.
    std::string detail;
    if(!installed_media_ready(destination,detail))throw std::runtime_error("ORIGINAL DISC INSTALL REQUIRED");
    using Exec=Execution<PPCContext>;
    constexpr size_t mib=1024u*1024u;
    size_t budget=256u*mib;
#ifdef __vita__
    SceKernelFreeMemorySizeInfo info{};info.size=sizeof(info);
    // Reported unallocated native RAM excludes the preallocated 80 MiB
    // host heap. At most 56 MiB of that heap should be guest backing.
    // Real memblock/malloc failure is always returned; this is a ceiling,
    // not a promise to overcommit nonexistent physical RAM.
    if(sceKernelGetFreeMemorySize(&info)>=0&&info.size_user>0){
        size_t native=size_t(info.size_user);
        size_t available=(native>24*mib?native-24*mib:0)+56*mib;
        budget=std::clamp(available,native>=192*mib?256*mib:160*mib,288*mib);
        if(log)std::fprintf(log,"NATIVE FREE USER RAM %u bytes\nNATIVE FREE CDRAM %u bytes\n",unsigned(native),unsigned(info.size_cdram>0?info.size_cdram:0));
    }
#endif
    auto exec=std::make_unique<Exec>(budget);
    if(log)std::fprintf(log,"GUEST BACKING BUDGET %u bytes\n",unsigned(budget));
    auto layout=load_verified_owned_image(destination+"/yae3_xenon.xex",exec->memory);
    if(layout.image.base!=PPCImageConfig.image_base||layout.image.size!=PPCImageConfig.image_size)
        throw std::runtime_error("LINKED AOT IMAGE MISMATCH");
    // The linked mapping is terminated by {0,nullptr}; bound malicious or
    // broken inputs instead of trusting an unbounded generated table.
    std::vector<Exec::Mapping> mappings;
    bool terminated=false;
    for(size_t i=0;i<100000;++i){
        const auto& m=PPCFuncMappings[i];
        if(!m.guest&&!m.host){terminated=true;break;}
        if(!m.host||m.guest<layout.image.base||uint64_t(m.guest)>=uint64_t(layout.image.base)+layout.image.size)
            throw std::runtime_error("INVALID AOT MAPPING");
        mappings.push_back({uint32_t(m.guest),m.host});
    }
    if(!terminated||!exec->install(mappings.data(),mappings.size())||!exec->lookup(layout.image.entry))
        throw std::runtime_error("AOT ENTRY OR MAPPING INVALID");
    render::EdramBridge bridge(backend,true,log);
    const bool request_intro_skip=quick_intro_skip;
    struct OpeningControl {NativeOpeningHandoff handoff;FILE* log;};
    OpeningControl opening{NativeOpeningHandoff(request_intro_skip,8),log};
    KernelAbi kernel(exec->memory);
    kernel.platform().input_provider(vita_gamepad);
    if(request_intro_skip){
        if(log)std::fprintf(log,"NATIVE OPENING HANDOFF user_selected=1 preplayed=%u quick=%u (up to 8 guest Start attempts; title owns skip)\n",
            0u,unsigned(quick_intro_skip));
        kernel.platform().input_filter(+[](void* data,GamepadState& state){
            auto& control=*static_cast<OpeningControl*>(data);
            if(control.handoff.filter(state.buttons)&&control.log)
                std::fprintf(control.log,"NATIVE OPENING HANDOFF pulse=%u (guest acceptance not assumed)\n",control.handoff.pulses());
        },&opening);
    }
    auto thread=kernel.bootstrap(layout);
    kernel.load_module(layout,"yae3_xenon.xex");
    kernel.attach(*exec);kernel.gpu().set_draw_sink(&bridge);
    kernel.gpu().set_display_clock([]{
        using namespace std::chrono;
        return uint64_t(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
    });
    install_runtime_exports(*exec,kernel);
    kernel.objects().mount_read_only("game:",destination,installed_media_paths(destination));
    kernel.objects().mount_save("save:",root+"/save");
    kernel.content().mount(root+"/content");
    auto imports=read_xex_imports(layout,exec->memory);
    std::vector<VariableImport> guards;
    bind_xex_variables(layout,imports,kernel.module().variables(),exec->memory,&guards);
    if(log){
        for(const auto& v:guards)std::fprintf(log,"UNIMPLEMENTED VARIABLE %s:%04x guard=%08x\n",v.library.c_str(),v.ordinal,v.guest_address);
        std::fprintf(log,"AOT ENTRY %08x mappings=%u guest_backing=%u stack=%08x\n",
            layout.image.entry,unsigned(mappings.size()),unsigned(exec->memory.committed_bytes()),thread.stack.sp);
        std::fflush(log);
    }
    PPCContext ctx{};kernel.bind(ctx);kernel.trace_imports(log!=nullptr);
    HookScope hook_scope(*exec);
#ifdef VITA_RECOMP_HARDWARE_MOVIE
    MovieHook native_movie{exec.get(),native_movie_enabled?dynamic_cast<render::GxmBackend*>(&backend):nullptr,&destination,log,{}};
    MovieHookScope movie_scope(native_movie);
#else
    (void)native_movie_enabled;
#endif

    auto log_movie_stack=[&]{
        const auto w=stack_witness(exec->memory,kernel.thread().stack,file_stack_pointer,layout.image.base,layout.image.size);
        std::fprintf(log,"MOVIE STACK sp=%08x candidates=",file_stack_pointer);
        for(unsigned i=0;i<w.count;++i)std::fprintf(log,"%s%08x",i?",":"",w.addresses[i]);
        std::fprintf(log,"\n");
    };
    if(log||request_intro_skip)kernel.objects().movie_observer([&](const std::string& path,uint32_t h,uint64_t bytes){
        const bool accepted=opening.handoff.open(path,h,bytes);
        if(!log)return;
        if(accepted)std::fprintf(log,"NATIVE OPENING HANDOFF handle=%08x waiting_read=1\n",h);
        auto progress=kernel.progress_snapshot();
        std::fprintf(log,"MOVIE GUEST OPEN path=%s handle=%08x bytes=%llu pc=%08x lr=%08x thread=%08x\n",
            path.c_str(),h,(unsigned long long)bytes,progress.site,progress.lr,progress.thread);
        log_movie_stack();
    });
    if(log||request_intro_skip)kernel.objects().movie_io_observer([&](uint32_t h,uint64_t reads,uint64_t bytes,uint64_t pos,ReadOnlyDisc::ReadStats io,bool close){
        bool changed=close?opening.handoff.close(h):opening.handoff.read(h,reads,bytes,pos);
        if(!log)return;
        if(changed)std::fprintf(log,"NATIVE OPENING HANDOFF %s handle=%08x\n",close?"guest_closed":"ready",h);
        auto p=kernel.progress_snapshot();
        std::fprintf(log,"MOVIE GUEST %s handle=%08x reads=%llu bytes=%llu position=%llu cache=%llu/%llu physical_reads=%llu lr=%08x thread=%08x\n",
            close?"CLOSE":"READ",h,(unsigned long long)reads,(unsigned long long)bytes,(unsigned long long)pos,
            (unsigned long long)io.hits,(unsigned long long)io.misses,(unsigned long long)io.reads,p.lr,p.thread);
        if(close||reads<=4)log_movie_stack();
    });
    AotWatchdog watchdog(kernel,log);
    try{call_entry(*exec,layout.image,thread.stack,ctx);}
    catch(const KernelAbi::TitleExit&){if(log){std::fprintf(log,"AOT TITLE REQUESTED EXIT\n");std::fflush(log);}return;}
    catch(...){kernel.dump_import_trace(log);throw;}
    if(log){std::fprintf(log,"AOT ENTRY RETURNED %08x\n",uint32_t(ctx.r3.u64));std::fflush(log);}
}
}

// Real guest movie wrapper calls, not a launcher movie or file-open observer.
// The game already constructed its movie owner before Start. Keep that
// owner and its original destruction; substitute only the single opening.
bool vita_movie_entry(unsigned role,PPCContext& ctx,uint8_t* base){
#ifdef VITA_RECOMP_HARDWARE_MOVIE
    using namespace vita_recomp;
    auto& exec=HookExec::from(base);auto* h=movie_hook;
    if(!h||h->exec!=&exec||!h->graphics||hook_owner.load(std::memory_order_acquire)!=&exec)return false;
    constexpr uint32_t slot=0x8238cae8u; // verified single movie slot
    const auto id=ctx.r3.u32;
    try{
        if(role==3||role==4){if(role==4||id==0||id==~0u)h->lifecycle.clear();return false;}
        const auto owner=exec.memory.load<uint32_t>(slot);
        if(role==0){
            // One-shot file playback only. Reject any other caller contract.
            std::string path;for(unsigned n=0;n<128;++n){
                if(ctx.r4.u32>UINT32_MAX-n)return false;
                const char c=char(exec.memory.load<uint8_t>(ctx.r4.u32+n));if(!c)break;path+=c;
            }
            if(!h->lifecycle.admit(id,owner,ctx.r5.u32,ctx.r6.u32,path)){
                if(h->log)std::fprintf(h->log,"MOVIE TITLE START fallback slot=%u filename=%s plays=%u track=%08x\n",id,path.c_str(),ctx.r5.u32,ctx.r6.u32);
                return false;
            }
            // Validate original player status before replacing Start. Only
            // never-started or finished owners are eligible. The original
            // internal status query is not itself hooked.
            PPCContext probe=ctx;probe.r3.u64=owner;exec.call(0x821F5328u,probe);
            if(probe.r3.u32!=0&&probe.r3.u32!=3){if(h->log)std::fprintf(h->log,"MOVIE TITLE START fallback busy status=%u\n",probe.r3.u32);return false;}
            exec.memory.check_write(slot+56,12);
            const auto installed=installed_movie(*h->destination,"opening",true);
            if(installed.state==MovieInstallState::missing)return false;
            if(h->log){std::fprintf(h->log,"MOVIE TITLE START native slot=%u owner=%08x path=%s lr=%08x\n",id,owner,path.c_str(),uint32_t(ctx.lr));std::fflush(h->log);}
            bool played=false;
            if(installed.state==MovieInstallState::cache_verified)played=run_hardware_movie_on(installed.prepared.c_str(),*h->graphics,h->log);
            if(!played){
                unsigned lowres=render::GxmBackend::configured_preview_factor()==16?2u:0u;
                if(auto* f=std::fopen("ux0:data/vita-recomp-probe/native_movie_lowres.txt","r")){
                    unsigned value=0;if(std::fscanf(f,"%u",&value)==1&&value<=2)lowres=value;
                    std::fclose(f);
                }
                played=run_native_sfd_on(installed.original.c_str(),*h->graphics,h->log,lowres);
            }
            if(h->log){std::fprintf(h->log,"MOVIE TITLE COMPLETE native=%u owner=%08x\n",unsigned(played),owner);std::fflush(h->log);}
            if(!played)return false;
            // Native playback really ended or was cancelled; no CRI worker
            // was started. Existing caller sees the verified completed
            // status, follows its original transition and destroys owner.
            exec.memory.store<uint8_t>(slot+56,0);
            exec.memory.store<uint32_t>(slot+60,~0u);
            exec.memory.store<uint32_t>(slot+64,0);
            h->lifecycle.finish(owner,true);
            ctx.r3.u64=0;return true;
        }
        if(!h->lifecycle.completed(owner))return false;
        if(role==1&&id==0){ctx.r3.u64=NativeMovieLifecycle::status_complete;return true;}
        if(role==2&&(id==0||id==~0u)){ctx.r3.u64=NativeMovieLifecycle::all_finished;return true;}
        if(role==5)return true; // no native CRI picture to fetch/release
        if(role==6&&id==0){ctx.r3.u64=0;return true;} // no stale guest texture bind
    }catch(const std::exception& e){if(h->log)std::fprintf(h->log,"MOVIE TITLE hook reject: %s\n",e.what());}
#else
    (void)role;(void)ctx;(void)base;
#endif
    return false;
}

// Verified SDK fence and blocker fast paths. Pending fences, device
// timeout/recovery, wrong image and unknown APIs retain original bodies.
bool vita_d3d_entry(unsigned role,PPCContext& ctx,uint8_t* base){
    using namespace vita_recomp;
    auto& exec=HookExec::from(base);
    if(role>=d3d_calls.size()||hook_owner.load(std::memory_order_acquire)!=&exec)return false;
    d3d_calls[role].fetch_add(1,std::memory_order_relaxed);
    if(role==2||role==7||role>=12){
        try{
            std::optional<D3dNativeSubmission> r;
            if(role==2)r=native_d3d_indexed(exec.memory,ctx.r3.u32,ctx.r4.u32,ctx.r5.u32,ctx.r6.u32,ctx.r7.u32);
            else if(role==7)r=native_d3d_begin(exec.memory,ctx.r3.u32,ctx.r4.u32,ctx.r5.u32,ctx.r6.u32);
            else r=native_d3d_upload(exec.memory,ctx.r3.u32,D3dUpload(role-12),ctx.r4.u64,ctx.r5.u32,ctx.r6.u32);
            if(!r)return false;
            if(role==7)ctx.r3.u64=r->result;
            d3d_native_words.fetch_add(r->words,std::memory_order_relaxed);
            d3d_fast[role].fetch_add(1,std::memory_order_relaxed);return true;
        }catch(const Fault&){return false;}
    }
    if(role>1&&role!=5&&role!=8&&role!=9&&role!=10)return false;
    if(role==5){
        std::optional<uint32_t> result;
        try{result=fast_d3d_kickoff(exec.memory,ctx.r3.u32);}catch(const Fault&){}
        if(result)ctx.r3.u64=*result;
        else if(!native_clean_kickoff(exec,ctx))return false;
        d3d_fast[role].fetch_add(1,std::memory_order_relaxed);return true;
    }
    try{
        if(role==10)return fast_blocker(exec,ctx);
        if(role==8||role==9){
            auto result=role==8?fast_d3d_ring_allocate(exec.memory,ctx.r3.u32,ctx.r4.u32,ctx.r5.u32,ctx.r6.u32):
                                fast_d3d_inline_allocate(exec.memory,ctx.r3.u32,ctx.r4.u32,ctx.r5.u32);
            if(!result)return false;
            ctx.r3.u64=*result;
            d3d_fast[role].fetch_add(1,std::memory_order_relaxed);return true;
        }
        if(role==0){
            const auto tag=ctx.r4.u32;
            if(tag){
                auto f=read_d3d_fence(exec.memory,ctx.r3.u32);
                if(d3d_fence_pending(tag,f.issued,f.completed))return false;
            }
        }else{
            const auto tag=ctx.r3.u32;
            if(tag){
                // Same process-type selection as the SDK query, but no
                // guest import/stack/dispatch for already issued tags.
                const auto process=exec.memory.load<uint8_t>(exec.kernel->thread().kthread+0x73);
                auto slot=exec.memory.load<uint32_t>(process==2?0x82000538u:0x82000534u);
                auto device=exec.memory.load<uint32_t>(slot);
                auto f=read_d3d_fence(exec.memory,device);
                if(tag==f.issued)return false;
                ctx.r3.u64=d3d_fence_pending(tag,f.issued,f.completed);
            }else ctx.r3.u64=0;
        }
        d3d_fast[role].fetch_add(1,std::memory_order_relaxed);return true;
    }catch(const Fault&){return false;}
}

// Enter only from verified continuation labels. The translated prologue,
// linkage/allocator calls and SDK epilogue still own their original ABI.
bool vita_d3d_tail(unsigned role,PPCContext& ctx,uint8_t* base){
    using namespace vita_recomp;
    auto& exec=HookExec::from(base);
    if((role!=7&&role!=2)||hook_owner.load(std::memory_order_acquire)!=&exec)return false;
    const unsigned i=role==7?0:1;
    d3d_tail_calls[i].fetch_add(1,std::memory_order_relaxed);
    try{
        std::optional<D3dNativeSubmission> r;
        if(role==7){
            if(ctx.r26.u32)return false;
            r=native_d3d_begin_tail(exec.memory,ctx.r31.u32,ctx.r30.u32,ctx.r28.u32,
                ctx.r22.u32,ctx.r23.u32,ctx.r24.u32);
            if(r)ctx.r3.u64=r->result;
        }else r=native_d3d_indexed_tail(exec.memory,ctx.r31.u32,ctx.r3.u32,ctx.r24.u32,
                ctx.r22.u32,ctx.r17.u32,ctx.r21.u32,ctx.r19.u32);
        if(!r)return false;
        d3d_native_words.fetch_add(r->words,std::memory_order_relaxed);
        d3d_tail_fast[i].fetch_add(1,std::memory_order_relaxed);
        return true;
    }catch(const Fault&){return false;}
}
