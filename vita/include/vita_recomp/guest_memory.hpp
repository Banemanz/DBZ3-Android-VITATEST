#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace vita_recomp {

enum class Access { read, write };
enum class FaultCode { unmapped, protection, range, unaligned, mmio, bad_function };

class Fault : public std::runtime_error {
public:
    Fault(FaultCode code, uint32_t address, size_t size);
    FaultCode code() const noexcept { return code_; }
    uint32_t address() const noexcept { return address_; }
    size_t size() const noexcept { return size_; }
private:
    FaultCode code_;
    uint32_t address_;
    size_t size_;
};

// MMIO values are in guest numeric byte order, not raw host byte order.
// A false return means unimplemented; it is never silently treated as zero.
struct Mmio {
    void* userdata = nullptr;
    bool (*read)(void*, uint32_t, unsigned, uint64_t&) = nullptr;
    bool (*write)(void*, uint32_t, unsigned, uint64_t) = nullptr;
};

// 32-bit guest addresses are identifiers, NOT host pointers. Mappings are
// changed only with all guest/render workers quiescent. Concurrent RAM access
// synchronization is the caller's responsibility (as with normal RAM).
class GuestMemory {
public:
    static constexpr size_t page_size = 4096;
    static constexpr uint64_t address_limit = uint64_t{1} << 32;
    static constexpr uint32_t mmio_begin = 0x7f000000u;
    static constexpr uint32_t mmio_end = 0x80000000u;
    explicit GuestMemory(size_t backing_budget_bytes);
    ~GuestMemory();
    GuestMemory(const GuestMemory&) = delete;
    GuestMemory& operator=(const GuestMemory&) = delete;

    // Entire page-aligned range is committed or rejected. Contiguous allocation
    // for ordinary buffers; aliases don't allocate a second copy of RAM.
    bool commit(uint32_t address, size_t size, bool writable = true);
    // Virtual RAM uses small independently reclaimable logical slices carved
    // from larger backing allocations. Physical/DMA mappings use commit().
    bool commit_chunked(uint32_t address,size_t size,bool writable=true);
    struct BackingStats {size_t retained=0,native=0,available=0,segments=0;};
    BackingStats backing_stats()const noexcept;
    bool alias(uint32_t destination, uint32_t source, size_t size, bool writable = true);
    bool unmap(uint32_t address, size_t size);
    bool protect(uint32_t address, size_t size, bool writable);
    size_t committed_bytes() const noexcept { return committed_; }
    size_t mapped_pages() const noexcept { return mapped_; }
    size_t budget_bytes() const noexcept { return budget_; }
    size_t metadata_bytes() const noexcept;

    void set_mmio(Mmio mmio) noexcept { mmio_ = mmio; }

    // Raw access only for an explicitly sized, aligned, contiguous span.
    // A span can cross a page if all constituent pages share one allocation.
    const uint8_t* raw_read(uint32_t address, size_t size, size_t alignment = 1) const;
    uint8_t* raw_write(uint32_t address, size_t size, size_t alignment = 1);
    // ABI callers validating a buffer need not require host-contiguous RAM.
    void check_read(uint32_t address,size_t size,size_t alignment=1) const;
    // Metadata-only residency: does not observe deferred bytes.
    bool mapped_readable(uint32_t address,size_t size)const noexcept;
    void check_write(uint32_t address,size_t size,size_t alignment=1) const;
    // Full page-aligned physical writes may be represented by an immutable
    // payload until a CPU/incompatible GPU access actually needs bytes.
    // The three A/C/E views are trapped together using the existing
    // null-data slow-path sentinel, including the tagged write bit.
    using DeferredWriter=void(*)(uint8_t*,size_t,const void*,uint64_t);
    struct DeferredStats {uint64_t installed=0,replaced=0,materialized=0,bytes=0,hits=0;size_t pending=0;
        uint64_t reads=0,writes=0,mapping_changes=0,evictions=0,flushes=0,materialized_bytes=0;
        uint32_t last_address=0,last_physical=0;uint64_t last_key=0;
    };
    struct DeferredView {std::shared_ptr<const void> payload;uint64_t key=0;};
    bool can_defer_physical(uint32_t physical,size_t bytes)const;
    bool defer_physical(uint32_t physical,size_t bytes,uint64_t key,
                        std::shared_ptr<const void> payload,DeferredWriter writer);
    std::shared_ptr<const void> deferred_physical(uint32_t physical,size_t bytes,uint64_t key)const;
    DeferredView deferred_physical_view(uint32_t physical,size_t bytes,uint64_t key,uint64_t mask)const;
    void flush_deferred_physical();
    DeferredStats deferred_stats()const;

