#include "vita_recomp/kernel_deferred.hpp"
#include <algorithm>
#include <array>
#include <stdexcept>

namespace vita_recomp {
void KernelDeferred::validate_timer(uint32_t p)const{
    memory_.check_read(p,40,4);
    auto t=memory_.load<uint8_t>(p);
    if(t!=8&&t!=9)throw std::runtime_error("invalid dispatcher timer");
}
void KernelDeferred::validate_dpc(uint32_t p)const{
    memory_.check_read(p,28,4);
    if(memory_.load<uint16_t>(p)!=19)throw std::runtime_error("invalid DPC");
}
void KernelDeferred::init_timer(uint32_t p,uint32_t type,uint32_t process){
    if(type>1||process>2)throw std::runtime_error("invalid timer initialization");
    memory_.check_write(p,40,4);
    timers_.erase(p);
    std::array<uint8_t,40> zero{};memory_.write(p,zero.data(),zero.size());
    memory_.store<uint8_t>(p,uint8_t(8+type));
    memory_.store<uint8_t>(p+2,uint8_t(process));
    memory_.store<uint32_t>(p+8,p+8);memory_.store<uint32_t>(p+12,p+8);
    memory_.store<uint32_t>(p+24,p+24);memory_.store<uint32_t>(p+28,p+24);
}
bool KernelDeferred::set_timer(uint32_t p,uint64_t due,uint32_t period,uint32_t dpc,uint64_t now_filetime){
    validate_timer(p);memory_.check_write(p,40,4);
    if(period>INT32_MAX)throw std::runtime_error("negative timer period");
    if(dpc)validate_dpc(dpc);
    const bool prior=timers_.count(p)!=0;
    if(!prior&&timers_.size()>=256)throw std::runtime_error("dispatcher timer capacity");
    const bool relative=(due>>63)!=0;
    const uint64_t ticks=relative?uint64_t(0)-due:due>now_filetime?due-now_filetime:0;
    timers_.insert_or_assign(p,Timer{*GuestScheduler::after_ticks(ticks),period,dpc});
    memory_.store<uint8_t>(p+1,uint8_t(!relative));
    memory_.store<uint8_t>(p+3,1);memory_.store<uint32_t>(p+4,0);
    memory_.store<uint64_t>(p+16,due);
    memory_.store<uint32_t>(p+32,dpc);memory_.store<uint32_t>(p+36,period);
    return prior;
}
bool KernelDeferred::cancel_timer(uint32_t p){
    validate_timer(p);memory_.check_write(p,40,4);
    bool prior=timers_.erase(p)!=0;memory_.store<uint8_t>(p+3,0);return prior;
}
void KernelDeferred::init_dpc(uint32_t p,uint32_t fn,uint32_t ctx){
    if(!fn)throw std::runtime_error("null DPC routine");
    if(std::find(queue_.begin(),queue_.end(),p)!=queue_.end())throw std::runtime_error("reinitialize queued DPC");
    std::array<uint8_t,28> zero{};memory_.check_write(p,28,4);memory_.write(p,zero.data(),zero.size());
    memory_.store<uint16_t>(p,19);memory_.store<uint32_t>(p+12,fn);memory_.store<uint32_t>(p+16,ctx);
    // The native queue owns ordering, not a guest global dispatcher list.
    memory_.store<uint32_t>(p+4,p+4);memory_.store<uint32_t>(p+8,p+4);
}
uint32_t KernelDeferred::routine(uint32_t p)const{validate_dpc(p);return memory_.load<uint32_t>(p+12);}
bool KernelDeferred::insert_dpc(uint32_t p,uint32_t a,uint32_t b){
    validate_dpc(p);memory_.check_write(p,28,4);
    if(std::find(queue_.begin(),queue_.end(),p)!=queue_.end())return false;
    if(queue_.size()>=128)throw std::runtime_error("DPC queue capacity");
    queue_.push_back(p);
    memory_.store<uint32_t>(p+20,a);memory_.store<uint32_t>(p+24,b);
    return true;
}
bool KernelDeferred::remove_dpc(uint32_t p){
    validate_dpc(p);
    auto i=std::find(queue_.begin(),queue_.end(),p);
    if(i==queue_.end())return false;
    queue_.erase(i);return true;
}
KernelDeferred::Dpc KernelDeferred::pop(){
    if(queue_.empty())throw std::logic_error("empty DPC queue");
    auto p=queue_.front();validate_dpc(p);
    Dpc d{p,memory_.load<uint32_t>(p+12),memory_.load<uint32_t>(p+16),
        memory_.load<uint32_t>(p+20),memory_.load<uint32_t>(p+24)};
    queue_.pop_front();return d;
}
GuestScheduler::Deadline KernelDeferred::pump(){
    auto now=Clock::now();GuestScheduler::Deadline earliest;
    for(auto i=timers_.begin();i!=timers_.end();){
        auto p=i->first;auto& t=i->second;
        if(t.at<=now){
            validate_timer(p);memory_.check_write(p,40,4);
            memory_.store<uint32_t>(p+4,1);
            // Timer DPC system arguments are not interpreted by this runtime.
            if(t.dpc)insert_dpc(t.dpc,0,0);
            if(!t.period){memory_.store<uint8_t>(p+3,0);i=timers_.erase(i);continue;}
            auto period=std::chrono::milliseconds(t.period);
            // Coalesce missed ticks, retain phase instead of accumulating drift.
            t.at+=period*((now-t.at)/period+1);
        }
        if(!earliest||t.at<*earliest)earliest=t.at;
        ++i;
    }
    return earliest;
}
}
