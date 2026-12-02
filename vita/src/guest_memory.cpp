#include "vita_recomp/guest_memory.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#ifdef __vita__
#include <psp2/kernel/sysmem.h>
#include <malloc.h>
#endif
#include <limits>
#include <mutex>
#include <unordered_map>

namespace vita_recomp {
namespace {
std::string describe(FaultCode code, uint32_t address, size_t size) {
    char buf[100];
    std::snprintf(buf, sizeof(buf), "guest fault %u at %#010x (%u bytes)",
                  unsigned(code), unsigned(address), unsigned(size));
    return buf;
}
}
namespace {
// Kept outside GuestMemory to avoid enlarging the hot memory object. Hot
// scalar loads use the inlined tagged Page pointer test. Only
// trapped pages enter the checked slow path.
struct DeferredRange {
    uint32_t physical;size_t size;uint8_t* data;uint64_t key;
    std::shared_ptr<const void> payload;GuestMemory::DeferredWriter writer;
};
struct DeferredState {std::vector<DeferredRange> entries;GuestMemory::DeferredStats stats;};
struct DeferredRegistry {std::mutex lock;std::unordered_map<const GuestMemory*,DeferredState> states;};
DeferredRegistry& deferred_registry(){static DeferredRegistry r;return r;}
constexpr uint32_t physical_limit=0x20000000;
constexpr uint32_t physical_page=uint32_t(GuestMemory::page_size);
std::array<uint32_t,3> physical_views(uint32_t p){return {0xa0000000u+p,0xc0000000u+p,0xe0000000u+p-physical_page};}
bool overlap(uint32_t a,size_t n,uint32_t b,size_t m){return uint64_t(a)<uint64_t(b)+m&&uint64_t(b)<uint64_t(a)+n;}
}
GuestMemory::GuestMemory(size_t backing_budget_bytes)
    : flat_tags_(std::make_unique<uintptr_t[]>(flat_page_count)), budget_(backing_budget_bytes) {}
GuestMemory::~GuestMemory(){
    auto& r=deferred_registry();std::lock_guard lock(r.lock);r.states.erase(this);
}
uint8_t* GuestMemory::deferred_destination(uint32_t p,size_t n)const{
    // Caller holds registry lock. Full pages only; no E alias for physical
    // page zero. Reject extra alias registrations or mixed backing blocks.
    if(p<page_size||p%page_size||!n||n%page_size||p>=physical_limit||n>physical_limit-p)return nullptr;
    auto& registry=deferred_registry();
    if(auto it=registry.states.find(this);it!=registry.states.end()){
        for(auto& e:it->second.entries)if(overlap(p,n,e.physical,e.size)){
            // Exact replacement is safe because alias/protect/unmap
            // materializes a trapped mapping before changing it.
            return p==e.physical&&n==e.size?e.data:nullptr;
        }
    }
    const auto views=physical_views(p);
    const auto* first=page(views[0]);
    if(!first||!first->data()||!first->block||!first->writable())return nullptr;
    auto* b=first->block;
    if(b->refs!=3*(b->bytes/page_size))return nullptr;
    const auto start=reinterpret_cast<uintptr_t>(first->data()),base=reinterpret_cast<uintptr_t>(b->data);
    if(start<base||start-base>b->bytes||n>b->bytes-(start-base)||p<start-base+page_size)return nullptr;
    // Prove the *whole block* has exactly the canonical three aliases.
    // A mere reference count could hide a missing alias elsewhere and
    // an extra alias of a trapped page. Validate actual backing offsets.
    const uint32_t block_phys=p-uint32_t(start-base);
    if(b->bytes>physical_limit-block_phys)return nullptr;
    auto state=registry.states.find(this);
    for(auto view:physical_views(block_phys))for(size_t i=0;i<b->bytes;i+=page_size){
        const auto* pg=page(view+uint32_t(i));
        if(!pg||pg->block!=b)return nullptr;
        const uint32_t at=block_phys+uint32_t(i);
        if(at>=p&&uint64_t(at)<uint64_t(p)+n&&!pg->writable())return nullptr;
        if(pg->data()==b->data+i)continue;
        if(pg->data()||state==registry.states.end())return nullptr;
        bool trapped=false;
        for(auto& e:state->second.entries)
            if(at>=e.physical&&uint64_t(at)<uint64_t(e.physical)+e.size&&
               e.data+(at-e.physical)==b->data+i){trapped=true;break;}
        if(!trapped)return nullptr;
    }
    return first->data();
}
bool GuestMemory::can_defer_physical(uint32_t p,size_t n)const{
    auto& r=deferred_registry();std::lock_guard lock(r.lock);return deferred_destination(p,n)!=nullptr;
}
void GuestMemory::publish_deferred_pages(uint32_t p,size_t n,uint8_t* data)noexcept{
    for(auto view:physical_views(p))for(size_t i=0;i<n;i+=page_size){
        const auto address=view+uint32_t(i);
        page(address)->set_data(data?data+i:nullptr);
        publish_tag(address);
    }
}
bool GuestMemory::defer_physical(uint32_t p,size_t n,uint64_t key,
                              std::shared_ptr<const void> payload,DeferredWriter writer){
    constexpr size_t budget=8*1024*1024;
    if(!payload||!writer||!key||n>budget)return false;
    auto& registry=deferred_registry();std::lock_guard lock(registry.lock);
    auto* data=deferred_destination(p,n);if(!data)return false;
    try{
        auto& state=registry.states[this];
        auto& entries=state.entries;
        for(auto& e:entries)if(e.physical==p&&e.size==n){
            e={p,n,data,key,std::move(payload),writer};++state.stats.installed;++state.stats.replaced;state.stats.bytes+=n;
            return true; // prior bytes fully overwritten, never packed
        }
        size_t bytes=0;for(auto& e:entries)bytes+=e.size;
        while(!entries.empty()&&(entries.size()>=4||bytes+n>budget)){
            auto& e=entries.front();
            e.writer(e.data,e.size,e.payload.get(),e.key);
            publish_deferred_pages(e.physical,e.size,e.data);bytes-=e.size;
            state.stats.materialized_bytes+=e.size;++state.stats.evictions;entries.erase(entries.begin());++state.stats.materialized;
        }
        entries.push_back({p,n,data,key,std::move(payload),writer});
        publish_deferred_pages(p,n,nullptr);++state.stats.installed;state.stats.bytes+=n;
        return true;
    }catch(const std::bad_alloc&){return false;}
}
std::shared_ptr<const void> GuestMemory::deferred_physical(uint32_t p,size_t n,uint64_t key)const{
    auto& r=deferred_registry();std::lock_guard lock(r.lock);
    if(auto it=r.states.find(this);it!=r.states.end())for(auto& e:it->second.entries)
        if(e.physical==p&&e.size==n&&e.key==key){++it->second.stats.hits;return e.payload;}
    return {};
}
GuestMemory::DeferredView GuestMemory::deferred_physical_view(uint32_t p,size_t n,uint64_t key,uint64_t mask)const{
    auto& r=deferred_registry();std::lock_guard lock(r.lock);
    if(auto it=r.states.find(this);it!=r.states.end())for(auto& e:it->second.entries)
        if(e.physical==p&&e.size==n&&(e.key&mask)==(key&mask)){++it->second.stats.hits;return {e.payload,e.key};}
    return {};
}
void GuestMemory::materialize_deferred(uint32_t a,DeferredReason reason)const{
    auto& r=deferred_registry();std::lock_guard lock(r.lock);
    auto state=r.states.find(this);if(state==r.states.end())return;
    auto& entries=state->second.entries;
    for(auto it=entries.begin();it!=entries.end();++it){
        bool covered=false;for(auto view:physical_views(it->physical))covered|=a>=view&&uint64_t(a)<uint64_t(view)+it->size;
        if(!covered)continue;
        it->writer(it->data,it->size,it->payload.get(),it->key);
        const_cast<GuestMemory*>(this)->publish_deferred_pages(it->physical,it->size,it->data);
        auto& stats=state->second.stats;
        stats.materialized_bytes+=it->size;stats.last_address=a;stats.last_physical=it->physical;stats.last_key=it->key;
        if(reason==DeferredReason::read)++stats.reads;
        else if(reason==DeferredReason::write)++stats.writes;
        else ++stats.mapping_changes;
        entries.erase(it);++stats.materialized;return;
    }
}
void GuestMemory::flush_deferred_physical(){
    auto& r=deferred_registry();std::lock_guard lock(r.lock);
    if(auto it=r.states.find(this);it!=r.states.end()){
        auto& es=it->second.entries;
        while(!es.empty()){
            auto& e=es.back();e.writer(e.data,e.size,e.payload.get(),e.key);
            publish_deferred_pages(e.physical,e.size,e.data);
            it->second.stats.materialized_bytes+=e.size;++it->second.stats.flushes;es.pop_back();++it->second.stats.materialized;
        }
    }
}
GuestMemory::DeferredStats GuestMemory::deferred_stats()const{
    auto& r=deferred_registry();std::lock_guard lock(r.lock);
    if(auto it=r.states.find(this);it!=r.states.end()){
        auto s=it->second.stats;s.pending=it->second.entries.size();return s;
    }
    return {};
}
Fault::Fault(FaultCode code, uint32_t address, size_t size)
    : std::runtime_error(describe(code, address, size)), code_(code), address_(address), size_(size) {}

bool GuestMemory::valid_range(uint32_t a, size_t n) noexcept {
    return uint64_t(n) <= address_limit - a;
}
bool GuestMemory::page_range(uint32_t a, size_t n) noexcept {
    return n && !(a % page_size) && !(n % page_size) && valid_range(a, n)
        && (uint64_t(a) + n <= mmio_begin || a >= mmio_end);
}
bool GuestMemory::vacant(uint32_t a, size_t n) const {
    for (size_t offset = 0; offset < n; offset += page_size) {
        auto p = page(a + uint32_t(offset));
        if (p && p->block) return false;
    }
    return true;
}
bool GuestMemory::present(uint32_t a, size_t n) const {
    for (size_t offset = 0; offset < n; offset += page_size) {
        auto p = page(a + uint32_t(offset));
        if (!p || !p->block) return false;
    }
    return true;
}
void GuestMemory::prepare_tables(uint32_t a, size_t n) {
    const unsigned last = uint32_t(uint64_t(a) + n - 1) >> 22;
    for (unsigned i = a >> 22; i <= last; ++i)
        if (!tables_[i]) tables_[i] = std::make_unique<Table>();
}
GuestMemory::Backing::~Backing(){
#ifdef __vita__
    if(native_uid>=0){sceKernelFreeMemBlock(native_uid);return;}
#endif
    std::free(data);
}
uint32_t GuestMemory::Backing::claim() noexcept {
    for(uint32_t i=0;i<slots;++i)if(!occupied[i]){
        occupied[i]=1;++live;first=std::min(first,i);return i;
    }
    return no_slot;
}
void GuestMemory::Backing::release(uint32_t slot) noexcept {
    occupied[slot]=0;--live;
    if(first==slot){
        first=no_slot;
        for(uint32_t i=slot+1;i<slots;++i)if(occupied[i]){first=i;break;}
    }
}
GuestMemory::Block::~Block(){
    if(storage&&slot!=no_slot)storage->release(slot);
}
std::shared_ptr<GuestMemory::Backing> GuestMemory::allocate_backing(size_t n,bool pooled,bool native_only){
    auto b=std::make_shared<Backing>();
    b->bytes=n;
    if(pooled)b->slots=uint32_t(n/slice_size);
#ifdef __vita__
    // Large allocations belong in native memory, not thousands of newlib
    // heap chunks. Preserve native room for runtime/GXM and allow fallback
    // if the reported free-memory query is unavailable.
    SceKernelFreeMemorySizeInfo info{};info.size=sizeof(info);
    if(n>=256*1024&&(sceKernelGetFreeMemorySize(&info)<0||
       (info.size_user>0&&uint64_t(info.size_user)>=n+24ull*1024*1024))){
        auto uid=sceKernelAllocMemBlock("VitaGuestBacking",SCE_KERNEL_MEMBLOCK_TYPE_USER_RW,n,nullptr);
        if(uid>=0){
            void* address=nullptr;
            if(sceKernelGetMemBlockBase(uid,&address)>=0&&address){
                b->native_uid=uid;b->data=static_cast<uint8_t*>(address);
            }else sceKernelFreeMemBlock(uid);
        }
    }
    if(!b->data&&!native_only)b->data=static_cast<uint8_t*>(memalign(page_size,n));
#else
    if(!native_only)b->data=static_cast<uint8_t*>(std::aligned_alloc(page_size,n));
#endif
    return b->data?b:nullptr;
}
GuestMemory::BackingStats GuestMemory::backing_stats()const noexcept {
    BackingStats s{};
    for(auto& b:blocks_)if(b->leader()){
        auto& storage=*b->storage;
        s.retained+=storage.bytes;
        if(storage.native_uid>=0)s.native+=storage.bytes;
        s.available+=size_t(storage.slots-storage.live)*slice_size;
        ++s.segments;
    }
    return s;
}
void GuestMemory::publish_block(uint32_t a,std::unique_ptr<Block> block,bool writable){
    auto* owner=block.get();
    auto n=owner->bytes;
    owner->refs=n/page_size;
    blocks_.push_back(std::move(block));
    for(size_t off=0;off<n;off+=page_size){
        const auto address=a+uint32_t(off);
        *page(address)={owner->data+off,owner,writable};
        publish_tag(address);
    }
    committed_+=n;mapped_+=n/page_size;
}
bool GuestMemory::commit(uint32_t a,size_t n,bool writable){
    if(!page_range(a,n)||n>budget_-committed_||!vacant(a,n))return false;
    auto retained=backing_stats().retained;
    if(retained>budget_||n>budget_-retained)return false;
    try{
        prepare_tables(a,n);
        auto b=std::make_unique<Block>();
        b->storage=allocate_backing(n,false);
        if(!b->storage)return false;
        b->data=b->storage->data;b->bytes=n;
        std::memset(b->data,0,n);
        publish_block(a,std::move(b),writable);
        return true;
    }catch(const std::bad_alloc&){return false;}
}
bool GuestMemory::commit_chunked(uint32_t a,size_t n,bool writable){
    if(n<slice_size)return commit(a,n,writable);
    if(!page_range(a,n)||n>budget_-committed_||!vacant(a,n))return false;
    // One transaction: reserve the vector and allocate all backing before
    // publishing any guest mappings. Failed attempts release every claimed
    // slot and newly allocated segment automatically.
    try{
        prepare_tables(a,n);
        const size_t count=n/slice_size+bool(n%slice_size);
        std::vector<std::unique_ptr<Block>> pending;
        pending.reserve(count);
        blocks_.reserve(blocks_.size()+count);
        auto stats=backing_stats();
        size_t retained=stats.retained;
        std::vector<std::shared_ptr<Backing>> pools;
        pools.reserve(stats.segments+count/(segment_size/slice_size)+1);
        for(auto& b:blocks_)if(b->leader()&&b->storage->live<b->storage->slots)
            pools.push_back(b->storage);
        size_t remaining=n;
        size_t pool_index=0;
        while(remaining>=slice_size){
            while(pool_index<pools.size()&&pools[pool_index]->live==pools[pool_index]->slots)++pool_index;
            if(pool_index==pools.size()){
                if(retained>budget_||budget_-retained<slice_size)return false;
                size_t bytes=std::min({remaining,segment_size,budget_-retained});
                bytes-=bytes%slice_size;
                std::shared_ptr<Backing> storage;
                // Fragmentation may prevent a big memblock allocation.
                // Try smaller native segments before consuming the newlib
                // heap; then allow a genuine heap-backed fallback.
#ifdef __vita__
                for(size_t attempt=bytes;attempt>=256*1024;attempt=(attempt/2)/slice_size*slice_size){
                    storage=allocate_backing(attempt,true,true);
                    if(storage){bytes=attempt;break;}
                }
#endif
                if(!storage)while(bytes>=slice_size){
                    storage=allocate_backing(bytes,true);
                    if(storage)break;
                    bytes=(bytes/2)/slice_size*slice_size;
                }
                if(!storage)return false;
                retained+=bytes;pools.push_back(std::move(storage));
            }
            auto b=std::make_unique<Block>();
            b->storage=pools[pool_index];b->slot=b->storage->claim();
            if(b->slot==no_slot)throw std::logic_error("guest backing pool exhausted");
            b->data=b->storage->data+size_t(b->slot)*slice_size;b->bytes=slice_size;
            pending.push_back(std::move(b));
            remaining-=slice_size;
        }
        if(remaining){
            if(retained>budget_||remaining>budget_-retained)return false;
            auto b=std::make_unique<Block>();
            b->storage=allocate_backing(remaining,false);
            if(!b->storage)return false;
            b->data=b->storage->data;b->bytes=remaining;pending.push_back(std::move(b));
        }
        // Clear only after the complete request has real backing, avoiding
        // repeatedly zeroing hundreds of MiB on failed allocation probes.
        uint32_t address=a;
        for(auto& b:pending){
            auto bytes=b->bytes;std::memset(b->data,0,bytes);
            publish_block(address,std::move(b),writable);address+=uint32_t(bytes);
        }
        return true;
    }catch(const std::bad_alloc&){return false;}
}
bool GuestMemory::alias(uint32_t dst, uint32_t src, size_t n, bool writable) {
    if (!page_range(dst,n) || !page_range(src,n) || !vacant(dst,n) || !present(src,n)) return false;
    // Alias permissions cannot elevate a read-only source.
    if (writable)
        for (size_t off = 0; off < n; off += page_size)
            if (!page(src + uint32_t(off))->writable()) return false;
    // Ensure new aliases cannot bypass a deferred physical projection.
    for(size_t off=0;off<n;off+=page_size){auto a=src+uint32_t(off);if(!page(a)->data())materialize_deferred(a,DeferredReason::mapping);}
    try { prepare_tables(dst,n); } catch (const std::bad_alloc&) { return false; }
    for (size_t off = 0; off < n; off += page_size) {
        auto p = *page(src + uint32_t(off));
        p.set_writable(writable);
        ++p.block->refs;
        *page(dst + uint32_t(off)) = p;
        publish_tag(dst + uint32_t(off));
    }
    mapped_ += n / page_size;
    return true;
}
bool GuestMemory::unmap(uint32_t a, size_t n) {
    if (!page_range(a,n) || !present(a,n)) return false;
    for (size_t off = 0; off < n; off += page_size) {
        auto at=a+uint32_t(off);if(!page(at)->data())materialize_deferred(at,DeferredReason::mapping);
        auto& p = *page(at);
        --p.block->refs;
        p = {};
        publish_tag(at);
    }
    mapped_ -= n / page_size;
    blocks_.erase(std::remove_if(blocks_.begin(), blocks_.end(), [&](const auto& b) {
        if (b->refs) return false;
        committed_ -= b->bytes;
        return true;
    }), blocks_.end());
    // Keep page tables until shutdown; remapping is cheap and their overhead is reported.
    return true;
}
bool GuestMemory::protect(uint32_t a, size_t n, bool writable) {
    if (!page_range(a,n) || !present(a,n)) return false;
    for (size_t off = 0; off < n; off += page_size){auto at=a+uint32_t(off);if(!page(at)->data())materialize_deferred(at,DeferredReason::mapping);page(at)->set_writable(writable);publish_tag(at);}
    return true;
}
size_t GuestMemory::metadata_bytes() const noexcept {
    size_t bytes = sizeof(tables_) + flat_page_count*sizeof(uintptr_t) + blocks_.size() * sizeof(Block) + backing_stats().segments * sizeof(Backing)
                 + blocks_.capacity() * sizeof(std::unique_ptr<Block>);
    for (const auto& t : tables_) if (t) bytes += sizeof(Table);
    return bytes;
}
const GuestMemory::Page& GuestMemory::checked(uint32_t a, Access access) const {
    if (is_mmio(a)) throw Fault(FaultCode::mmio,a,1);
    auto p = page(a);
    if (!p || !p->block) throw Fault(FaultCode::unmapped,a,1);
    if (access == Access::write && !p->writable()) throw Fault(FaultCode::protection,a,1);
    if(!p->data())materialize_deferred(a,access==Access::read?DeferredReason::read:DeferredReason::write);
    if(!p->data())throw Fault(FaultCode::unmapped,a,1);
    return *p;
}
void GuestMemory::validate(uint32_t a, size_t n, Access access) const {
    if (!valid_range(a,n)) throw Fault(FaultCode::range,a,n);
    for (size_t off = 0; off < n;) {
        const auto here = a + uint32_t(off);
        checked(here, access);
        off += std::min(n-off, page_size - (here & (page_size-1)));
    }
}
const uint8_t* GuestMemory::contiguous(uint32_t a, size_t n, size_t align, Access access) const {
    if (!n || !valid_range(a,n)) throw Fault(FaultCode::range,a,n);
    if (!align || align > page_size || (align & (align-1)) || (a & (align-1))) throw Fault(FaultCode::unaligned,a,n);
    if (n <= page_size && align <= page_size)
        if (auto p = fast_page(a,n,access)) return p;
    const auto& first = checked(a,access);
    auto p = first.data() + (a & (page_size-1));
    for (uint64_t off = page_size - (a & (page_size-1)); off < n; off += page_size) {
        const auto& next = checked(a + uint32_t(off),access);
        // Integer comparison avoids pointer arithmetic outside an allocation.
        if (next.block != first.block ||
            reinterpret_cast<uintptr_t>(next.data()) - reinterpret_cast<uintptr_t>(p) != off)
            throw Fault(FaultCode::range,a,n);
    }
    return p;
}
const uint8_t* GuestMemory::raw_read(uint32_t a, size_t n, size_t align) const {
    return contiguous(a,n,align,Access::read);
}
uint8_t* GuestMemory::raw_write(uint32_t a, size_t n, size_t align) {
    return const_cast<uint8_t*>(contiguous(a,n,align,Access::write));
}
bool GuestMemory::mapped_readable(uint32_t a,size_t n)const noexcept{
    if(!n||!valid_range(a,n)||(uint64_t(a)+n>mmio_begin&&a<mmio_end))return false;
    for(size_t off=0;off<n;){
        const auto at=a+uint32_t(off);const auto* p=page(at);
        if(!p||!p->block)return false;
        off+=std::min(n-off,page_size-(at&(page_size-1)));
    }
    return true;
}
void GuestMemory::check_read(uint32_t a,size_t n,size_t align)const{
    if(!n||!valid_range(a,n))throw Fault(FaultCode::range,a,n);
    if(!align||align>page_size||(align&(align-1))||(a&(align-1)))throw Fault(FaultCode::unaligned,a,n);
    for(size_t off=0;off<n;){
        const auto at=a+uint32_t(off);
        if(is_mmio(at))throw Fault(FaultCode::mmio,at,1);
        const auto* p=page(at);
        if(!p||!p->block)throw Fault(FaultCode::unmapped,at,1);
        off+=std::min(n-off,page_size-(at&(page_size-1)));
    }
}
void GuestMemory::check_write(uint32_t a,size_t n,size_t align)const{
    if(!n||!valid_range(a,n))throw Fault(FaultCode::range,a,n);
    if(!align||align>page_size||(align&(align-1))||(a&(align-1)))throw Fault(FaultCode::unaligned,a,n);
    for(size_t off=0;off<n;){
        const auto at=a+uint32_t(off);
        if(is_mmio(at))throw Fault(FaultCode::mmio,at,1);
        const auto* p=page(at);
        if(!p||!p->block)throw Fault(FaultCode::unmapped,at,1);
        if(!p->writable())throw Fault(FaultCode::protection,at,1);
        off+=std::min(n-off,page_size-(at&(page_size-1)));
    }
}
void GuestMemory::read(uint32_t a, void* output, size_t n) const {
    validate(a,n,Access::read);
    auto out = static_cast<uint8_t*>(output);
    for (size_t off = 0; off < n;) {
        auto here = a + uint32_t(off);
        auto chunk = std::min(n-off,page_size-(here & (page_size-1)));
        std::memcpy(out+off,page(here)->data()+(here & (page_size-1)),chunk);
        off += chunk;
    }
}
void GuestMemory::write(uint32_t a, const void* input, size_t n) {
    // Validate everything first so a crossing store never partly changes RAM.
    validate(a,n,Access::write);
    auto in = static_cast<const uint8_t*>(input);
    for (size_t off = 0; off < n;) {
        auto here = a + uint32_t(off);
        auto chunk = std::min(n-off,page_size-(here & (page_size-1)));
        std::memcpy(page(here)->data()+(here & (page_size-1)),in+off,chunk);
        off += chunk;
    }
}
std::string GuestMemory::read_string(uint32_t a, size_t n) const {
    validate(a,n,Access::read);
    std::string value(n,'\0');
    read(a,value.data(),n);
    return value;
}

} // namespace vita_recomp
