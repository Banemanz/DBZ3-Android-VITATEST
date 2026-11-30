#pragma once

#include "guest_memory.hpp"
#include <algorithm>

namespace vita_recomp {
class KernelAbi;

// One execution instance, shared by all guest threads. Preserve the v0.10.0
// generated function signature; its 'base' parameter becomes an opaque token.
// Never add a guest address to that token.
template<class Context> class alignas(32) Execution {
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
        if (!count) { functions_.clear(); return true; }
        if (!entries) return false;
        std::vector<Mapping> candidate(entries, entries + count);
        std::sort(candidate.begin(), candidate.end(),
                  [](auto a, auto b){return a.guest < b.guest;});
        for (size_t i = 0; i < count; ++i)
            if (!candidate[i].guest || (candidate[i].guest & 3) || !candidate[i].host ||
                (i && candidate[i-1].guest == candidate[i].guest)) return false;
        functions_.swap(candidate);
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
        auto it = std::lower_bound(functions_.begin(), functions_.end(), a,
                           [](const Mapping& m, uint32_t v){return m.guest < v;});
        return it != functions_.end() && it->guest == a ? it->host : nullptr;
    }
    // Called from generated function prologues. The token serializes the
    // counter across guest threads; no native timer interrupts guest code.
    using Checkpoint=void (*)(KernelAbi&);
    static constexpr unsigned quantum=256;
    void set_checkpoint(Checkpoint hook) noexcept { checkpoint_=hook; }
    using SiteCheckpoint=void (*)(KernelAbi&,uint32_t);
    void set_site_checkpoint(SiteCheckpoint hook) noexcept {site_checkpoint_=hook;}
    void checkpoint(uint32_t site=0) {
        if(checkpoint_&&++calls_>=quantum){
            calls_=0;
            if(site_checkpoint_)site_checkpoint_(*kernel,site);
            else checkpoint_(*kernel);
        }
    }
    void call(uint32_t a, Context& ctx) {
        auto f = lookup(a);
        if (!f) throw Fault(FaultCode::bad_function,a,0);
        f(ctx,token());
    }
private:
    std::vector<Mapping> functions_;
    Checkpoint checkpoint_=nullptr;
    unsigned calls_=0;
    SiteCheckpoint site_checkpoint_=nullptr;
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