    void read(uint32_t address, void* destination, size_t size) const;
    void write(uint32_t address, const void* source, size_t size);
    std::string read_string(uint32_t address, size_t size) const;

    template<class T> T load(uint32_t address) const {
        static_assert(std::is_unsigned_v<T> && (sizeof(T)==1 || sizeof(T)==2 || sizeof(T)==4 || sizeof(T)==8));
        T raw;
        if (auto p = fast_page(address, sizeof(T), Access::read)) {
            std::memcpy(&raw, p, sizeof(T));
        } else {
            read(address, &raw, sizeof(T));
        }
        return endian(raw);
    }
    template<class T> void store(uint32_t address, T value) {
        static_assert(std::is_unsigned_v<T> && (sizeof(T)==1 || sizeof(T)==2 || sizeof(T)==4 || sizeof(T)==8));
        T raw = endian(value);
        if (auto p = fast_page(address, sizeof(T), Access::write)) {
            std::memcpy(p, &raw, sizeof(T));
        } else {
            write(address, &raw, sizeof(T));
        }
    }
    // Owner-local AOT straight-line RAM window. The emitter proves a fixed
    // base, no intervening calls/checkpoints/labels and a bounded span;
    // failed preflight is non-observing and each original access then
    // executes in order (including deferred reads and protection faults).
    // Never keep this token across a guest mapping change.
    struct AotWindow { uint8_t* data; uint32_t origin; };
    AotWindow aot_window(uint32_t origin,size_t bytes,Access access) const noexcept {
        return {bytes && bytes<=page_size?fast_page(origin,bytes,access):nullptr,origin};
    }
    template<class T> T window_load(const AotWindow& w,uint32_t offset) const {
        static_assert(std::is_unsigned_v<T> && (sizeof(T)==1 || sizeof(T)==2 || sizeof(T)==4 || sizeof(T)==8));
        if(!w.data)return load<T>(w.origin+offset);
        T raw;std::memcpy(&raw,w.data+offset,sizeof(T));return endian(raw);
    }
    template<class T> void window_store(const AotWindow& w,uint32_t offset,T value) {
        static_assert(std::is_unsigned_v<T> && (sizeof(T)==1 || sizeof(T)==2 || sizeof(T)==4 || sizeof(T)==8));
        if(!w.data){store<T>(w.origin+offset,value);return;}
        T raw=endian(value);std::memcpy(w.data+offset,&raw,sizeof(T));
    }
    template<class T> T mm_load(uint32_t address) const {
        if (!is_mmio(address)) return load<T>(address);
        if constexpr (sizeof(T) == 8) {
            if (uint64_t(address) + 8 > mmio_end) throw Fault(FaultCode::range, address, 8);
            return (uint64_t(mm_load<uint32_t>(address)) << 32) |
                   mm_load<uint32_t>(address + 4);
        } else {
            uint64_t value = 0;
            if (uint64_t(address) + sizeof(T) > mmio_end ||
                !mmio_.read || !mmio_.read(mmio_.userdata, address, sizeof(T), value))
                throw Fault(FaultCode::mmio, address, sizeof(T));
            return static_cast<T>(value);
        }
    }
    template<class T> void mm_store(uint32_t address, T value) {
        if (!is_mmio(address)) { store<T>(address, value); return; }
        if constexpr (sizeof(T) == 8) {
            if (uint64_t(address) + 8 > mmio_end) throw Fault(FaultCode::range, address, 8);
            mm_store<uint32_t>(address, uint32_t(value >> 32));
            mm_store<uint32_t>(address + 4, uint32_t(value));
        } else {
            if (uint64_t(address) + sizeof(T) > mmio_end ||
                !mmio_.write || !mmio_.write(mmio_.userdata, address, sizeof(T), value))
                throw Fault(FaultCode::mmio, address, sizeof(T));
        }
    }

