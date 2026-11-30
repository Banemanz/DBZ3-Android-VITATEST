#include "vita_recomp/kernel_memory.hpp"
#include <algorithm>
#include <iterator>
#include <limits>
namespace vita_recomp {
namespace {
constexpr uint32_t page=GuestMemory::page_size, granularity=65536;
uint64_t align_up(uint64_t n,uint32_t a){return (n+a-1)&~uint64_t(a-1);}
}
VirtualArena::VirtualArena(GuestMemory& m,uint32_t start,uint32_t end)
    :memory_(m),begin_(start),end_(end){
    if(!start||end<=start||start%granularity||end%granularity||
       (start<GuestMemory::mmio_end&&end>GuestMemory::mmio_begin))
        throw std::invalid_argument("invalid guest virtual arena");
}
VirtualArena::Areas::const_iterator VirtualArena::containing(uint32_t addr,uint32_t bytes)const {
    if(!bytes||addr%page||bytes%page||addr<begin_||uint64_t(addr)+bytes>end_)return areas_.end();
    auto it=areas_.upper_bound(addr);
    if(it==areas_.begin())return areas_.end();
    --it;
    uint64_t end=uint64_t(it->first)+it->second.pages.size()*page;
    return uint64_t(addr)+bytes<=end?it:areas_.end();
}
VirtualArena::Areas::iterator VirtualArena::containing(uint32_t a,uint32_t bytes){
    auto it=static_cast<const VirtualArena&>(*this).containing(a,bytes);
    return it==areas_.end()?areas_.end():areas_.find(it->first);
}
uint32_t VirtualArena::reserve(uint32_t bytes,uint32_t fixed,bool top_down){
    uint64_t length=align_up(bytes,granularity);
    if(!bytes||length>uint64_t(end_)-begin_)return 0;
    uint64_t chosen=0;
    if(fixed){
        if(fixed%granularity||fixed<begin_||uint64_t(fixed)+length>end_)return 0;
        auto next=areas_.lower_bound(fixed);
        if(next!=areas_.end()&&uint64_t(fixed)+length>next->first)return 0;
        if(next!=areas_.begin()){
            auto prev=std::prev(next);
            if(uint64_t(prev->first)+prev->second.pages.size()*page>fixed)return 0;
        }
        chosen=fixed;
    }else if(top_down){
        uint64_t end=end_;
        for(auto it=areas_.rbegin();it!=areas_.rend();++it){
            uint64_t after=uint64_t(it->first)+it->second.pages.size()*page;
            if(end>=after+length){chosen=end-length;break;}
            end=it->first;
        }
        if(!chosen&&end>=begin_+length)chosen=end-length;
    }else{
        uint64_t begin=begin_;
        for(const auto& a:areas_){
            if(begin+length<=a.first){chosen=begin;break;}
            begin=uint64_t(a.first)+a.second.pages.size()*page;
        }
        if(!chosen&&begin+length<=end_)chosen=begin;
    }
    if(!chosen)return 0;
    try{areas_.emplace(uint32_t(chosen),Area{std::vector<PageState>(size_t(length/page),PageState::reserved)});}
    catch(const std::bad_alloc&){return 0;}
    return uint32_t(chosen);
}
bool VirtualArena::commit(uint32_t addr,uint32_t bytes,bool writable) {
    auto it=containing(addr,bytes);
    if(it==areas_.end())return false;
    auto& states=it->second.pages;
    size_t start=(addr-it->first)/page,limit=start+bytes/page;
    const auto target=writable?PageState::read_write:PageState::read_only;
    // Do not change existing protection implicitly or re-zero committed data.
    for(size_t i=start;i<limit;++i)if(states[i]!=PageState::reserved&&states[i]!=target)return false;
    struct Run {uint32_t start,bytes;};
    std::vector<Run> runs;
    try {
        for(size_t i=start;i<limit;){
            if(states[i]!=PageState::reserved){++i;continue;}
            size_t first=i;
            while(i<limit&&states[i]==PageState::reserved)++i;
            runs.push_back({it->first+uint32_t(first*page),uint32_t((i-first)*page)});
        }
    } catch(const std::bad_alloc&){return false;}
    size_t done=0;
    for(;done<runs.size();++done){
        auto r=runs[done];
        if(!memory_.commit(r.start,r.bytes,writable)){
            for(size_t j=0;j<done;++j)memory_.unmap(runs[j].start,runs[j].bytes);
            return false;
        }
    }
    for(size_t i=start;i<limit;++i)states[i]=target;
    return true;
}
bool VirtualArena::decommit(uint32_t addr,uint32_t bytes){
    auto it=containing(addr,bytes);
    if(it==areas_.end())return false;
    auto& states=it->second.pages;
    size_t i=(addr-it->first)/page,limit=i+bytes/page;
    while(i<limit){
        if(states[i]==PageState::reserved){++i;continue;}
        size_t first=i;
        while(i<limit&&states[i]!=PageState::reserved)++i;
        if(!memory_.unmap(it->first+uint32_t(first*page),uint32_t((i-first)*page)))
            throw std::logic_error("guest arena mapping was changed outside allocator");
        std::fill(states.begin()+first,states.begin()+i,PageState::reserved);
    }
    return true;
}
bool VirtualArena::release(uint32_t base){
    auto it=areas_.find(base);
    if(it==areas_.end())return false;
    if(!decommit(base,uint32_t(it->second.pages.size()*page)))return false;
    areas_.erase(it);return true;
}
bool VirtualArena::query(uint32_t addr,Query& result)const {
    uint32_t aligned=addr&~(page-1);
    auto it=containing(aligned,page);
    if(it==areas_.end())return false;
    const auto& states=it->second.pages;
    size_t start=(aligned-it->first)/page,end=start+1;
    auto state=states[start];
    while(start&&states[start-1]==state)--start;
    while(end<states.size()&&states[end]==state)++end;
    result={it->first,it->first+uint32_t(start*page),uint32_t((end-start)*page),state};
    return true;
}
uint32_t TlsSlots::allocate(){
    for(uint32_t i=0;i<count;++i)if(!slots_[i].used){slots_[i].used=true;return i;}
    return invalid;
}
bool TlsSlots::release(uint32_t index){
    if(index>=count||!slots_[index].used)return false;
    auto& s=slots_[index];
    if(s.generation==UINT64_MAX)throw std::overflow_error("TLS generation overflow");
    s.used=false;++s.generation;return true;
}
bool TlsSlots::set(Thread& t,uint32_t index,uint32_t value)const noexcept{
    if(index>=count||!slots_[index].used)return false;
    t.values[index]=value;t.generations[index]=slots_[index].generation;return true;
}
uint32_t TlsSlots::get(const Thread& t,uint32_t index)const noexcept{
    return index<count&&slots_[index].used&&t.generations[index]==slots_[index].generation?t.values[index]:0;
}
}
