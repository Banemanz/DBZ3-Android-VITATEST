#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <new>
#include <vector>

namespace vita_recomp::render {
// Large, independently lifetimed image payloads and exact guest-byte
// snapshots must not fragment newlib's small general-purpose heap.
// The pool is a single bounded memblock on Vita and ordinary aligned
// memory on the host; allocations that cannot fit use the normal heap.
struct RenderStorageStats {
    size_t capacity=0, used=0, peak=0, largest_free=0, allocations=0, fallback=0;
};
void* render_storage_alloc(size_t bytes);
void render_storage_free(void* ptr,size_t bytes) noexcept;
RenderStorageStats render_storage_stats() noexcept;
// A GPU-readable range in the dedicated pool. Never expose ordinary heap
// memory, a partial allocation, or padded rows to GXM.
bool render_storage_range(const void* ptr,size_t bytes,void*& base,size_t& capacity) noexcept;

template<class T> struct RenderAllocator {
    using value_type=T;
    RenderAllocator() noexcept=default;
    template<class U> RenderAllocator(const RenderAllocator<U>&) noexcept {}
    [[nodiscard]] T* allocate(size_t n) {
        if(n>size_t(-1)/sizeof(T))throw std::bad_array_new_length();
        return static_cast<T*>(render_storage_alloc(n*sizeof(T)));
    }
    void deallocate(T* ptr,size_t n) noexcept{render_storage_free(ptr,n*sizeof(T));}
    template<class U> bool operator==(const RenderAllocator<U>&)const noexcept{return true;}
};
template<class T> using RenderBuffer=std::vector<T,RenderAllocator<T>>;
// Host fixture comparisons with pre-existing ordinary std::vectors.
template<class T> bool operator==(const RenderBuffer<T>& a,const std::vector<T>& b){
    return a.size()==b.size()&&std::equal(a.begin(),a.end(),b.begin());
}
template<class T> bool operator==(const std::vector<T>& a,const RenderBuffer<T>& b){return b==a;}
using RenderPixels=RenderBuffer<uint32_t>;
}
