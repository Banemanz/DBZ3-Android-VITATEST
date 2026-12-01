#pragma once
#include "kernel_memory.hpp"
#include "gpu_ring.hpp"
#include "kernel_objects.hpp"
#include "kernel_pool.hpp"
#include "platform_abi.hpp"
#include "kernel_module.hpp"
#include "kernel_rtl.hpp"
#include "kernel_format.hpp"
#include "kernel_content.hpp"
#include "kernel_deferred.hpp"
#include "audio_transport.hpp"
#include "xma_device.hpp"
#include "xex_layout.hpp"
#include <array>
#include <deque>
#include <set>
#include <cstdio>
#include <atomic>

namespace vita_recomp {
// Guest kernel with a serialized cooperative execution scheduler.
// Native worker stacks retain compiled call frames across blocking imports.
class KernelAbi {
public:
    struct Thread { GuestStack stack{}; uint32_t pcr=0,kthread=0,tls=0,dynamic_tls=0,slots=0,state_size=0,id=0,active_cpu=0; };
    explicit KernelAbi(GuestMemory& memory):memory_(memory),arena_(memory,0x10000000,0x40000000),large_arena_(memory,0x40000000,0x60000000,65536),physical_(memory),gpu_(memory,physical_),xma_(memory,physical_),objects_(memory),pool_(memory),platform_(memory),content_(memory,objects_,platform_),module_(memory),rtl_(memory,pool_),format_(memory),deferred_(memory){
        memory_.set_mmio({this,
            [](void* p,uint32_t a,unsigned n,uint64_t& v){auto& k=*static_cast<KernelAbi*>(p);return k.mmio_read(a,n,v);},
            [](void* p,uint32_t a,unsigned n,uint64_t v){auto& k=*static_cast<KernelAbi*>(p);return k.mmio_write(a,n,v);}});
    }
    ~KernelAbi(){scheduler_.stop();memory_.set_mmio({});}
    Thread bootstrap(const XexLayout& layout,uint32_t stack_base=0x70000000,
                     uint32_t state_base=0x6f000000);
    KernelModule& module() noexcept { return module_; }
    void load_module(const XexLayout& layout,const std::string& name){
        module_.load(layout,name);objects_.object_types(module_.thread_type(),module_.event_type(),module_.semaphore_type());
    }
    void register_linked_module(KernelModule::LinkedImage im){
        if(!lookup_)throw std::logic_error("linked image requires attached execution");
        for(auto& e:im.exports)if(!lookup_(e.address))throw std::invalid_argument("linked export has no callable mapping");
        if(im.entry&&!lookup_(im.entry))throw std::invalid_argument("linked entry has no callable mapping");
        module_.register_linked(std::move(im));
    }
    void register_main_exports(std::vector<KernelModule::Export> exports){
        if(!lookup_)throw std::logic_error("main exports require attached execution");
        for(auto& e:exports)if(!lookup_(e.address))throw std::invalid_argument("main export has no callable mapping");
        module_.main_exports(std::move(exports));
    }
    PlatformAbi& platform() noexcept { return platform_; }
    KernelObjects& objects() noexcept { return objects_; }
    KernelContent& content() noexcept {return content_;}
    bool post_notification(uint32_t id,uint32_t param){return objects_.post_notification(id,param);}
    const Thread& thread() const;
    GuestScheduler& scheduler(){return scheduler_;}
    AudioTransport& audio(){return audio_;}
    GpuRing& gpu(){return gpu_;}
    XmaDevice& xma(){return xma_;}
    void checkpoint(uint32_t site=0);
    // Read-only atomic snapshots for an independent host watchdog. Never
    // inspect live guest RAM or scheduler maps from the watchdog thread.
    struct ProgressSnapshot {
        uint32_t sequence=0,site=0,thread=0,lr=0,phase=0,mmio=0;
        uint32_t gpu_read=0,gpu_write=0,frames=0,yields=0,imports=0;
        const char* import=nullptr;
        uint32_t alloc_calls=0,alloc_fail=0,alloc_status=0,alloc_base=0,alloc_size=0,alloc_flags=0,alloc_debug=0;
        uint32_t alloc_peak=0,backing=0,metadata=0;
        uint32_t backing_retained=0,backing_native=0,backing_reusable=0,backing_segments=0,alloc_reason=0,alloc_cached=0;
        uint32_t idle_polls=0,waiting=0,suspended=0;
        GpuRing::WaitStatus gpu_wait{};
    };
    ProgressSnapshot progress_snapshot() const noexcept;
    // Bounded pre-failure import history. Enabled only during private AOT
    // bring-up; no per-call disk writes or fabricated success returns.
    void trace_imports(bool enabled) noexcept {trace_enabled_=enabled;}
    uint32_t trace_begin(const char* name,uint32_t lr,const std::array<uint32_t,5>& arguments);
    void trace_end(uint32_t ticket,uint32_t r3) noexcept;
    void dump_import_trace(FILE*)const noexcept;
#ifndef __vita__
    // Private host bring-up may stop before opening any disc-dependent file.
    void import_observer(std::function<void(const char*)> fn){observer_=std::move(fn);}
#endif
    // Explicit adapter for any independent generated-code execution.
    void thread_runner(std::function<bool(uint32_t)> lookup,
                       std::function<uint32_t(uint32_t,const std::array<uint32_t,4>&)> run){
        lookup_=std::move(lookup);run_=std::move(run);
    }
    template<class C> void bind(C& ctx) const {
        auto& t=thread();
        if(!t.pcr)throw std::logic_error("guest thread not initialized");
        ctx.r1.u64=t.stack.sp;ctx.r13.u64=t.pcr;
        // A new guest context must inherit initialized host FP exception
        // policy on its actual worker thread before any VMX instruction.
        initialize_fpscr(ctx,0);
    }
    template<class C> void attach(Execution<C>& execution) {
        if(&execution.memory!=&memory_)throw std::logic_error("kernel attached to wrong memory");
        execution.kernel=this;
        execution.set_checkpoint([](KernelAbi& k){k.checkpoint();});
        execution.set_site_checkpoint([](KernelAbi& k,uint32_t pc){k.checkpoint(pc);});
        apc_call_=[&execution](uint32_t routine,void* context){
            execution.call(routine,*static_cast<C*>(context));
        };
        thread_runner([&execution](uint32_t address){return execution.lookup(address)!=nullptr;},
            [this,&execution](uint32_t address,const std::array<uint32_t,4>& a){
                C ctx{};bind(ctx);ctx.r3.u64=a[0];ctx.r4.u64=a[1];ctx.r5.u64=a[2];ctx.r6.u64=a[3];
                execution.call(address,ctx);
                return uint32_t(ctx.r3.u64);
            });
    }
    // Explicitly supported Xbox kernel ordinals; unsupported calls return
    // false WITHOUT mutating inputs or fabricating a success status.
    static bool supports(uint16_t ordinal) noexcept;
    struct Result { uint32_t value=0; bool writes_r3=true; };
    struct TitleExit:std::exception {const char* what()const noexcept override{return "TITLE REQUESTED EXIT";}};
    bool invoke(uint16_t ordinal,const KernelArgs& args,Result& result,std::optional<uint64_t> wide_r4={},std::optional<double> f1={});
    bool invoke_xam(uint16_t,const KernelArgs&,KernelObjects::Result&,
                    std::optional<uint64_t> wide_r3={},std::optional<uint64_t> wide_r10={},
                    std::optional<uint64_t> wide_r6={});
    template<class C> bool dispatch_xam(uint16_t ordinal,C& c) {
        KernelObjects::Result r;
        KernelArgs args{uint32_t(c.r3.u64),uint32_t(c.r4.u64),uint32_t(c.r5.u64),uint32_t(c.r6.u64),uint32_t(c.r7.u64),uint32_t(c.r8.u64),uint32_t(c.r9.u64),uint32_t(c.r10.u64),0};
        if(ordinal==0x259){
            uint64_t slot=uint64_t(uint32_t(c.r1.u64))+0x54;
            if(slot+4>GuestMemory::address_limit)throw Fault(FaultCode::range,uint32_t(slot),4);
            args[8]=memory_.load<uint32_t>(uint32_t(slot));
        }
        if(!invoke_xam(ordinal,args,r,c.r3.u64,c.r10.u64,c.r6.u64))return false;
        if(r.writes_r3)c.r3.u64=r.value;
        return true;
    }
    // Extremely frequent SDK query; read the current guest KTHREAD field
    // directly, not a constant, and preserve the normal import trace.
    uint32_t current_process_type()const {return memory_.load<uint8_t>(thread().kthread+0x73);}
    template<class C> bool dispatch(uint16_t ordinal,C& c,std::optional<double> f1={}) {
        if(ordinal==0x66){c.r3.u64=current_process_type();return true;}
        if(KernelFormat::supports(ordinal)){
            uint32_t value=format_.invoke(ordinal,{c.r3.u64,c.r4.u64,c.r5.u64,c.r6.u64,c.r7.u64,c.r8.u64,c.r9.u64,c.r10.u64},uint32_t(c.r1.u64));
            c.r3.u64=uint64_t(int64_t(int32_t(value)));
            return true;
        }
        Result r;
        KernelArgs args{uint32_t(c.r3.u64),uint32_t(c.r4.u64),uint32_t(c.r5.u64),
                        uint32_t(c.r6.u64),uint32_t(c.r7.u64),uint32_t(c.r8.u64),
                        uint32_t(c.r9.u64),uint32_t(c.r10.u64),0};
        unsigned stack_args=ordinal==0x1c5?3:ordinal==0x25b?2:
                            ordinal==0xd2||ordinal==0xe4?1:0;
        for(unsigned i=0;i<stack_args;++i){
            // PPC64 parameter save slots 9-11: low 32 bits at +54,+5c,+64.
            uint64_t slot=uint64_t(uint32_t(c.r1.u64))+0x54+8*i;
            if(slot+4>GuestMemory::address_limit)throw Fault(FaultCode::range,uint32_t(slot),4);
            args[8+i]=memory_.load<uint32_t>(uint32_t(slot));
        }
        if(!invoke(ordinal,args,r,c.r4.u64,f1))return false;
        if(r.value==0xc0&&(ordinal==0x5a||ordinal==0xb0||ordinal==0xaf||ordinal==0xfd||ordinal==0xfe)){
            auto apc=take_apc();
            if(!apc_call_)throw std::runtime_error("no guest APC dispatcher");
            C callback=c;
            const uint32_t sp=uint32_t(c.r1.u64);
            if(sp<thread().stack.base+256||sp>uint64_t(thread().stack.base)+thread().stack.size)
                throw std::runtime_error("insufficient guest APC stack");
            callback.r1.u64=(sp-256)&~15u;
            memory_.store<uint32_t>(uint32_t(callback.r1.u64),sp);
            callback.r3.u64=apc.context;callback.r4.u64=apc.arg1;callback.r5.u64=apc.arg2;
            apc_call_(apc.routine,&callback);
        }
        if(r.writes_r3)c.r3.u64=r.value;
        return true;
    }
private:
    template<class C> static auto initialize_fpscr(C& c,int)->decltype(c.fpscr.InitHost(),void()){c.fpscr.InitHost();}
    template<class C> static void initialize_fpscr(C&,long){}
    struct ImportRecord {
        const char* name=nullptr;uint32_t sequence=0,lr=0,thread=0,result=0;
        std::array<uint32_t,5> arguments{};
        bool returned=false;
    };
    std::array<ImportRecord,32> import_trace_{};
    uint32_t trace_sequence_=0;
    struct AtomicProgress {
        std::atomic<uint32_t> sequence{0},site{0},thread{0},lr{0},phase{0},mmio{0};
        std::atomic<uint32_t> gpu_read{0},gpu_write{0},frames{0},yields{0},imports{0};
        std::atomic<const char*> import{nullptr};
        std::atomic<uint32_t> gpu_wait_header{0},gpu_wait_address{0},gpu_wait_value{0},gpu_wait_ref{0},
            gpu_wait_mask{0},gpu_wait_info{0},gpu_wait_state{0};
        std::atomic<uint32_t> alloc_calls{0},alloc_fail{0},alloc_status{0},alloc_base{0},alloc_size{0},alloc_flags{0},alloc_debug{0};
        std::atomic<uint32_t> alloc_peak{0},backing{0},metadata{0};
        std::atomic<uint32_t> backing_retained{0},backing_native{0},backing_reusable{0},backing_segments{0},alloc_reason{0},alloc_cached{0};
    } progress_;
    std::chrono::steady_clock::time_point last_yield_{};
    struct VmFailure {
        uint32_t bytes=0,flags=0,protect=0;
        size_t backing=0,mapped=0;
        std::chrono::steady_clock::time_point until{};
    } vm_failure_;
    void publish_progress(uint32_t phase,uint32_t site=0,uint32_t mmio=0);
    bool mmio_read(uint32_t,unsigned,uint64_t&);
    bool mmio_write(uint32_t,unsigned,uint64_t);
    bool trace_enabled_=false;
#ifndef __vita__
    std::function<void(const char*)> observer_;
#endif
    GuestMemory& memory_;
    VirtualArena arena_,large_arena_;
    VirtualArena& virtual_arena(uint32_t address)noexcept{return address>=0x40000000?large_arena_:arena_;}
    PhysicalArena physical_;
    GpuRing gpu_;
    XmaDevice xma_;
    KernelObjects objects_;
    KernelPool pool_;
    PlatformAbi platform_;
    KernelContent content_;
    KernelModule module_;
    KernelRtl rtl_;
    KernelFormat format_;
    KernelDeferred deferred_;
    AudioTransport audio_;
    bool dpc_worker_=false,video_engines_=false,video_irq_worker_=false;
    bool video_clock_gating_=true;
    uint32_t video_identifier_=0,video_system_buffer_=0,video_system_buffer_size_=0;
    std::array<uint16_t,4> video_scaling_{};
    std::vector<std::pair<uint32_t,uint32_t>> title_notifications_;

