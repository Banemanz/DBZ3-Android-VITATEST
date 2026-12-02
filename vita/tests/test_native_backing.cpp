#include "vita_recomp/guest_memory.hpp"
#include <psp2/kernel/sysmem.h>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <algorithm>

namespace {
constexpr size_t mib=1024*1024,gran=65536;
constexpr size_t capacity=280*mib;
size_t native_used=0,largest=capacity,calls=0,failed_native=0,heap_attempts=0;
int uid=1;
struct Entry {void* ptr;size_t bytes;};
std::map<int,Entry> blocks;
void require(bool x,const char* label){
    if(!x){std::fprintf(stderr,"FAIL native backing: %s\n",label);std::exit(1);}
    std::printf("PASS native backing: %s\n",label);
}
}
int sceKernelGetFreeMemorySize(SceKernelFreeMemorySizeInfo* info){
    info->size_user=int(capacity-native_used);return 0;
}
int sceKernelAllocMemBlock(const char*,int,size_t n,void*){
    ++calls;
    if(n>largest||n>capacity-native_used){++failed_native;return -1;}
    auto* p=std::aligned_alloc(4096,n);
    if(!p)return -1;
    int h=uid++;blocks.emplace(h,Entry{p,n});native_used+=n;return h;
}
int sceKernelGetMemBlockBase(int h,void** p){
    auto it=blocks.find(h);if(it==blocks.end())return -1;*p=it->second.ptr;return 0;
}
int sceKernelFreeMemBlock(int h){
    auto it=blocks.find(h);if(it==blocks.end())return -1;
    std::free(it->second.ptr);native_used-=it->second.bytes;blocks.erase(it);return 0;
}
// Linker wrapping denies heap backing. This proves pooled VM can genuinely
// run from the native path rather than accidentally passing on Linux malloc.
extern "C" void* __wrap_memalign(size_t,size_t){++heap_attempts;return nullptr;}

int main(){
    using vita_recomp::GuestMemory;
    {
        constexpr size_t prior=104337408,request=0x09610000;
        GuestMemory m(256*mib);
        require(m.commit(0x90000000,prior),"startup-sized prior backing uses native memblock");
        require(m.commit_chunked(0x40000000,request),"150 MiB request succeeds with heap fallback disabled");
        auto s=m.backing_stats();
        require(s.native==prior+request&&s.retained==s.native&&s.segments==20,"real native bytes and bounded segments");
        require(!heap_attempts&&native_used==s.retained,"zero newlib guest-backing allocations");
        m.store<uint32_t>(0x40010000,0xdeadbeef);
        require(m.unmap(0x40010000,gran)&&m.backing_stats().available==gran,"decommit frees logical slot");
        require(m.commit_chunked(0x50000000,gran)&&m.load<uint32_t>(0x50000000)==0&&m.backing_stats().retained==s.retained,"recycled slot zeroed, no new memblock");
        require(m.unmap(0x40000000,gran)&&m.unmap(0x40020000,request-2*gran)&&m.unmap(0x50000000,gran)&&m.unmap(0x90000000,prior)&&native_used==0,"all native segments returned");
    }
    {
        GuestMemory m(64*mib);
        largest=4*mib;
        auto before=failed_native;
        require(m.commit_chunked(0x40000000,24*mib),"fragmented native allocator retries smaller segments");
        require(m.backing_stats().native==24*mib&&m.backing_stats().segments==6&&failed_native>before&&!heap_attempts,"fragmentation fallback remains native");
    }
    require(native_used==0&&blocks.empty(),"destructor releases native memblocks");
    {
        // Force actual backing failure after several segments are acquired.
        // The request fits guest budget but exceeds native headroom, and
        // fallback is denied. Nothing may remain mapped or retained.
        largest=capacity;
        GuestMemory m(300*mib);
        require(!m.commit_chunked(0x40000000,260*mib),"native pressure returns failure");
        require(m.committed_bytes()==0&&m.mapped_pages()==0&&m.backing_stats().retained==0&&native_used==0,"failed bulk request is atomic and leaks no memblocks");
        require(m.commit_chunked(0x40000000,16*mib),"subsequent feasible request succeeds after rollback");
    }
    require(native_used==0&&blocks.empty(),"failure/recovery teardown clean");
    std::printf("NATIVE BACKING RESULT: all checks passed (%zu memblock attempts, %zu native failures)\n",calls,failed_native);
}