    static bool is_mmio(uint32_t a) noexcept { return a >= mmio_begin && a < mmio_end; }

private:
    static constexpr size_t slice_size=65536,segment_size=8*1024*1024;
    static constexpr uint32_t no_slot=UINT32_MAX;
    struct Backing {
        uint8_t* data=nullptr;
        size_t bytes=0;
        int32_t native_uid=-1;
        std::array<uint8_t,segment_size/slice_size> occupied{};
        uint32_t slots=0,live=0,first=no_slot;
        ~Backing();
        uint32_t claim() noexcept;
        void release(uint32_t slot) noexcept;
    };
    struct Block {
        uint8_t* data=nullptr;
        size_t bytes=0,refs=0;
        std::shared_ptr<Backing> storage;
        uint32_t slot=no_slot;
        ~Block();
        bool leader() const noexcept {return slot==no_slot||slot==storage->first;}
    };
    static std::shared_ptr<Backing> allocate_backing(size_t bytes,bool pooled,bool native_only=false);
    void publish_block(uint32_t address,std::unique_ptr<Block> block,bool writable);
    struct Page {
        // Page bases are always page aligned. Use bit 0 for write permission
        // rather than a third ARM word, including deferred (null) backing.
        // This makes the hot table entry an 8-byte pair on ARMv7.
        uintptr_t tagged = 0;
        Block* block = nullptr;
        Page()=default;
        Page(uint8_t* data,Block* owner,bool writable) noexcept
            :tagged(reinterpret_cast<uintptr_t>(data)|uintptr_t(writable)),block(owner){}
        uint8_t* data()const noexcept{return reinterpret_cast<uint8_t*>(tagged&~uintptr_t(1));}
        bool writable()const noexcept{return bool(tagged&1u);}
        void set_data(uint8_t* data)noexcept{tagged=reinterpret_cast<uintptr_t>(data)|(tagged&1u);}
        void set_writable(bool value)noexcept{tagged=(tagged&~uintptr_t(1))|uintptr_t(value);}
    };
    static_assert(sizeof(Page)==2*sizeof(void*), "compact page ABI");
    // Dense tagged translation plane: one indexed load, no directory chase.
    // The sparse ownership tables remain authoritative for mapping transactions.
    // Only the mapping owner writes either plane; deferred aliases update both.
    static constexpr size_t flat_page_count = size_t(1) << 20;
    std::unique_ptr<uintptr_t[]> flat_tags_;
    using Table = std::array<Page, 1024>;
    std::array<std::unique_ptr<Table>, 1024> tables_{};
    std::vector<std::unique_ptr<Block>> blocks_;
    size_t budget_;
    size_t committed_ = 0;
    size_t mapped_ = 0;
    Mmio mmio_{};

    static bool page_range(uint32_t address, size_t size) noexcept;
    static bool valid_range(uint32_t address, size_t size) noexcept;
    const Page* page(uint32_t a) const noexcept {
        auto& table = tables_[a >> 22];
        return table ? &(*table)[(a >> 12) & 1023] : nullptr;
    }
    Page* page(uint32_t a) noexcept {
        return const_cast<Page*>(static_cast<const GuestMemory&>(*this).page(a));
    }
    void prepare_tables(uint32_t address, size_t size);
    void publish_tag(uint32_t address) noexcept { flat_tags_[address >> 12] = page(address)->tagged; }
    bool vacant(uint32_t address, size_t size) const;
    bool present(uint32_t address, size_t size) const;
    const Page& checked(uint32_t address, Access access) const;
    uint8_t* deferred_destination(uint32_t physical,size_t bytes)const;
    enum class DeferredReason {read,write,mapping};
    void materialize_deferred(uint32_t address,DeferredReason reason)const;
    void publish_deferred_pages(uint32_t physical,size_t bytes,uint8_t* data)noexcept;

    void validate(uint32_t address, size_t size, Access access) const;
    uint8_t* fast_page(uint32_t a, size_t n, Access access) const noexcept {
        if ((a & (page_size - 1)) > page_size - n) return nullptr;
        const auto entry=flat_tags_[a >> 12];
        if(entry<=1u||(access==Access::write&&!(entry&1u)))return nullptr;
        // The offset and permission bit never overlap the page base.
        return reinterpret_cast<uint8_t*>((entry&~uintptr_t(1))+(a&(page_size-1)));
    }
    const uint8_t* contiguous(uint32_t address, size_t size, size_t alignment, Access access) const;

    template<class T> static T endian(T x) noexcept {
        // All supported hosts (Vita ARMv7 and development x64) are little-endian.
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        return x;
#else
        if constexpr (sizeof(T) == 2) return __builtin_bswap16(x);
        if constexpr (sizeof(T) == 4) return __builtin_bswap32(x);
        if constexpr (sizeof(T) == 8) return __builtin_bswap64(x);
        return x;
#endif
    }
};

} // namespace vita_recomp
