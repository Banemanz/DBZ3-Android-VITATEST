#include "vita_recomp/kernel_abi.hpp"
#include "vita_recomp/kernel_hash.hpp"
#include "vita_recomp/host_services.hpp"
#include "vita_recomp/render_core.hpp"
#include "vita_recomp/unicode_upper.hpp"
#include <chrono>
#include <algorithm>
#include <limits>
#include <cmath>

namespace vita_recomp {
namespace {
constexpr uint32_t page=GuestMemory::page_size,gran=65536;
constexpr uint32_t invalid=0xc000000d,no_memory=0xc0000017,not_allocated=0xc00000a0;
constexpr uint32_t commit=0x1000,reserve=0x2000,decommit=0x4000,release=0x8000,top_down=0x100000, nozero=0x00800000, large_pages=0x20000000, heap=0x40000000;
uint64_t round_up(uint64_t n,uint32_t a){return (n+a-1)&~uint64_t(a-1);}
uint64_t filetime(){
    using namespace std::chrono;
    constexpr uint64_t epoch=116444736000000000ull;
    return epoch+duration_cast<duration<int64_t,std::ratio<1,10000000>>>(system_clock::now().time_since_epoch()).count();
}
void range(uint32_t a,uint64_t n){
    if(uint64_t(a)+n>GuestMemory::address_limit)throw Fault(FaultCode::range,a,size_t(n));
}
}
void KernelAbi::publish_progress(uint32_t phase,uint32_t site,uint32_t mmio){
    if(!trace_enabled_)return;
    auto& p=progress_;
    p.phase.store(phase,std::memory_order_relaxed);
    p.thread.store(scheduler_.current(),std::memory_order_relaxed);
    if(site)p.site.store(site,std::memory_order_relaxed);
    if(mmio)p.mmio.store(mmio,std::memory_order_relaxed);
    p.gpu_read.store(gpu_.read_pointer(),std::memory_order_relaxed);
    p.gpu_write.store(gpu_.write_pointer(),std::memory_order_relaxed);
    p.frames.store(uint32_t(gpu_.presented_frames()),std::memory_order_relaxed);
    auto w=gpu_.wait_status();
    p.gpu_wait_header.store(w.header,std::memory_order_relaxed);
    p.gpu_wait_address.store(w.address,std::memory_order_relaxed);
    p.gpu_wait_value.store(w.value,std::memory_order_relaxed);
    p.gpu_wait_ref.store(w.reference,std::memory_order_relaxed);
    p.gpu_wait_mask.store(w.mask,std::memory_order_relaxed);
    p.gpu_wait_info.store(w.info,std::memory_order_relaxed);
    p.gpu_wait_state.store(uint32_t(w.state),std::memory_order_relaxed);
    p.sequence.fetch_add(1,std::memory_order_release);
}
KernelAbi::ProgressSnapshot KernelAbi::progress_snapshot()const noexcept{
    auto& p=progress_;ProgressSnapshot s;
    s.sequence=p.sequence.load(std::memory_order_acquire);
    s.site=p.site.load(std::memory_order_relaxed);s.thread=p.thread.load(std::memory_order_relaxed);
    s.lr=p.lr.load(std::memory_order_relaxed);s.phase=p.phase.load(std::memory_order_relaxed);
    s.mmio=p.mmio.load(std::memory_order_relaxed);s.gpu_read=p.gpu_read.load(std::memory_order_relaxed);
    s.gpu_write=p.gpu_write.load(std::memory_order_relaxed);s.frames=p.frames.load(std::memory_order_relaxed);
    s.yields=p.yields.load(std::memory_order_relaxed);s.imports=p.imports.load(std::memory_order_relaxed);
    s.import=p.import.load(std::memory_order_relaxed);
    s.alloc_calls=p.alloc_calls.load();s.alloc_fail=p.alloc_fail.load();
    s.alloc_status=p.alloc_status.load();s.alloc_base=p.alloc_base.load();s.alloc_size=p.alloc_size.load();
    s.alloc_flags=p.alloc_flags.load();s.alloc_debug=p.alloc_debug.load();
    s.alloc_peak=p.alloc_peak.load();s.backing=p.backing.load();s.metadata=p.metadata.load();
    s.backing_retained=p.backing_retained.load();s.backing_native=p.backing_native.load();
    s.backing_reusable=p.backing_reusable.load();s.backing_segments=p.backing_segments.load();
    s.alloc_reason=p.alloc_reason.load();s.alloc_cached=p.alloc_cached.load();
    s.gpu_wait={p.gpu_wait_header.load(),p.gpu_wait_address.load(),p.gpu_wait_value.load(),
        p.gpu_wait_ref.load(),p.gpu_wait_mask.load(),p.gpu_wait_info.load(),GpuRing::State(p.gpu_wait_state.load())};
    auto idle=scheduler_.idle_snapshot();s.idle_polls=idle.polls;s.waiting=idle.waiting;s.suspended=idle.suspended;
    return s;
}
bool KernelAbi::mmio_read(uint32_t a,unsigned n,uint64_t& v){
    if(trace_enabled_)publish_progress(4,0,a);
    auto ok=xma_.read(a,n,v)||gpu_.mmio_read(a,n,v);
    if(trace_enabled_)publish_progress(1);
    return ok;
}
bool KernelAbi::mmio_write(uint32_t a,unsigned n,uint64_t v){
    if(trace_enabled_)publish_progress(4,0,a);
    auto ok=xma_.write(a,n,v)||gpu_.mmio_write(a,n,v);
    if(trace_enabled_)publish_progress(1);
    return ok;
}
uint32_t KernelAbi::trace_begin(const char* name,uint32_t lr,const std::array<uint32_t,5>& args){
    uint32_t ticket=0;
    if(trace_enabled_){
        if(++trace_sequence_==0)++trace_sequence_;
        ticket=trace_sequence_;
        auto& r=import_trace_[(ticket-1)%import_trace_.size()];
        r={name,ticket,lr,scheduler_.current(),0,args,false};
        progress_.import.store(name,std::memory_order_relaxed);
        progress_.lr.store(lr,std::memory_order_relaxed);
        progress_.imports.store(ticket,std::memory_order_relaxed);
        // Import hot path: maintain the complete bounded crash history,
        // but sample GPU/wait telemetry at checkpoints and MMIO only.
        progress_.thread.store(r.thread,std::memory_order_relaxed);
        progress_.phase.store(2,std::memory_order_relaxed);
        progress_.sequence.fetch_add(1,std::memory_order_release);
    }
#ifndef __vita__
    if(observer_)observer_(name);
#endif
    return ticket;
}
void KernelAbi::trace_end(uint32_t ticket,uint32_t r3)noexcept{
    if(!ticket)return;
    auto& r=import_trace_[(ticket-1)%import_trace_.size()];
    if(r.sequence==ticket){r.result=r3;r.returned=true;}
    progress_.phase.store(1,std::memory_order_relaxed);
}
void KernelAbi::dump_import_trace(FILE* f)const noexcept{
    if(!f||!trace_sequence_)return;
    auto count=std::min(trace_sequence_,uint32_t(import_trace_.size()));
    std::fprintf(f,"LAST %u GUEST IMPORTS (r3-r7)\n",count);
    for(uint32_t i=trace_sequence_-count+1,n=0;n<count;++i,++n){
        const auto& r=import_trace_[(i-1)%import_trace_.size()];
        if(r.sequence!=i||!r.name)continue;
        std::fprintf(f,"%08x T%08x %s %08x %08x %08x %08x %08x",r.lr,r.thread,r.name,
            r.arguments[0],r.arguments[1],r.arguments[2],r.arguments[3],r.arguments[4]);
        if(r.returned)std::fprintf(f," -> %08x\n",r.result);
        else std::fprintf(f," -> NOT RETURNED\n");
    }
    std::fflush(f);
}
KernelAbi::Thread KernelAbi::make_thread(const XexLayout& l,uint32_t stack_base,uint32_t state_base,uint32_t id){
    const uint32_t slots=l.tls_slots?l.tls_slots:1024;
    const uint32_t stack_size=l.stack_size?l.stack_size:256*1024;
    uint64_t tls_bytes=uint64_t(slots)*4+l.tls_data_size;
    if(slots>1024||tls_bytes>1024*1024||l.tls_raw_size>l.tls_data_size||
       (l.tls_raw_size&& !l.tls_raw_address)||stack_size<page||stack_size%page)
        throw std::runtime_error("unsupported guest bootstrap layout");
    const uint32_t state_bytes=uint32_t(round_up(page*2+tls_bytes,page));
    if(uint64_t(state_base)+state_bytes>UINT32_MAX)throw std::runtime_error("invalid guest thread state range");
    auto stack=allocate_guest_stack(memory_,stack_base,stack_size);
    if(!memory_.commit(state_base,state_bytes)){
        memory_.unmap(stack.base,stack.size);throw std::runtime_error("cannot map guest thread state");
    }
    Thread t{stack,state_base,state_base+page,state_base+page*2,
             state_base+page*2+l.tls_data_size,slots,state_bytes,id};
    try {
        if(l.tls_raw_size) {
            auto raw=memory_.raw_read(l.tls_raw_address,l.tls_raw_size);
            memory_.write(t.tls,raw,l.tls_raw_size);
        }
        auto w=[&](uint32_t a,uint32_t off,uint32_t v){memory_.store<uint32_t>(a+off,v);};
        auto b=[&](uint32_t a,uint32_t off,uint8_t v){memory_.store<uint8_t>(a+off,v);};
        const uint32_t p=t.pcr,k=t.kthread,high=stack.base+stack.size,prcb=p+0x100;
        w(p,0,t.tls);memory_.store<uint64_t>(p+0x30,p);
        w(p,0x70,high);w(p,0x74,stack.base);w(p,0x100,k);w(p,0x110,1);w(p,0x2a8,prcb);
        b(k,0,6);w(k,8,k+8);w(k,12,k+8);w(k,0x10,k+0x10);w(k,0x14,k+0x10);
        w(k,0x5c,high);w(k,0x60,stack.base);w(k,0x64,high-240);w(k,0x68,t.dynamic_tls);
        b(k,0x72,1);b(k,0x73,1);w(k,0x9c,0xfdffd7ff);
        w(k,0xc0,prcb);w(k,0xc4,prcb);w(k,0xd0,high);
        for(uint32_t off:{0x74u,0x7cu,0x144u,0x154u}){w(k,off,k+off);w(k,off+4,k+off);}
        memory_.store<uint64_t>(k+0x130,filetime());
        w(k,0x14c,id);w(k,0x150,l.image.entry);w(k,0x17c,1);
    } catch(...){memory_.unmap(state_base,state_bytes);memory_.unmap(stack.base,stack.size);throw;}
    return t;
}

KernelAbi::Thread KernelAbi::bootstrap(const XexLayout& l,uint32_t stack_base,uint32_t state_base){
    if(thread_.pcr)throw std::logic_error("bootstrap thread already initialized");
    auto t=make_thread(l,stack_base,state_base,1);
    try{
        tls_used_.resize(t.slots,false);
        thread_layout_.stack_size=l.stack_size;thread_layout_.tls_slots=l.tls_slots;
        thread_layout_.tls_raw_address=l.tls_raw_address;thread_layout_.tls_raw_size=l.tls_raw_size;
        thread_layout_.tls_data_size=l.tls_data_size;
        objects_.set_bootstrap_thread(t.kthread);scheduler_.bootstrap(t.kthread);objects_.scheduler(scheduler_);
        scheduler_.set_pump([this]{return pump_services();});
        objects_.apc_provider([this](uint32_t p){return apc_pending(p);},
            [this](uint32_t routine){
                auto i=apcs_.find(scheduler_.current());
                size_t pending=0;for(auto& q:overlaps_)if(q.second.thread==scheduler_.current()&&q.second.routine)++pending;
                return apc_call_&&lookup_&&lookup_(routine)&&pending+(i==apcs_.end()?0:i->second.size())<64;
            },
            [this](uint32_t routine,uint32_t context,uint32_t arg1,uint32_t arg2){
                return queue_apc(scheduler_.current(),{routine,context,arg1,arg2});
            });
    }catch(...){memory_.unmap(t.pcr,t.state_size);memory_.unmap(t.stack.base,t.stack.size);throw;}
    thread_=t;return t;
}
const KernelAbi::Thread& KernelAbi::thread()const{
    auto p=scheduler_.current();
    if(!p||p==thread_.kthread)return thread_;
    return workers_.at(p);
}
bool KernelAbi::apc_pending(uint32_t p)const{
    auto i=apcs_.find(p);
    return apc_call_&&i!=apcs_.end()&&!i->second.empty()&&memory_.load<uint32_t>(p+0xb0)==0;
}
bool KernelAbi::queue_apc(uint32_t p,Apc apc,bool reserved){
    if(!apc_call_||!lookup_||!lookup_(apc.routine)||
       (p!=thread_.kthread&&!workers_.count(p))||memory_.load<uint8_t>(p+0xbe))return false;
    auto& queue=apcs_[p];
    size_t pending=0;
    for(auto& q:overlaps_)if(q.second.thread==p&&q.second.routine)++pending;
    if(queue.size()+pending>=64&&(!reserved||queue.size()+pending>64))return false;
    queue.push_back(apc);memory_.store<uint8_t>(p+0x8a,1);return true;
}
KernelAbi::Apc KernelAbi::take_apc(){
    auto p=scheduler_.current();
    if(!apc_pending(p))throw std::logic_error("APC status without eligible APC");
    auto& q=apcs_.at(p);auto apc=q.front();q.pop_front();
    if(q.empty()){apcs_.erase(p);memory_.store<uint8_t>(p+0x8a,0);}
    return apc;
}
void KernelAbi::clear_tls_slot(uint32_t slot){
    memory_.store<uint32_t>(thread_.dynamic_tls+slot*4,0);
    for(auto& entry:workers_)memory_.store<uint32_t>(entry.second.dynamic_tls+slot*4,0);
}
void KernelAbi::reap_threads(){
    for(auto it=workers_.begin();it!=workers_.end();){
        auto& t=it->second;
        if(scheduler_.finished(t.kthread)&&objects_.reap_thread(t.kthread)){
            scheduler_.detach(t.kthread);
            memory_.unmap(t.pcr,t.state_size);
            if(t.stack.size)memory_.unmap(t.stack.base,t.stack.size);
            it=workers_.erase(it);
        }else ++it;
    }
}
void KernelAbi::finish_thread(uint32_t p,uint32_t code){
    auto& t=workers_.at(p);
    memory_.store<uint32_t>(p+0x140,code);
    memory_.store<uint64_t>(p+0x138,filetime());
    apcs_.erase(p);memory_.store<uint8_t>(p+0x8a,0);
    // Thread slots can be reused; never send an old completion to a new
    // occupant of the same guest KTHREAD address. Drop the record if its
    // storage is in this thread's soon-to-be-released stack/state.
    for(auto it=overlaps_.begin();it!=overlaps_.end();){
        auto& q=it->second;
        auto in=[&](uint32_t lo,uint32_t size){
            return size&&uint64_t(it->first)<uint64_t(lo)+size&&uint64_t(it->first)+28>lo;
        };
        if(in(t.stack.base,t.stack.size)||in(t.pcr,t.state_size)){
            memory_.store<uint32_t>(it->first,q.result);
            memory_.store<uint32_t>(it->first+4,q.length);
            memory_.store<uint32_t>(it->first+24,q.result?0x80070000u|(q.result&0xffff):0);
            q.event(true);it=overlaps_.erase(it);continue;
        }
        if(q.thread==p){q.thread=0;q.routine=0;}
        ++it;
    }
    memory_.store<uint8_t>(p+0xbe,1);
    memory_.store<uint32_t>(p+4,1);
    // Only the compiled host stack is live here. The guest's stack no longer
    // contains resumable frames; preserve the dispatcher and TLS until close.
    if(t.stack.size){memory_.unmap(t.stack.base,t.stack.size);t.stack.size=0;}
}
uint32_t KernelAbi::create_thread(const KernelArgs& a){
    if(!lookup_||!run_)return 0xc00000bb;
    // Implement suspended/user threads; decline system/unknown flags.
    if(!a[4]||(a[6]&~1u)||!lookup_(a[3]?a[3]:a[4])||!lookup_(a[4]))return invalid;
    return create_worker(a,[this,a]{
        auto value=run_(a[3]?a[3]:a[4],{a[3]?a[4]:a[5],a[3]?a[5]:0,0,0});
        return a[3]?0u:value;
    });
}
uint32_t KernelAbi::create_worker(const KernelArgs& a,std::function<uint32_t()> job){
    if(a[0])memory_.check_write(a[0],4,4);
    if(a[2])memory_.check_write(a[2],4,4);
    reap_threads();
    constexpr uint32_t first=0x71000000,end=0x7f000000,stride=0x400000;
    uint32_t state=first;
    for(;state<end;state+=stride)if(!workers_.count(state+page))break;
    if(state>=end||next_thread_id_==UINT32_MAX)return no_memory;
    uint64_t requested=a[1]?a[1]:(thread_layout_.stack_size?thread_layout_.stack_size:256*1024);
    requested=std::max<uint64_t>(0x4000,round_up(requested,page));
    if(requested>0x2e0000)return no_memory;
    auto l=thread_layout_;l.stack_size=uint32_t(requested);l.image.entry=a[4];
    Thread t{};
    try{t=make_thread(l,state+0x120000,state,next_thread_id_);}
    catch(const std::runtime_error&){return no_memory;}
    auto rollback=[&]{memory_.unmap(t.pcr,t.state_size);memory_.unmap(t.stack.base,t.stack.size);};
    uint32_t h=0;
    try{
        workers_.emplace(t.kthread,t);
        h=objects_.register_thread(t.kthread);
        if(h){
            memory_.store<uint32_t>(t.kthread+0x16c,a[6]);
            memory_.store<uint8_t>(t.kthread+0xbc,uint8_t(a[6]&1));
            if(scheduler_.create(t.kthread,a[6]&1,[this,p=t.kthread,job=std::move(job)]{
                uint32_t exit=0;
                try{exit=job();}
                catch(const ThreadExit& e){exit=e.code;}
                finish_thread(p,exit);
            })){
                ++next_thread_id_;
                if(a[0])memory_.store<uint32_t>(a[0],h);
                else {KernelObjects::Result r;objects_.invoke(0xcf,{h},r);}
                if(a[2])memory_.store<uint32_t>(a[2],t.id);
                return 0;
            }
        }
    }catch(...){if(h)objects_.discard_thread(t.kthread,h);workers_.erase(t.kthread);rollback();throw;}
    if(h)objects_.discard_thread(t.kthread,h);
    workers_.erase(t.kthread);rollback();return no_memory;
}

void KernelAbi::ensure_dpc_worker(uint32_t routine){
    if(!lookup_||!run_||!lookup_(routine))throw std::runtime_error("unregistered DPC routine");
    if(dpc_worker_)return;
    auto status=create_worker({0,0,0,0,routine,0,0},[this]{
        for(;;){
            auto status=scheduler_.wait([this]()->std::optional<uint32_t>{
                return deferred_.pending()?std::optional<uint32_t>(0):std::nullopt;
            },{});
            if(status){dpc_worker_=false;return status;}
            auto d=deferred_.pop();auto irql=thread().pcr+0x18;
            memory_.store<uint8_t>(irql,2);
            try{run_(d.routine,{d.address,d.context,d.arg1,d.arg2});}
            catch(...){memory_.store<uint8_t>(irql,0);dpc_worker_=false;throw;}
            memory_.store<uint8_t>(irql,0);
            scheduler_.yield();
        }
    });
    if(status)throw std::runtime_error("cannot create DPC worker");
    dpc_worker_=true;
}

void KernelAbi::set_thread_cpu(Thread& t,uint8_t cpu){
    if(cpu>=6)throw std::invalid_argument("guest CPU index");
    t.active_cpu=cpu;
    memory_.store<uint8_t>(t.kthread+0xbf,cpu);
    memory_.store<uint8_t>(t.pcr+0x10c,cpu);
    memory_.store<uint32_t>(t.pcr+0x110,1u<<cpu);
}
void KernelAbi::graphics_interrupt(uint32_t routine,uint32_t data){
    if(!routine){video_irq_=video_irq_data_=0;video_irq_pending_.clear();gpu_.set_interrupt_sink({});return;}
    if(!video_engines_||!lookup_||!run_||!lookup_(routine))
        throw std::invalid_argument("graphics interrupt requires initialized backend and callable guest routine");
    if(!video_irq_worker_){
        auto status=create_worker({0,0,0,0,routine,0,0},[this]{
            using Clock=GuestScheduler::Clock;
            constexpr auto period=std::chrono::microseconds(16667);
            auto next=Clock::now()+period;
            for(;;){
                auto result=scheduler_.wait([this]()->std::optional<uint32_t>{
                    return !video_irq_||!video_irq_pending_.empty()?std::optional<uint32_t>(0):std::nullopt;
                },next);
                if(!video_irq_){video_irq_worker_=false;return 0u;}
                if(result&&result!=GuestScheduler::timeout){video_irq_worker_=false;return result;}
                uint32_t source;uint8_t cpu=2;
                auto now=Clock::now();
                if(now>=next){source=0;next=now+period;} // virtual 60 Hz vblank, no backlog flood
                else if(!video_irq_pending_.empty()){source=1;cpu=video_irq_pending_.front();video_irq_pending_.pop_front();}
                else continue;
                set_thread_cpu(workers_.at(scheduler_.current()),cpu);
                auto irql=thread().pcr+0x18;
                memory_.store<uint8_t>(irql,2);
                gpu_.set_vblank(source==0);
                try{
                    if(source==0&&gpu_.pending()){
                        auto p=gpu_.pump();
                        if(p.state==GpuRing::State::unsupported)throw std::runtime_error("unsupported GPU packet "+gpu_.pending_packet());
                    }
                    run_(video_irq_,{source,video_irq_data_,0,0});
                }
                catch(...){gpu_.set_vblank(false);memory_.store<uint8_t>(irql,0);video_irq_worker_=false;throw;}
                gpu_.set_vblank(false);
                memory_.store<uint8_t>(irql,0);
                scheduler_.yield();
            }
        });
        if(status)throw std::runtime_error("graphics interrupt worker creation failed");
        video_irq_worker_=true;
    }
    video_irq_=routine;video_irq_data_=data;video_irq_pending_.clear();
    gpu_.set_interrupt_sink([this](uint32_t mask){
        if(!video_irq_)return false;
        uint32_t count=0;
        for(uint32_t bits=mask;bits;bits>>=1)count+=bits&1;
        if(count>64-video_irq_pending_.size())return false;
        for(uint8_t cpu=0;cpu<6;++cpu)if(mask&(1u<<cpu))video_irq_pending_.push_back(cpu);
        return true;
    });
}

uint32_t KernelAbi::register_audio(uint32_t desc,uint32_t out){
    constexpr uint32_t invalid_arg=0x80070057,fail=0x80004005,oom=0x8007000e;
    if(!desc||!out||!lookup_||!run_)return invalid_arg;
    memory_.check_read(desc,8,4);memory_.check_write(out,4,4);
    auto routine=memory_.load<uint32_t>(desc),arg=memory_.load<uint32_t>(desc+4);
    if(!routine||!lookup_(routine))return invalid_arg;
    if(!audio_.start())return fail;
    auto h=audio_.add_client();if(!h)return oom;
    uint32_t wrapper=0;
    try{
        wrapper=pool_.allocate(4,0x41756430,true);
        if(wrapper){
            memory_.store<uint32_t>(wrapper,arg);
            auto status=create_worker({0,0,0,0,routine,0,0},[this,h,routine,wrapper]{
                // Produce at most one native output batch per turn, rather
                // than scheduling another guest thread after every 256
                // samples. Recompiled checkpoints still allow preemption.
                while(audio_.registered(h)&&audio_.healthy()){
                    unsigned produced=0;
                    for(;produced<AudioTransport::output_batch&&audio_.ready(h);++produced){
                        const auto before=audio_.submissions(h);
                        audio_.note_callback();
                        run_(routine,{wrapper,0,0,0});
                        if(!audio_.registered(h)||audio_.submissions(h)==before)break;
                    }
                    if(!audio_.registered(h)||!audio_.healthy())break;
                    if(produced==AudioTransport::output_batch){scheduler_.yield();continue;}
                    // A full queue becomes runnable immediately on the next
                    // scheduler pump after consumption. If the guest callback
                    // could not produce a block, don't spin on ready().
                    const bool full=!audio_.ready(h);
                    scheduler_.wait([this,h,full]()->std::optional<uint32_t>{
                        if(!audio_.registered(h)||!audio_.healthy()||(full&&audio_.ready(h)))return 0u;
                        return {};
                    },GuestScheduler::after_ticks(53330),0);
                }
                audio_.remove_client(h);pool_.release(wrapper);return 0u;
            });
            if(!status){memory_.store<uint32_t>(out,h);return 0;}
        }
    }catch(...){audio_.remove_client(h);if(wrapper)pool_.release(wrapper);throw;}
    audio_.remove_client(h);if(wrapper)pool_.release(wrapper);return oom;
}

uint32_t KernelAbi::allocate(uint32_t bp,uint32_t sp,uint32_t flags,uint32_t protect,uint32_t debug){
    uint32_t base=0,size=0;
    auto finish=[&](uint32_t status,uint32_t reason=0){
        if(trace_enabled_){
            auto& p=progress_;
            p.alloc_base.store(base);p.alloc_size.store(size);p.alloc_flags.store(flags);p.alloc_debug.store(debug);
            p.alloc_status.store(status);auto calls=p.alloc_calls.fetch_add(1,std::memory_order_relaxed)+1;
            if(status)p.alloc_fail.fetch_add(1);
            auto backing=uint32_t(memory_.committed_bytes());p.backing.store(backing);
            p.alloc_peak.store(std::max(backing,p.alloc_peak.load()));
            p.alloc_reason.store(reason);
            if(reason==4)p.alloc_cached.fetch_add(1,std::memory_order_relaxed);
            if(calls==1||!(calls&255)||!status||(status&&p.alloc_fail.load()==1)){
                auto stats=memory_.backing_stats();
                p.backing_retained.store(uint32_t(stats.retained));p.backing_native.store(uint32_t(stats.native));
                p.backing_reusable.store(uint32_t(stats.available));p.backing_segments.store(uint32_t(stats.segments));
                p.metadata.store(uint32_t(memory_.metadata_bytes()));
            }
        }
        return status;
    };
    if(!bp||!sp||bp==sp||!(flags&(reserve|commit))||(flags&~(reserve|commit|top_down|nozero|large_pages|heap))||
       (protect!=2&&protect!=4))return finish(invalid);
    // The upstream ABI treats debug-memory requests as ordinary guest heap
    // allocations on non-devkit hosts. Verify writable in/out words.
    memory_.check_write(bp,4,4);memory_.check_write(sp,4,4);
    base=memory_.load<uint32_t>(bp);size=memory_.load<uint32_t>(sp);
    if(!size)return finish(invalid);
    const uint64_t magnitude=(size&0x80000000u)?0x100000000ull-uint64_t(size):size;
    auto& arena=base?virtual_arena(base):flags&large_pages?large_arena_:arena_;
    const auto unit=arena.page_size();
    uint32_t start=base&~(unit-1);
    // Xbox rounds the base down and the requested size up independently.
    uint64_t bytes=round_up(magnitude,base?unit:gran);
    if(!bytes||bytes>UINT32_MAX||uint64_t(start)+bytes>UINT32_MAX)return finish(invalid);
    // A commit-only request at an unused fixed address also reserves that
    // region (Xenia/ReXGlue AllocFixed). Do not overwrite existing ranges.
    bool fresh=!base||(flags&reserve)||!arena.allocation_size(start);
    uint32_t address=start;
    if(fresh&&(flags&commit)&&bytes>memory_.budget_bytes()-memory_.committed_bytes())return finish(no_memory,1);
    // The guest may probe a heap by reducing its request by 1 KiB, even
    // though 64 consecutive requests round to the identical 64 KiB size.
    // Briefly remember a real backing failure at this exact size/state.
    // Expire promptly and retry immediately after guest memory changes.
    const bool probe=!base&&(flags&commit);
    const auto now=std::chrono::steady_clock::now();
    if(probe&&vm_failure_.bytes==bytes&&vm_failure_.flags==flags&&vm_failure_.protect==protect&&
       vm_failure_.backing==memory_.committed_bytes()&&vm_failure_.mapped==memory_.mapped_pages()&&
       now<vm_failure_.until)return finish(no_memory,4);
    if(fresh){address=arena.reserve(uint32_t(bytes),start,flags&top_down,protect);if(!address)return finish(no_memory,2);}
    if(flags&commit&&!arena.commit(address,uint32_t(bytes),protect==4)){
        if(fresh)arena.release(address);
        if(probe)vm_failure_={uint32_t(bytes),flags,protect,memory_.committed_bytes(),memory_.mapped_pages(),
                              std::chrono::steady_clock::now()+std::chrono::milliseconds(200)};
        return finish(no_memory,3);
    }
    vm_failure_={};
    memory_.store<uint32_t>(bp,address);memory_.store<uint32_t>(sp,uint32_t(bytes));
    return finish(0);
}
uint32_t KernelAbi::free(uint32_t bp,uint32_t sp,uint32_t flags,uint32_t debug){
    if(!bp||!sp||bp==sp||debug||(flags!=release&&flags!=decommit))return invalid;
    memory_.check_write(bp,4,4);memory_.check_write(sp,4,4);
    uint32_t base=memory_.load<uint32_t>(bp),size=memory_.load<uint32_t>(sp);
    // In/out pointers cannot be within the region being freed, or their
    // subsequent return-value stores would access unmapped memory.
    VirtualArena::Query q{};
    auto& arena=virtual_arena(base);
    if(!base||!arena.query(base,q))return not_allocated;
    if(flags==release){
        if(base!=q.allocation_base)return invalid;
        uint32_t extent=q.bytes;VirtualArena::Query next{};
        while(uint64_t(base)+extent<=UINT32_MAX&&arena.query(base+extent,next)&&next.allocation_base==base)extent+=next.bytes;
        if((bp>=base&&bp-base<extent)||(sp>=base&&sp-base<extent))return invalid;
        if(!arena.release(base))return not_allocated;
        size=extent;
    }else{
        auto unit=arena.page_size();
        uint32_t aligned=base&~(unit-1);
        auto bytes=round_up(uint64_t(size)+(base-aligned),unit);
        if(!size||bytes>UINT32_MAX||uint64_t(aligned)+bytes>UINT32_MAX||
           (bp>=aligned&&bp-aligned<bytes)||(sp>=aligned&&sp-aligned<bytes))return invalid;
        if(!arena.decommit(aligned,uint32_t(bytes)))return not_allocated;
        base=aligned;size=uint32_t(bytes);
    }
    memory_.store<uint32_t>(bp,base);memory_.store<uint32_t>(sp,size);return 0;
}
void KernelAbi::checkpoint(uint32_t site){
    const auto now=GuestScheduler::Clock::now();
    // Backedges cause many more checkpoints than prologues alone. Poll
    // frequently but avoid thousands of native condition-variable handoffs
    // per millisecond. Legacy zero-site callers retain their old semantics.
    if(site&&now-last_yield_<std::chrono::microseconds(500))return;
    // Publish once per actual poll/quantum rather than issuing 14 atomic
    // stores + a barrier on every instrumented hot-loop checkpoint.
    if(trace_enabled_)publish_progress(1,site);
    module_.refresh_timestamp(uint32_t(guest_timebase()/50000));
    if(!scheduler_.current())return;
    last_yield_=now;
    if(!guest_global_lock_held()&&memory_.load<uint8_t>(thread().pcr+0x18)<2){
        if(trace_enabled_)progress_.yields.fetch_add(1,std::memory_order_relaxed);
        scheduler_.yield();
    }else if(gpu_.pending()){
        // A real GPU command processor can run even while the Xenon CPU
        // masks guest interrupts or holds a spinlock. Pump only hardware
        // work here; never schedule guest callbacks in a critical region.
        if(trace_enabled_)publish_progress(3);
        auto result=gpu_.pump();
        if(result.state==GpuRing::State::unsupported)
            throw std::runtime_error("unsupported GPU packet "+gpu_.pending_packet());
        if(trace_enabled_)publish_progress(1);
    }
}
bool KernelAbi::supports(uint16_t id) noexcept {
    switch(id){
#define VITA_KERNEL_IMPORT(ordinal,name) case ordinal: return true;
#include "vita_recomp/kernel_imports.def"
#undef VITA_KERNEL_IMPORT
        default:return false;
    }
}
GuestScheduler::Deadline KernelAbi::pump_services(){
    if(trace_enabled_)publish_progress(3);
    module_.refresh_timestamp(uint32_t(guest_timebase()/50000));
    auto earliest=deferred_.pump();
    auto now=GuestScheduler::Clock::now();
    if(gpu_.pending()){
        auto progress=gpu_.pump();
        if(progress.state==GpuRing::State::unsupported)
            throw std::runtime_error("unsupported GPU packet "+gpu_.pending_packet());
        if(progress.state==GpuRing::State::budget||progress.state==GpuRing::State::blocked){
            // A blocked hardware condition may change independently of
            // the guest threads. Re-poll on a bounded host deadline even
            // when every guest thread is waiting and IRQs are masked.
            auto next=now+std::chrono::milliseconds(1);
            if(!earliest||next<*earliest)earliest=next;
        }
    }
    for(auto i=overlaps_.begin();i!=overlaps_.end();){
        auto p=i->first;auto& q=i->second;
        if(q.at>now){
            if(!earliest||q.at<*earliest)earliest=q.at;
            ++i;continue;
        }
        memory_.check_write(p,28,4);
        memory_.store<uint32_t>(p,q.result);
        memory_.store<uint32_t>(p+4,q.length);
        memory_.store<uint32_t>(p+24,q.result&0x80000000u?q.result:q.result?0x80070000u|(q.result&0xffff):0);
        // If the issuer exited, the event still completes; the APC is
        // cancelled. A live thread with a full APC queue is an explicit
        // failure, not silent loss of its callback.
        if(q.routine&&!queue_apc(q.thread,{q.routine,q.result,q.length,p},true)){
            bool alive=q.thread==thread_.kthread||(workers_.count(q.thread)&&!scheduler_.finished(q.thread));
            if(alive)throw std::runtime_error("overlapped completion APC queue failed");
        }
        q.event(true);
        i=overlaps_.erase(i);
    }
    if(trace_enabled_)publish_progress(1);
    return earliest;
}
uint32_t KernelAbi::prepare_overlap(uint32_t p){
    if(!p)return 0;
    if(!thread_.pcr||overlaps_.count(p))return 87;
    if(overlaps_.size()>=64)return 8;
    memory_.check_write(p,28,4);
    auto event=objects_.completion_event(memory_.load<uint32_t>(p+12));
    if(!event)return 6;
    const auto routine=memory_.load<uint32_t>(p+16);
    auto thread_id=scheduler_.current();
    if(routine&&(!apc_call_||!lookup_||!lookup_(routine)))return 87;
    // Reserve room before operating on persistent storage.
    if(routine){
        size_t callbacks=0;
        if(auto i=apcs_.find(thread_id);i!=apcs_.end())callbacks=i->second.size();
        for(auto& q:overlaps_)if(q.second.thread==thread_id&&q.second.routine)++callbacks;
        if(callbacks>=64)return 8;
    }
    overlaps_.emplace(p,PendingOverlap{thread_id,routine,std::move(event),
                       GuestScheduler::Clock::time_point::max(),0,0});
    return 0;
}
void KernelAbi::publish_overlap(uint32_t p,KernelContent::Outcome result){
    auto& q=overlaps_.at(p);
    q.result=result.status;q.length=result.length;
    q.event(false);
    memory_.store<uint32_t>(p,997);memory_.store<uint32_t>(p+4,0);
    memory_.store<uint32_t>(p+8,0xfffffffe); // issuer is captured by guest thread address internally
    memory_.store<uint32_t>(p+24,0);
    q.at=*GuestScheduler::after_ticks(10000); // defer at least a scheduler turn
}
bool KernelAbi::invoke_xam(uint16_t id,const KernelArgs& a,KernelObjects::Result& r,
                           std::optional<uint64_t> wide_r3,std::optional<uint64_t> wide_r10,std::optional<uint64_t> wide_r6){
    if(!PlatformAbi::supports(id))return false;
    r={};
    if(KernelContent::supports(id)){
        auto p=KernelContent::overlapped(id,a);
        if(p){
            if(auto error=prepare_overlap(p)){r.value=error;return true;}
        }
        try{
            auto result=content_.invoke(id,a,wide_r10.value_or(a[7]));
            if(p){publish_overlap(p,result);r.value=997;}
            else r.value=result.status;
        }catch(...){if(p)overlaps_.erase(p);throw;}
        return true;
    }
    switch(id){
        case 0x1a9:throw TitleExit{};
        case 0x1f7:{
            // Same local application dispatcher as the synchronous entry.
            // Retain real completion event/APC semantics and preserve HRESULT.
            uint32_t p=a[2];
            if(p)if(auto err=prepare_overlap(p)){r.value=err;break;}
            try{
                KernelArgs args{a[0],a[1],a[3],a[4]};
                KernelObjects::Result result;
                if(!platform_.invoke(0x1f4,args,result))throw std::logic_error("local XAM message dispatcher");
                if(result.value==1168)result.value=0x80070057;
                if(p){publish_overlap(p,{result.value,0});r.value=997;}
                else r.value=result.value;
            }catch(...){if(p)overlaps_.erase(p);throw;}
            break;}
        case 0x2cb:{
            auto p=a[5];
            if(p)if(auto err=prepare_overlap(p)){r.value=err;break;}
            try{
                auto result=content_.select_device(a[0],a[1],a[2],wide_r6.value_or(a[3]),a[4]);
                if(p){publish_overlap(p,result);r.value=997;}else r.value=result.status;
            }catch(...){if(p)overlaps_.erase(p);throw;}
            break;}
        case 0x2bc:
            // Headless local sign-in: acknowledge closing the requested
            // dialog, but do not invent a profile/account if signed out.
            if(platform_.offline_id())objects_.post_notification(0x0a,1);
            objects_.post_notification(0x09,0);
            r.value=platform_.offline_id()?0:1223;break;
        case 0x2ee:
            // Achievement data isn't loaded from the title yet. Report
            // explicit absence, rather than fabricate a successful list.
            if(a[1]>=4||!a[5]||!a[6]||!a[7])r.value=87;
            else {
                memory_.check_write(a[6],4,4);memory_.check_write(a[7],4,4);
                memory_.store<uint32_t>(a[6],0);memory_.store<uint32_t>(a[7],0);
                r.value=platform_.offline_id()?1168:1245;
            }break;
        case 0x28a:r.value=objects_.create_listener(wide_r3.value_or(a[0]),a[1]);break;
        case 0x28b:r.value=objects_.notify_next(a[0],a[1],a[2],a[3]);break;
        case 0x1ea:{
            if(a[0]||!a[1]||!a[2]){r.value=87;break;}
            memory_.check_write(a[2],4,4);
            auto p=pool_.allocate(a[1],0x58616d41,true);
            if(!p){r.value=8;memory_.store<uint32_t>(a[2],0);break;}
            try{xam_allocations_.insert(p);}catch(...){pool_.release(p);throw;}
            memory_.store<uint32_t>(a[2],p);break;}
        case 0x1ec:
            if(a[0]){
                if(!xam_allocations_.count(a[0])||!pool_.release(a[0])){r.value=87;break;}
                xam_allocations_.erase(a[0]);
            }break;
        case 0x280:{
            if(!a[0]){r.value=invalid;break;}
            uint32_t exec=module_.execution_info();
            if(!exec){r.value=0xc0000225;break;}
            memory_.store<uint32_t>(a[0],exec);break;}
        case 0x282:r.value=module_.abi_version();if(!r.value)throw std::runtime_error("no registered kernel ABI version");break;
        default:return platform_.invoke(id,a,r);
    }
    return true;
}
bool KernelAbi::invoke(uint16_t id,const KernelArgs& a,Result& r,std::optional<uint64_t> wide_r4,std::optional<double> f1){
    if(!supports(id))return false;
    if(KernelFormat::supports(id))throw std::logic_error("variadic import requires full PPC context");
    const auto& cur=thread();
    if(!cur.pcr)throw std::logic_error("kernel ABI requires initialized guest thread");
    r={};
    // These extremely frequent leaf imports have no scheduling/object
    // side effects. Keep the initialized-thread guard and live guest byte.
    if(id==0x66){r.value=memory_.load<uint8_t>(cur.kthread+0x73);return true;}
    if(id==0x83){r.value=50000000;return true;}
    const auto irql=cur.pcr+0x18;
    // Only imports that may switch/park require this guard. Previously
    // every import did a guest PCR read plus a Vita emulated TLS lookup,
    // then discarded the result for non-blocking calls. Keep the exact
    // existing blocking set and ordering; never bypass its lock/IRQL check.
    switch(id){
        case 0x5a:case 0xaf:case 0xb0:case 0xfd:case 0xfe:case 0xfc:case 0x101:case 0x125:
            if(memory_.load<uint8_t>(irql)>=2||guest_global_lock_held())
                throw std::runtime_error("blocking import in guest critical region");
            break;
        default:break;
    }
    switch(id){
        case 0x125:case 0x141:case 0x130:{
            uint32_t p=a[0];
            auto acquire=[&](){
                if(p&3u)memory_.check_write(p,28,4);
                auto window=memory_.aot_window(p,28,Access::write);
                if(!window.data)memory_.check_write(p,28,4);
                return window;
            };
            auto window=acquire();
            auto read=[&](uint32_t offset){return memory_.window_load<uint32_t>(window,offset);};
            auto write=[&](uint32_t offset,uint32_t value){memory_.window_store<uint32_t>(window,offset,value);};
            uint32_t owner=read(24),depth=read(20);
            if(id==0x130){
                if(owner!=cur.kthread||!depth)throw std::runtime_error("critical section not owned");
                --depth;write(20,depth);
                write(16,depth-1);
                if(!depth)write(24,0);
                r.writes_r3=false;return true;
            }
            if(owner&&owner!=cur.kthread){
                if(id==0x141){r.value=0;return true;}
                auto ok=scheduler_.wait([&]()->std::optional<uint32_t>{
                    return memory_.load<uint32_t>(p+24)==0?std::optional<uint32_t>(0):std::nullopt;
                },{});
                if(ok)throw std::runtime_error("critical section scheduling deadlock");
                window=acquire();owner=read(24);depth=read(20);
            }
            if(depth==UINT32_MAX||(!owner&&depth))throw std::runtime_error("invalid critical section state");
            ++depth;write(16,depth-1);write(20,depth);
            write(24,cur.kthread);r.value=1;r.writes_r3=id==0x141;return true;}
        default:break;
    }
    KernelObjects::Result object_result;
    if(objects_.invoke(id,a,object_result)||rtl_.invoke(id,a,object_result)){r={object_result.value,object_result.writes_r3};return true;}
    switch(id){
        case 0x103:r.value=objects_.create_symbolic_link(a[0],a[1]);break;
        case 0x104:r.value=objects_.delete_symbolic_link(a[0]);break;
        case 0x109:r.value=objects_.is_title_object(a[0]);break;
        case 0x192:guest_sha1(memory_,a);r.writes_r3=false;break;
        case 0x6b:
            // The virtual cache is coherent and cannot pin Xenon L2 lines.
            // Retain balanced ownership for the paired hardware operation.
            if(l2_owner_&&l2_owner_!=cur.kthread){r.value=0xc00000aa;break;}
            if(l2_depth_==UINT32_MAX)throw std::runtime_error("L2 lock depth overflow");
            l2_owner_=cur.kthread;++l2_depth_;break;
        case 0x6c:
            if(l2_owner_!=cur.kthread||!l2_depth_)throw std::runtime_error("unbalanced L2 unlock");
            if(--l2_depth_==0)l2_owner_=0;
            r.writes_r3=false;break;
        case 0x224:{
            if(!a[0]){r.value=invalid;break;}
            memory_.check_write(a[0],4,4);
            auto context=xma_.allocate();memory_.store<uint32_t>(a[0],context);
            r.value=context?0:no_memory;break;}
        case 0x226:r.value=xma_.release(a[0])?0:invalid;break;
        case 0xc2:r.value=a[0]==2&&a[2]==64&&a[3]==0x404?xma_.map_context(a[1],a[2]):0;break;
        case 0x4d:case 0xb1:case 0xae:{
            auto prior=memory_.load<uint8_t>(irql);
            if(id!=0xb1&&prior<2)throw std::runtime_error("spinlock requires raised IRQL");
            if(id==0xb1&&prior>2)throw std::runtime_error("cannot lower IRQL to acquire spinlock");
            memory_.check_write(a[0],4,4);
            if(memory_.load<uint32_t>(a[0])){
                if(id==0xae){r.value=0;break;}
                throw std::runtime_error("contended or recursive guest spinlock");
            }
            memory_.store<uint32_t>(a[0],cur.pcr);
            if(id==0xb1)memory_.store<uint8_t>(irql,2);
            r.value=id==0xae?1:prior;
            r.writes_r3=id!=0x4d;break;}
        case 0x89:case 0xb4:{
            auto prior=memory_.load<uint8_t>(irql);
            if(prior<2||memory_.load<uint32_t>(a[0])!=cur.pcr||
               (id==0xb4&&a[1]>prior))throw std::runtime_error("invalid spinlock release");
            memory_.store<uint32_t>(a[0],0);
            if(id==0xb4)memory_.store<uint8_t>(irql,uint8_t(a[1]));
            r.writes_r3=false;break;}
        case 0x85:case 0xb2:{
            auto level=id==0x85?2:a[0];auto prior=memory_.load<uint8_t>(irql);
            if(level>31||level<prior)throw std::runtime_error("invalid IRQL raise");
            memory_.store<uint8_t>(irql,uint8_t(level));r.value=prior;break;}
        case 0xb3:
            if(a[0]>memory_.load<uint8_t>(irql))throw std::runtime_error("invalid IRQL lower");
            memory_.store<uint8_t>(irql,uint8_t(a[0]));r.writes_r3=false;break;
        case 0x54:r.value=deferred_.cancel_timer(a[0]);break;
        case 0x6f:
            if(!lookup_||!lookup_(a[1]))throw std::runtime_error("unregistered DPC routine");
            deferred_.init_dpc(a[0],a[1],a[2]);r.writes_r3=false;break;
        case 0x75:deferred_.init_timer(a[0],a[1],a[2]);r.writes_r3=false;break;
        case 0x7b:
            ensure_dpc_worker(deferred_.routine(a[0]));
            r.value=deferred_.insert_dpc(a[0],a[1],a[2]);break;
        case 0x8e:r.value=deferred_.remove_dpc(a[0]);break;
        case 0xa6:case 0xa7:{
            if(!wide_r4)throw std::runtime_error("timer import requires 64-bit due time");
            const auto dpc=id==0xa6?a[2]:a[3];
            if(dpc)ensure_dpc_worker(deferred_.routine(dpc));
            r.value=deferred_.set_timer(a[0],*wide_r4,id==0xa6?0:a[2],dpc,filetime());break;}
        case 0x28:throw std::runtime_error("guest requested firmware return, routine="+std::to_string(a[0]));
        case 0x52:case 0x53:
            throw std::runtime_error("guest bugcheck code "+std::to_string(a[0]));
        case 0x10:r.value=platform_.xconfig(a);break;
        case 0x1f3:r.value=register_audio(a[0],a[1]);break;
        case 0x1f4:r.value=audio_.remove_client(a[0])?0:0x80070057;break;
        case 0x1f5:
            if(!a[1]){r.value=0x80070057;break;}
            switch(audio_.submit(a[0],memory_,a[1])){
                case AudioTransport::Submit::ok:r.value=0;break;
                case AudioTransport::Submit::invalid:r.value=0x80070057;break;
                case AudioTransport::Submit::full:r.value=0x800700aa;break;
                case AudioTransport::Submit::unavailable:r.value=0x80004005;break;
            }break;
        case 0x1f8:
            if(!a[1]){r.value=0x80070057;break;}
            memory_.store<uint32_t>(a[1],0x3f800000);break; // unity output gain
        case 0x1ff:
            if(!a[0]){r.value=0x80070057;break;}
            memory_.store<uint32_t>(a[0],0x00010001);break; // stereo
        case 0x15:{
            // X_EX_TITLE_TERMINATE_REGISTRATION: routine, priority, LIST_ENTRY.
            memory_.check_read(a[0],16,4);
            auto routine=memory_.load<uint32_t>(a[0]),priority=memory_.load<uint32_t>(a[0]+4);
            if(a[1]){
                if(!lookup_||!lookup_(routine)||title_notifications_.size()>=64)
                    throw std::runtime_error("invalid title termination registration");
                title_notifications_.emplace_back(routine,priority);
            }else{
                auto it=std::find_if(title_notifications_.begin(),title_notifications_.end(),
                    [&](const auto& v){return v.first==routine;});
                if(it!=title_notifications_.end())title_notifications_.erase(it);
            }
            r.writes_r3=false;break;}
        case 0x1df:{
            // Ordinal 1DF is also used as VdVerifyMEInitCommand in D3D.
            // Verify the bounded PM4 initialization packet; the virtual CP
            // consumes its configuration when the packet is submitted.
            if(!gpu_.active()||a[1]<2||a[1]>64){r.value=invalid;break;}
            memory_.check_read(a[0],a[1]*4,4);
            const auto h=memory_.load<uint32_t>(a[0]);
            r.value=((h>>30)==3&&((h>>8)&0x7f)==0x48&&!(h&1)&&
                ((h>>16)&0x3fff)+2==a[1])?0:invalid;
            break;}
        case 0x1b4:
            // There is no Xenos clock hardware in the virtual GPU. Retain
            // the requested power policy without touching the Vita clocks.
            if(a[0]>1||!gpu_.has_sink()){r.value=invalid;break;}
            video_clock_gating_=a[0]!=0;break;
        case 0x1c6:r.value=gpu_.has_sink()?1:0;break;
        case 0x26a:
            // Calibration is unnecessary for native render surfaces.
            // No fabricated hardware data or command buffer mutation.
            r.value=!gpu_.has_sink()||a[0]?invalid:0;break;
        case 0x269:
            if(!gpu_.has_sink()){r.value=invalid;break;}
            memory_.check_read(a[1],4,4);memory_.check_read(a[3],4,4);
            if(a[5]&&a[4])memory_.check_read(a[4],a[5],4);
            // Zero means no retraining commands were needed/generated.
            r.value=0;break;
        case 0x1d9:
            if(a[0])memory_.check_write(a[0],4,4);
            video_identifier_=a[0];r.writes_r3=false;break;
        case 0x1b1:
            if(!gpu_.has_sink()||!a[1]){r.value=invalid;break;}
            memory_.check_read(a[1],8,4);
            if(a[0]==1){
                std::array<uint16_t,4> dims{};
                for(unsigned j=0;j<4;++j)dims[j]=memory_.load<uint16_t>(a[1]+2*j);
                if(std::any_of(dims.begin(),dims.end(),[](uint16_t v){return !v||v>2048;})){r.value=invalid;break;}
                video_scaling_=dims;
            }else if(a[0]==9){
                // System scratch buffer publication/removal; keep the
                // actual guest region, not a fabricated native pointer.
                auto ptr=memory_.load<uint32_t>(a[1]),bytes=memory_.load<uint32_t>(a[1]+4);
                if(bool(ptr)!=bool(bytes)||bytes>16*1024*1024){r.value=invalid;break;}
                if(ptr)memory_.check_read(ptr,bytes,4);
                video_system_buffer_=ptr;video_system_buffer_size_=bytes;
            }else r.value=invalid;
            break;
        case 0x1d4:
            // Only the fixed native scanout and clearing an override are
            // supported; the guest's requested stereoscopic modes are not.
            if(!gpu_.has_sink()||!f1||!std::isfinite(*f1)||a[3]||a[4]||
               !((!a[0]&&!a[1]&&*f1==0)||(a[0]==render::width&&a[1]==render::height&&*f1>=59&&*f1<=60.1)))
                r.value=invalid;
            break;
        case 0x1c7:{
            // The display backend retains the last presented image until
            // replaced. Return a real guest physical lifetime token only
            // when a frame has actually been presented.
            if(!gpu_.presented_frames()||!a[1]){r.value=0;break;}
            memory_.check_write(a[1],4,4);
            auto token=physical_.allocate(64,4,0,0xffffffff,32);
            memory_.store<uint32_t>(a[1],token);r.value=token?1:0;break;}
        case 0x1b9:
            // Virtual display's linear output path: no gamma LUT emulation.
            memory_.check_write(a[0],4,4);memory_.check_write(a[1],4,4);
            memory_.store<uint32_t>(a[0],0);memory_.store<uint32_t>(a[1],0x3f800000);
            r.writes_r3=false;break;
        case 0x1ba:{
            // Public 0x58-byte X_DISPLAY_INFO ABI. Fixed native output,
            // identity scaler, zero overscan, progressive RGB.
            constexpr uint32_t w=render::width,h=render::height;
            memory_.check_write(a[0],0x58,4);
            std::array<uint8_t,0x58> info{};memory_.write(a[0],info.data(),info.size());
            auto half=[&](uint32_t o,uint16_t v){memory_.store<uint16_t>(a[0]+o,v);};
            auto word=[&](uint32_t o,uint32_t v){memory_.store<uint32_t>(a[0]+o,v);};
            half(0,w);half(2,h);word(0x10,w);word(0x14,h);word(0x18,w);word(0x1c,h);
            word(0x20,1);word(0x30,1);
            half(0x48,w);half(0x4a,h);word(0x4c,0x42700000);half(0x56,w);
            r.writes_r3=false;break;}
        case 0x1bc:r.value=0x11;break; // Virtual Xenos ASIC profile, not the Vita GPU ID.
        case 0x1bd:{
            // ReXGlue/Xenia's system-buffer tokens used by VdSwap. The
            // virtual GPU executes host PM4, not Xbox microcontroller code.
            memory_.check_write(a[0],0x94,4);memory_.check_write(a[1],4,4);
            std::array<uint8_t,0x94> data{};memory_.write(a[0],data.data(),data.size());
            memory_.store<uint32_t>(a[0],0xbeef0000);memory_.store<uint32_t>(a[1],0xbeef0001);
            r.writes_r3=false;break;}
        case 0x1c2:
            // Backend registration is required before reporting initialized
            // engines; no claim to execute Xbox PFP/ME hardware microcode.
            video_engines_=gpu_.has_sink();r.value=video_engines_?1:0;break;
        case 0x1c5:{
            // The Xbox scaler's generated hardware program cannot execute on
            // GXM. Lower the source/destination rectangle into an ordered
            // virtual command (same reserved capacity). Swap consumes it
            // only after the guest has submitted this command list.
            GpuRing::Scaler scaler{a[0],a[1],a[2],a[3],a[4]};
            if(!gpu_.has_sink()||!GpuRing::valid_scaler(scaler)||a[10]<7||a[10]>4096){r.value=0;break;}
            memory_.check_write(a[9],4*a[10],4);
            const uint32_t words[]={0xc0056500u,GpuRing::scaler_signature,a[0],a[1],a[2],a[3],a[4]};
            for(uint32_t n=0;n<a[10];++n)memory_.store<uint32_t>(a[9]+4*n,n<7?words[n]:0x80000000u);
            r.value=a[10];break;}
        case 0x1d3:
            // Fixed RGB32 progressive display only. Other physical display
            // modes aren't represented by this backend.
            r.value=(a[0]&~0x40000000u)?invalid:0;break;
        case 0x1d5:graphics_interrupt(a[0],a[1]);r.writes_r3=false;break;
        case 0x1dc:gpu_.shutdown();graphics_interrupt(0,0);video_engines_=false;video_identifier_=video_system_buffer_=video_system_buffer_size_=0;video_scaling_={};r.writes_r3=false;break;
        case 0x25b:{
            // buffer, D3D fetch, three system tokens, frontbuffer pointer,
            // texture format pointer, color space pointer, width*, height*.
            std::array<uint32_t,6> fetch{};
            memory_.check_read(a[1],24,4);
            for(unsigned j=0;j<6;++j)fetch[j]=memory_.load<uint32_t>(a[1]+4*j);
            auto words=gpu_.swap_commands(fetch,memory_.load<uint32_t>(a[5]),
                memory_.load<uint32_t>(a[6]),memory_.load<uint32_t>(a[7]),
                memory_.load<uint32_t>(a[8]),memory_.load<uint32_t>(a[9]));
            memory_.check_write(a[0],words.size()*4,4);
            for(unsigned j=0;j<words.size();++j)memory_.store<uint32_t>(a[0]+4*j,words[j]);
            r.writes_r3=false;break;}
        case 0x1c3:gpu_.initialize(a[0],a[1]);r.writes_r3=false;break;
        case 0x1b6:gpu_.enable_writeback(a[0],a[1]);r.writes_r3=false;break;
        case 0x1c9:r.value=1;break; // 960x544 widescreen, no 1024/1920 modes
        case 0xe3:{
            auto p=objects_.thread_address(a[0]);
            if(!p||!queue_apc(p,{a[1],a[2],a[3],a[4]}))throw std::runtime_error("invalid or full user APC queue");
            r.writes_r3=false;break;}
        case 0xd:r.value=create_thread(a);break;
        case 0x19:
            if(cur.kthread==thread_.kthread)throw std::runtime_error("bootstrap thread exit requires launch owner");
            throw ThreadExit{a[0]};
        case 0x101:scheduler_.yield();break;
        case 0xf5:case 0xfc:{
            auto p=objects_.thread_address(a[0]);
            if(!p){r.value=0xc0000008;break;}
            if(a[1])memory_.check_write(a[1],4,4);
            uint32_t prior=0;
            // Write the guest suspend count before self-suspend can switch.
            if(id==0xfc&&p==cur.kthread){
                auto old=memory_.load<uint8_t>(p+0xbc);
                if(old==127){r.value=0xc000004a;break;}
                memory_.store<uint8_t>(p+0xbc,old+1);
                if(!scheduler_.suspend(p,prior)){memory_.store<uint8_t>(p+0xbc,old);r.value=0xc00000bb;break;}
            }else{
                if(!(id==0xfc?scheduler_.suspend(p,prior):scheduler_.resume(p,prior))){r.value=0xc000004b;break;}
                memory_.store<uint8_t>(p+0xbc,uint8_t(id==0xfc?prior+1:prior?prior-1:0));
            }
            if(a[1])memory_.store<uint32_t>(a[1],prior);
            break;}
        case 0x81:case 0x99:case 0x97:{
            auto p=a[0];if(p!=thread_.kthread&&!workers_.count(p)){r.value=0xc0000008;break;}
            if(id==0x97){
                if(!a[1]||(a[1]&~0x3fu)){r.value=invalid;break;}
                auto& selected=p==thread_.kthread?thread_:workers_.at(p);
                if(a[2])memory_.store<uint32_t>(a[2],1u<<selected.active_cpu);
                // Six guest logical processors, serialized on the host
                // scheduler; never bind a Vita thread to a nonexistent core.
                if(!(a[1]&(1u<<selected.active_cpu))){
                    selected.active_cpu=0;
                    while(!(a[1]&(1u<<selected.active_cpu)))++selected.active_cpu;
                }
                set_thread_cpu(selected,uint8_t(selected.active_cpu));
            }else{
                r.value=uint32_t(int32_t(int8_t(memory_.load<uint8_t>(p+0x70))));
                if(id==0x99){
                    auto priority=int32_t(a[1]);if(priority<-16||priority>15){r.value=invalid;break;}
                    // Metadata only: scheduling remains cooperative/fair.
                    memory_.store<uint8_t>(p+0x70,uint8_t(priority));
                }
            }break;}
        case 0x9a:
            if(a[0]>2)throw std::runtime_error("unsupported guest process type");
            memory_.store<uint8_t>(cur.kthread+0x72,uint8_t(a[0]));
            memory_.store<uint8_t>(cur.kthread+0x73,uint8_t(a[0]));r.writes_r3=false;break;
        case 0x12b:r.value=module_.header_field(a[0],a[1]);break;
        case 0x194:r.value=module_.privilege(a[0]);break;
        case 0x197:r.value=module_.procedure(a[0],a[1],a[2],lookup_);break;
        case 0x199:r.value=module_.load_image(a[0],a[1],a[2],a[3]);break;
        case 0x1a1:r.value=module_.unload_image(a[0]);break;
        case 0x195:
            if(!a[1]){r.value=160;break;}
            {auto h=module_.module_handle(a[0]);memory_.store<uint32_t>(a[1],h);r.value=h?0:1168;break;}
        case 0x1ca:platform_.video_mode(a[0]);r.writes_r3=false;break;
        case 0xb:r.value=pool_.allocate(a[0],a[1],a[2]!=0);break;
        case 0xf:if(a[0]&&!pool_.release(a[0]))throw std::runtime_error("invalid pool free");r.writes_r3=false;break;
        case 0x5f:case 0x7d:{
            auto ptr=cur.kthread+0xb0;
            // APC disable count is guest-visible; no APC is delivered yet.
            int32_t count=int32_t(memory_.load<uint32_t>(ptr));
            if(id==0x5f&&count==INT32_MIN)throw std::runtime_error("critical region overflow");
            if(id==0x7d&&count>=0)throw std::runtime_error("critical region underflow");
            memory_.store<uint32_t>(ptr,uint32_t(id==0x5f?count-1:count+1));
            r.writes_r3=false;break;}
        case 0x12e:case 0x12f:{
            uint32_t p=a[0];std::array<uint8_t,28> zero{};memory_.write(p,zero.data(),zero.size());
            memory_.store<uint8_t>(p,1);memory_.store<uint8_t>(p+1,uint8_t(id==0x12f?std::min<uint64_t>((uint64_t(a[1])+255)/256,255):0));
            memory_.store<uint32_t>(p+8,p+8);memory_.store<uint32_t>(p+12,p+8);
            memory_.store<uint32_t>(p+16,UINT32_MAX);r.writes_r3=id==0x12f;break;}
        case 0x84:if(a[0])memory_.store<uint64_t>(a[0],filetime());r.writes_r3=false;break;
        case 0xcc:r.value=allocate(a[0],a[1],a[2],a[3],a[4]);break;
        case 0xdc:r.value=free(a[0],a[1],a[2],a[3]);break;
        case 0xba:r.value=physical_.allocate(a[1],a[2],a[3],a[4],a[5]);break;
        case 0xbd:if(!physical_.release(a[1]))throw std::runtime_error("invalid physical free");r.writes_r3=false;break;
        case 0xbe:{auto p=physical_.physical_address(a[0]);r.value=p==UINT32_MAX?0:p;break;}
        case 0xc4:{
            VirtualArena::Query q{};
            if(virtual_arena(a[0]).query(a[0],q))r.value=q.state==VirtualArena::PageState::read_write?4:q.state==VirtualArena::PageState::read_only?2:0;
            else r.value=physical_.protection(a[0]);
            break;}
        case 0xc5:r.value=physical_.allocation_size(a[0]);if(!r.value)r.value=virtual_arena(a[0]).allocation_size(a[0]);break;
        case 0xee:{
            VirtualArena::Query q{};
            if(!a[1]||a[2]>2||!virtual_arena(a[0]).query(a[0],q)){r.value=invalid;break;}
            uint32_t protection=q.state==VirtualArena::PageState::read_write?4:q.state==VirtualArena::PageState::read_only?2:0;
            memory_.check_write(a[1],28,4);
            uint32_t fields[]={q.base,q.allocation_base,q.allocation_protect,q.bytes,protection?commit:reserve,protection,0x20000};
            for(unsigned i=0;i<7;++i)memory_.store<uint32_t>(a[1]+i*4,fields[i]);
            break;}
        case 0x11a:
            range(a[0],a[2]);range(a[1],a[2]);
            for(uint32_t i=0;i<a[2];++i)r.value+=memory_.load<uint8_t>(a[0]+i)==memory_.load<uint8_t>(a[1]+i);
            break;
        case 0x11b:
            if((a[0]|a[1])&3)break;
            range(a[0],a[1]);
            for(uint32_t i=0;i<a[1];i+=4)r.value+=memory_.load<uint32_t>(a[0]+i)==a[2];
            break;
        case 0x126:
            // Fill in bounded blocks to avoid a large host allocation. A bad tail may
            // fault after earlier pages are written, as on a guest CPU.
            {uint32_t bytes=a[1]&~3u;range(a[0],bytes);
            std::array<uint8_t,256> pattern{};
            for(size_t i=0;i<pattern.size();i+=4)for(unsigned j=0;j<4;++j)pattern[i+j]=uint8_t(a[2]>>(24-8*j));
            for(uint32_t done=0;done<bytes;){
                uint32_t n=std::min(bytes-done,uint32_t(pattern.size()));
                memory_.write(a[0]+done,pattern.data(),n);done+=n;
            }r.writes_r3=false;break;}
        case 0x12c:case 0x12d:{
            uint32_t step=id==0x12d?2:1,n=0;
            if(a[1]){
                const uint32_t limit=0xffff-step;
                while(n<=limit){range(a[1],uint64_t(n)+step);
                    if(step==1?!memory_.load<uint8_t>(a[1]+n):!memory_.load<uint16_t>(a[1]+n))break;
                    n+=step;
                }
                if(n>limit)throw std::runtime_error("guest string too long");
            }
            memory_.check_write(a[0],8,4);
            memory_.store<uint16_t>(a[0],uint16_t(n));
            memory_.store<uint16_t>(a[0]+2,uint16_t(a[1]?n+step:0));
            memory_.store<uint32_t>(a[0]+4,a[1]);r.writes_r3=false;break;}
        case 0x149:r.value=unicode_upper(uint16_t(a[0]));break;
        case 0x132:case 0x14a:{uint8_t c=uint8_t(a[0]);r.value=c;
            if(id==0x132&&c>='A'&&c<='Z')r.value=c+32;
            if(id==0x14a&&c>='a'&&c<='z')r.value=c-32;
            break;}
        case 0x152:r.value=UINT32_MAX;
            for(uint32_t i=0;i<tls_used_.size();++i)if(!tls_used_[i]){
                clear_tls_slot(i);tls_used_[i]=true;r.value=i;break;
            }break;
        case 0x153:if(a[0]<tls_used_.size()&&tls_used_[a[0]]){
                clear_tls_slot(a[0]);tls_used_[a[0]]=false;r.value=1;
            }break;
        case 0x154:if(a[0]<tls_used_.size()&&tls_used_[a[0]])r.value=memory_.load<uint32_t>(cur.dynamic_tls+4*a[0]);break;
        case 0x155:if(a[0]<tls_used_.size()&&tls_used_[a[0]]){memory_.store<uint32_t>(cur.dynamic_tls+4*a[0],a[1]);r.value=1;}break;
        default:throw std::logic_error("registered export without implementation");
    }
    return true;
}
}
