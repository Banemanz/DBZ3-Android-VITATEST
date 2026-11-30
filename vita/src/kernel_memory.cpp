#include "vita_recomp/kernel_memory.hpp"
#include "vita_recomp/bridge.hpp"
#include <algorithm>
#include <iterator>
#include <limits>
namespace vita_recomp {
namespace {
constexpr uint32_t page=GuestMemory::page_size, granularity=65536;
uint64_t align_up(uint64_t n,uint32_t a){return (n+a-1)&~uint64_t(a-1);}
}
VirtualArena::VirtualArena(GuestMemory& m,uint32_t start,uint32_t end,uint32_t unit)
    :memory_(m),begin_(start),end_(end),unit_(unit){
    if((unit!=page&&unit!=granularity)||!start||end<=start||start%granularity||end%granularity||
       (start<GuestMemory::mmio_end&&end>GuestMemory::mmio_begin))
        throw std::invalid_argument("invalid guest virtual arena");
}
VirtualArena::Areas::const_iterator VirtualArena::containing(uint32_t addr,uint32_t bytes)const {
    if(!bytes||addr%unit_||bytes%unit_||addr<begin_||uint64_t(addr)+bytes>end_)return areas_.end();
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
uint32_t VirtualArena::reserve(uint32_t bytes,uint32_t fixed,bool top_down,uint32_t protection){
    uint64_t length=align_up(bytes,fixed?unit_:granularity);
    if(!bytes||length>uint64_t(end_)-begin_)return 0;
    uint64_t chosen=0;
    if(fixed){
        if(fixed%unit_||fixed<begin_||uint64_t(fixed)+length>end_)return 0;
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
            if(end>=length){auto candidate=(end-length)&~uint64_t(granularity-1);if(candidate>=after){chosen=candidate;break;}}
            end=it->first;
        }
        if(!chosen&&end>=begin_+length)chosen=(end-length)&~uint64_t(granularity-1);
    }else{
        uint64_t begin=begin_;
        for(const auto& a:areas_){
            if(begin+length<=a.first){chosen=begin;break;}
            begin=align_up(uint64_t(a.first)+a.second.pages.size()*page,granularity);
        }
        if(!chosen&&begin+length<=end_)chosen=begin;
    }
    if(!chosen)return 0;
    try{areas_.emplace(uint32_t(chosen),Area{std::vector<PageState>(size_t(length/page),PageState::reserved),protection});}
    catch(const std::bad_alloc&){return 0;}
    return uint32_t(chosen);
}
bool VirtualArena::commit(uint32_t addr,uint32_t bytes,bool writable) {
    auto it=containing(addr,bytes);
    if(it==areas_.end())return false;
    auto& states=it->second.pages;
    size_t start=(addr-it->first)/page,limit=start+bytes/page;
    const auto target=writable?PageState::read_write:PageState::read_only;
    // Preserve committed bytes. Apply the requested access only after all
    // required new backing is available, so an OOM cannot change old pages.
    size_t missing=0;
    for(size_t i=start;i<limit;++i)if(states[i]==PageState::reserved)missing+=page;
    if(missing>memory_.budget_bytes()-memory_.committed_bytes())return false;
    struct Run {uint32_t start,bytes;};
    std::vector<Run> runs;
    try {
        for(size_t i=start;i<limit;){
            if(states[i]!=PageState::reserved){++i;continue;}
            size_t first=i;
            while(i<limit&&states[i]==PageState::reserved&&i-first<granularity/page)++i;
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
    if(!memory_.protect(addr,bytes,writable))throw std::logic_error("guest arena commit protection failed");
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
    uint32_t aligned=addr&~(unit_-1);
    auto it=containing(aligned,unit_);
    if(it==areas_.end())return false;
    const auto& states=it->second.pages;
    size_t start=(aligned-it->first)/page,end=start+1;
    auto state=states[start];
    while(start&&states[start-1]==state)--start;
    while(end<states.size()&&states[end]==state)++end;
    result={it->first,it->first+uint32_t(start*page),uint32_t((end-start)*page),state,it->second.protection};
    return true;
}
uint32_t VirtualArena::allocation_size(uint32_t a)const {
    auto it=containing(a&~(unit_-1),unit_);
    return it==areas_.end()?0:uint32_t(it->second.pages.size()*page);
}
uint32_t PhysicalArena::allocate(uint32_t bytes,uint32_t protect,uint32_t min,uint32_t max,uint32_t alignment){
    constexpr uint32_t limit=0x20000000,large=0x20000000,huge=0x80000000;
    uint32_t access=protect&0xff;
    if(!bytes||(access!=2&&access!=4)||(protect&~(large|huge|0x600u|0xffu))||
       ((protect&large)&&(protect&huge)))return 0;
    uint32_t unit=protect&large?65536:protect&huge?0x1000000:page;
    uint32_t view=unit==page?0xe0000000:unit==65536?0xa0000000:0xc0000000;
    uint32_t offset=unit==page?page:0;
    uint64_t size=align_up(bytes,unit),align=align_up(std::max(alignment,unit),unit);
    if(align>limit||(align&(align-1))||size>limit||size>memory_.budget_bytes()-memory_.committed_bytes())return 0;
    uint64_t low=std::max<uint64_t>(min,page),end=std::min<uint64_t>(uint64_t(max)+1,limit);
    // Search gaps from the highest physical address, align the virtual view.
    uint64_t selected=0;
    auto choose=[&](uint64_t start,uint64_t stop){
        start=std::max(start,low);stop=std::min(stop,end);
        if(stop<start+size||stop<size+offset)return false;
        uint64_t p=((stop-size-offset)&~(align-1))+offset;
        if(p<start)return false;
        selected=p;return true;
    };
    uint64_t high=end;
    for(auto it=blocks_.rbegin();it!=blocks_.rend();++it){
        uint64_t after=uint64_t(it->first)+it->second.bytes;
        if(choose(after,high))break;
        high=std::min<uint64_t>(high,it->first);
    }
    if(!selected&&!choose(low,high))return 0;
    const uint32_t p=uint32_t(selected),n=uint32_t(size);
    auto e=blocks_.emplace(p,Block{n,view,protect});
    if(!e.second)return 0;
    if(!commit_physical(memory_,p,n)){blocks_.erase(e.first);return 0;}
    if(access==2){
        memory_.protect(0xa0000000+p,n,false);
        memory_.protect(0xc0000000+p,n,false);
        memory_.protect(0xe0000000+p-page,n,false);
    }
    return view+p-offset;
}
uint32_t PhysicalArena::physical_address(uint32_t a)const {
    auto it=find(a);
    if(it==blocks_.end())return UINT32_MAX;
    return a>=0xe0000000?a-0xe0000000+page:a&0x1fffffff;
}
std::map<uint32_t,PhysicalArena::Block>::const_iterator PhysicalArena::find(uint32_t a)const{
    if(a<0xa0000000)return blocks_.end();
    uint64_t p=a>=0xe0000000?uint64_t(a)-0xe0000000+page:a&0x1fffffff;
    if(p>=0x20000000)return blocks_.end();
    auto it=blocks_.upper_bound(uint32_t(p));
    if(it==blocks_.begin())return blocks_.end();
    --it;return p<uint64_t(it->first)+it->second.bytes?it:blocks_.end();
}
bool PhysicalArena::release(uint32_t a){
    auto it=find(a);
    if(it==blocks_.end()||physical_address(a)!=it->first)return false;
    auto p=it->first,n=it->second.bytes;
    if(!memory_.unmap(0xe0000000+p-page,n)||!memory_.unmap(0xc0000000+p,n)||
       !memory_.unmap(0xa0000000+p,n))throw std::logic_error("physical mapping changed outside allocator");
    blocks_.erase(it);return true;
}
uint32_t PhysicalArena::allocation_size(uint32_t a)const{
    auto it=find(a);return it==blocks_.end()?0:it->second.bytes;
}
uint32_t PhysicalArena::protection(uint32_t a)const{
    auto it=find(a);return it==blocks_.end()?0:it->second.protect&0x6ff;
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
