#include "vita_recomp/kernel_pool.hpp"
#include <algorithm>
#include <iterator>
namespace vita_recomp {
uint32_t KernelPool::allocate(uint32_t bytes,uint32_t tag,bool zero){
    constexpr uint32_t gran=65536,begin=0x60000000,end=0x6d000000;
    if(!bytes||bytes>memory_.budget_bytes())return 0;
    uint64_t n=(uint64_t(bytes)+15)&~15ull;
    if(n>uint64_t(end)-begin)return 0;
    auto take=[&](auto it)->uint32_t{
        auto& slab=it->second;
        for(auto f=slab.free.begin();f!=slab.free.end();++f){
            if(f->second<n)continue;
            uint32_t addr=f->first,remain=f->second-uint32_t(n);
            allocations_.emplace(addr,Allocation{it->first,uint32_t(n),tag});
            if(remain){auto node=slab.free.extract(f);node.key()+=uint32_t(n);node.mapped()=remain;slab.free.insert(std::move(node));}
            else slab.free.erase(f);
            ++slab.live;
            if(zero){
                std::array<uint8_t,4096> z{};
                for(uint32_t at=0;at<n;){auto count=std::min<uint32_t>(uint32_t(n)-at,z.size());memory_.write(addr+at,z.data(),count);at+=count;}
            }
            return addr;
        }
        return 0;
    };
    for(auto it=slabs_.begin();it!=slabs_.end();++it){if(auto p=take(it))return p;}
    uint32_t size=uint32_t((n+gran-1)&~uint64_t(gran-1));uint32_t base=begin;
    for(const auto& s:slabs_){if(uint64_t(base)+size<=s.first)break;base=s.first+s.second.bytes;}
    if(uint64_t(base)+size>end)return 0;
    auto i=slabs_.emplace(base,Slab{size,{{base,size}},0}).first;
    if(!memory_.commit(base,size)){slabs_.erase(i);return 0;}
    try{return take(i);}catch(...){memory_.unmap(base,size);slabs_.erase(i);throw;}
}
bool KernelPool::release(uint32_t addr){
    auto a=allocations_.find(addr);if(a==allocations_.end())return false;
    auto it=slabs_.find(a->second.slab);auto& slab=it->second;
    if(slab.live==1){
        if(!memory_.unmap(it->first,slab.bytes))throw std::logic_error("pool mapping changed");
        slabs_.erase(it);allocations_.erase(a);return true;
    }
    auto size=a->second.bytes;
    auto pos=slab.free.lower_bound(addr);
    if(pos!=slab.free.begin()){
        auto before=std::prev(pos);
        if(uint64_t(before->first)+before->second==addr){addr=before->first;size+=before->second;slab.free.erase(before);}
    }
    if(pos!=slab.free.end()&&uint64_t(addr)+size==pos->first){size+=pos->second;slab.free.erase(pos);}
    slab.free.emplace(addr,size);--slab.live;allocations_.erase(a);return true;
}
uint32_t KernelPool::size(uint32_t addr)const{
    auto a=allocations_.find(addr);return a==allocations_.end()?0:a->second.bytes;
}
}
