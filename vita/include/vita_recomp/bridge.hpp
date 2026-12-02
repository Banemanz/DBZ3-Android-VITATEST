#pragma once

#include "guest_memory.hpp"
#include "aot_bulk.hpp"
#include <algorithm>

namespace vita_recomp {
class KernelAbi;

// One execution instance, shared by all guest threads. Preserve the v0.10.0
// generated function signature; its 'base' parameter becomes an opaque token.
// Never add a guest address to that token.
template<class Context> class alignas(32) Execution {
public:
    using Checkpoint=void (*)(KernelAbi&);
    using SiteCheckpoint=void (*)(KernelAbi&,uint32_t);
    static constexpr unsigned quantum=256;
private:
    // Every generated entry/backedge touches this word. Keep it at a
    // short immediate offset, ahead of the multi-KiB memory directory;
    // zero is the disabled sentinel. No pointer check on the hot path.
    unsigned countdown_=0;
    Checkpoint checkpoint_=nullptr;
    SiteCheckpoint site_checkpoint_=nullptr;
public:
    using Function = void (*)(Context&, uint8_t*);
    struct Mapping { uint32_t guest; Function host; };
    explicit Execution(size_t memory_budget) : memory(memory_budget) {}
    Execution(const Execution&) = delete;
    Execution& operator=(const Execution&) = delete;
    GuestMemory memory;
    // Non-owning kernel connection. The bootstrap owner must keep the
    // kernel alive through all generated calls.
    KernelAbi* kernel=nullptr;

    uint8_t* token() noexcept { return reinterpret_cast<uint8_t*>(this); }
    static Execution& from(uint8_t* token) noexcept {
        return *reinterpret_cast<Execution*>(token);
    }

    // Install once, before execution; guest address and host function pointer
    // are kept in their respective domains. Hooks may override entries at
    // setup time. The sorted table avoids reserving a giant flat address range.
    bool install(const Mapping* entries, size_t count) {
        if (!count) { functions_.clear(); dispatch_ = {}; call_cache_={}; return true; }
        if (!entries || count > UINT32_MAX) return false;
        std::vector<Mapping> candidate(entries, entries + count);
        std::sort(candidate.begin(), candidate.end(),
                  [](auto a, auto b){return a.guest < b.guest;});
        for (size_t i = 0; i < count; ++i)
            if (!candidate[i].guest || (candidate[i].guest & 3) || !candidate[i].host ||
                (i && candidate[i-1].guest == candidate[i].guest)) return false;
        // Each occupied 4 MiB region gets a compact immutable page-boundary
        // index. No per-call allocation, mutation, guess or hash collision.
        // The final sparse bucket contains the exact sorted guest addresses.
        decltype(dispatch_) directory;
        for (size_t begin=0; begin<count;) {
            const auto root=candidate[begin].guest >> root_shift;
            size_t end=begin+1;
            while(end<count && candidate[end].guest>>root_shift==root) ++end;
            auto index=std::make_unique<DispatchIndex>();
            size_t cursor=begin;
            for(size_t bucket=0;bucket<=buckets_per_root;++bucket){
                while(cursor<end && ((candidate[cursor].guest & root_mask)>>bucket_shift)<bucket) ++cursor;
                (*index)[bucket]=cursor;
            }
            directory[root]=std::move(index);
            begin=end;
        }
        functions_.swap(candidate);
        dispatch_.swap(directory);
        call_cache_={};
        return true;
    }
    // Add setup-time runtime exports without replacing previously installed
    // compiled mappings. install validates the whole candidate transaction.
    bool extend(const Mapping* entries,size_t count){
        if(!count)return true;
        if(!entries)return false;
        auto candidate=functions_;
        candidate.insert(candidate.end(),entries,entries+count);
        return install(candidate.data(),candidate.size());
    }
    Function lookup(uint32_t a) const noexcept {
        if (a & 3) return nullptr;
        const auto& root=dispatch_[a >> root_shift];
        if(!root) return nullptr;
        const auto bucket=(a & root_mask)>>bucket_shift;
        const size_t first=(*root)[bucket],last=(*root)[bucket+1];
        // Usually 0-3 entries (256-byte ranges). Larger buckets are still
        // correct and bounded by the original binary-search algorithm.
        if(last-first<=8){
            for(size_t i=first;i<last;++i)
                if(functions_[i].guest==a)return functions_[i].host;
            return nullptr;
        }
        auto it = std::lower_bound(functions_.begin()+first, functions_.begin()+last, a,
                           [](const Mapping& m, uint32_t v){return m.guest < v;});
        return it != functions_.begin()+last && it->guest == a ? it->host : nullptr;
    }
    // Called from generated function prologues. The token serializes the
    // counter across guest threads; no native timer interrupts guest code.
    void set_checkpoint(Checkpoint hook) noexcept {
        checkpoint_=hook;countdown_=hook?quantum:0;
    }
    void set_site_checkpoint(SiteCheckpoint hook) noexcept {site_checkpoint_=hook;}
    void checkpoint(uint32_t site=0) {
        const unsigned n=countdown_;
        if(n>1){countdown_=n-1;return;}
        if(n==1){
            countdown_=quantum;
            if(site_checkpoint_)site_checkpoint_(*kernel,site);
            else checkpoint_(*kernel);
        }
    }
    unsigned bulk_checkpoint_budget(uint32_t remaining) const noexcept {
        return std::min(remaining,countdown_?countdown_:quantum);
    }
    void account_bulk_checkpoints(unsigned n) noexcept {
        if(countdown_&&n>1)countdown_-=n-1;
    }
    // Exact, execution-local hot target cache: setup-time installation /
    // extension clears every slot, and a collision always takes the
    // authoritative sparse dispatch. Null targets may also be cached.
    Function cached_lookup(uint32_t a) noexcept {
        auto& e=call_cache_[((a>>2)^(a>>12))&(call_cache_.size()-1)];
        if(e.guest==a)return e.host;
        auto f=lookup(a);e={a,f};return f;
    }
    void call(uint32_t a, Context& ctx) {
        auto f = cached_lookup(a);
        if (!f) throw Fault(FaultCode::bad_function,a,0);
        f(ctx,token());
    }
private:
    static constexpr unsigned root_shift=22,bucket_shift=8;
    static constexpr uint32_t root_mask=(uint32_t(1)<<root_shift)-1;
    static constexpr size_t buckets_per_root=size_t(1)<<(root_shift-bucket_shift);
    using DispatchIndex=std::array<uint32_t,buckets_per_root+1>;
    std::vector<Mapping> functions_;
    std::array<std::unique_ptr<DispatchIndex>,1024> dispatch_{};
    std::array<Mapping,512> call_cache_{};
};

// v0.10 Xbox physical views: A/C mirror the same physical offset; E starts
// one 4 KiB page later. Return false without leaving a partial new allocation.
inline bool commit_physical(GuestMemory& mem, uint32_t physical, size_t n) {
    constexpr uint32_t limit = 0x20000000u;
    if (!n || physical >= limit || uint64_t(n) > limit - physical ||
        (physical % GuestMemory::page_size) || (n % GuestMemory::page_size)) return false;
    const uint32_t a = 0xa0000000u + physical;
    const uint32_t c = 0xc0000000u + physical;
    if (!mem.commit(a,n)) return false;
    if (!mem.alias(c,a,n)) { mem.unmap(a,n); return false; }
    const size_t skip = physical == 0 ? GuestMemory::page_size : 0;
    if (skip < n) {
        const uint32_t e = 0xe0000000u + physical + uint32_t(skip) - uint32_t(GuestMemory::page_size);
        if (!mem.alias(e,a+uint32_t(skip),n-skip)) {
            mem.unmap(c,n); mem.unmap(a,n); return false;
        }
    }
    return true;
}

} // namespace vita_recomp
