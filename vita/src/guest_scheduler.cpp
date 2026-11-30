#include "vita_recomp/guest_scheduler.hpp"
#include <stdexcept>
#include <limits>
namespace vita_recomp {
void GuestScheduler::bootstrap(uint32_t id){
    Lock lock(mutex_);
    if(!id||main_)throw std::logic_error("scheduler bootstrap repeated");
    auto t=std::make_unique<Task>();t->id=id;tasks_.emplace(id,std::move(t));main_=active_=id;
}
bool GuestScheduler::create(uint32_t id,bool suspended,Job job){
    Lock lock(mutex_);
    if(!active_||!id||!job||stopped_||tasks_.count(id)||tasks_.size()>=64)return false;
    auto t=std::make_unique<Task>();t->id=id;t->suspensions=suspended?1:0;
    auto [it,ok]=tasks_.emplace(id,std::move(t));if(!ok)return false;
    try{it->second->worker=std::thread([this,id,job=std::move(job)]() mutable {worker(id,std::move(job));});}
    catch(...){tasks_.erase(it);return false;}
    return true;
}
bool GuestScheduler::finished(uint32_t id)const {
    auto i=tasks_.find(id);return i!=tasks_.end()&&i->second->finished;
}
bool GuestScheduler::detach(uint32_t id){
    Lock lock(mutex_);
    auto i=tasks_.find(id);if(i==tasks_.end()||id==main_||!i->second->finished)return false;
    auto t=std::move(i->second);tasks_.erase(i);lock.unlock();
    if(t->worker.joinable())t->worker.join();
    return true;
}
GuestScheduler::Deadline GuestScheduler::after_ticks(uint64_t ticks){
    // Bound duration arithmetic; no 32-bit microsecond wrap on Vita.
    auto us=ticks/10+bool(ticks%10);
    constexpr uint64_t max_us=365ull*24*60*60*1000000;
    return Clock::now()+std::chrono::microseconds(us>max_us?max_us:us);
}
bool GuestScheduler::choose(Lock& lock,uint32_t from){
    for(;;){
        if(stopped_)throw Stopping{};
        Deadline earliest=pump_?pump_():Deadline{};
        auto it=tasks_.upper_bound(from);
        auto now=Clock::now();
        for(size_t i=0;i<tasks_.size();++i){
            if(it==tasks_.end())it=tasks_.begin();
            auto& t=*it++->second;
            if(t.finished||t.suspensions)continue;
            if(t.waiting){
                // Read/consume objects only when handing the execution token
                // to this waiter. Wait-all never consumes a subset.
                if(auto r=t.ready()){t.result=*r;t.waiting=false;}
                else if(t.deadline&&now>=*t.deadline){t.result=t.expired;t.waiting=false;}
                else{if(t.deadline&&(!earliest||*t.deadline<*earliest))earliest=t.deadline;continue;}
                t.ready={};t.deadline.reset();
            }
            active_=t.id;cv_.notify_all();return true;
        }
        if(!earliest)return false;
        cv_.wait_until(lock,*earliest);
    }
}
void GuestScheduler::await(Lock& lock,uint32_t id){
    cv_.wait(lock,[&]{return stopped_||active_==id;});
    if(stopped_)throw Stopping{};
    if(failure_)std::rethrow_exception(failure_);
}
void GuestScheduler::yield(){
    Lock lock(mutex_);auto id=active_;
    if(!id||!choose(lock,id))throw std::runtime_error("no runnable guest thread");
    await(lock,id);
}
uint32_t GuestScheduler::wait(Ready ready,Deadline deadline,uint32_t expired){
    Lock lock(mutex_);
    auto id=active_;
    if(!id)return unsupported;
    if(pump_)pump_();
    if(auto r=ready())return *r;
    if(deadline&&Clock::now()>=*deadline)return expired;
    auto& t=*tasks_.at(id);t.waiting=true;t.ready=std::move(ready);t.deadline=deadline;t.expired=expired;
    if(!choose(lock,id)){t.waiting=false;t.ready={};t.deadline.reset();return unsupported;}
    await(lock,id);return t.result;
}
bool GuestScheduler::suspend(uint32_t id,uint32_t& previous){
    Lock lock(mutex_);auto i=tasks_.find(id);
    if(i==tasks_.end()||i->second->finished||i->second->suspensions==127)return false;
    auto& t=*i->second;previous=t.suspensions++;
    if(id==active_){
        if(!choose(lock,id)){--t.suspensions;return false;}
        await(lock,id);
    }
    return true;
}
bool GuestScheduler::resume(uint32_t id,uint32_t& previous){
    Lock lock(mutex_);auto i=tasks_.find(id);
    if(i==tasks_.end()||i->second->finished)return false;
    previous=i->second->suspensions;
    if(previous)--i->second->suspensions;
    return true;
}
void GuestScheduler::fail(std::exception_ptr e){
    if(!failure_)failure_=e;
    active_=main_;cv_.notify_all();
}
void GuestScheduler::worker(uint32_t id,Job job) noexcept {
    try{
        {Lock lock(mutex_);await(lock,id);}
        job();
        Lock lock(mutex_);
        auto& t=*tasks_.at(id);t.finished=true;
        if(!choose(lock,id))fail(std::make_exception_ptr(std::runtime_error("guest scheduling deadlock")));
    }catch(const Stopping&){}
    catch(...){Lock lock(mutex_);tasks_.at(id)->finished=true;fail(std::current_exception());}
}
void GuestScheduler::stop() noexcept {
    {
        Lock lock(mutex_);stopped_=true;cv_.notify_all();
    }
    for(auto& p:tasks_)if(p.second->worker.joinable())p.second->worker.join();
    tasks_.clear();active_=main_=0;
}
}