    uint32_t video_irq_=0,video_irq_data_=0;
    std::deque<uint8_t> video_irq_pending_;
    void set_thread_cpu(Thread&,uint8_t);
    uint32_t l2_owner_=0,l2_depth_=0;
    void graphics_interrupt(uint32_t routine,uint32_t data);
    Thread thread_{};
    GuestScheduler scheduler_;
    XexLayout thread_layout_{};
    std::map<uint32_t,Thread> workers_;
    uint32_t next_thread_id_=2;
    std::function<bool(uint32_t)> lookup_;
    std::function<uint32_t(uint32_t,const std::array<uint32_t,4>&)> run_;
    struct ThreadExit{uint32_t code;};
    struct Apc {uint32_t routine,context,arg1,arg2;};
    std::map<uint32_t,std::deque<Apc>> apcs_;
    struct PendingOverlap {
        uint32_t thread,routine;
        std::function<void(bool)> event;
        GuestScheduler::Clock::time_point at;
        uint32_t result=0,length=0;
    };
    std::map<uint32_t,PendingOverlap> overlaps_;
    GuestScheduler::Deadline pump_services();
    uint32_t prepare_overlap(uint32_t);
    void publish_overlap(uint32_t,KernelContent::Outcome);
    std::set<uint32_t> xam_allocations_;
    std::function<void(uint32_t,void*)> apc_call_;
    bool apc_pending(uint32_t)const;
    bool queue_apc(uint32_t,Apc,bool reserved=false);
    Apc take_apc();
    Thread make_thread(const XexLayout&,uint32_t,uint32_t,uint32_t);
    void reap_threads();
    uint32_t create_thread(const KernelArgs&);
    uint32_t create_worker(const KernelArgs&,std::function<uint32_t()>);
    void ensure_dpc_worker(uint32_t routine);
    uint32_t register_audio(uint32_t descriptor,uint32_t handle_out);
    void finish_thread(uint32_t,uint32_t);
    void clear_tls_slot(uint32_t);

    std::vector<bool> tls_used_;
    uint32_t allocate(uint32_t bp,uint32_t sp,uint32_t flags,uint32_t protect,uint32_t debug);
    uint32_t free(uint32_t bp,uint32_t sp,uint32_t flags,uint32_t debug);
};
}
