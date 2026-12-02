#pragma once
#include "guest_memory.hpp"
#include "kernel_memory.hpp"
#include <array>
#include <bitset>
#include <memory>
#include <functional>
#include <vector>

namespace vita_recomp {
// Bounded transport for publicly documented PM4 packet framing and simple
// register/fence operations, shader uploads and validated draw dispatch.
class GpuRing {
public:
    enum class State {idle,incomplete,blocked,budget,unsupported};
    struct Progress {State state;uint32_t words,header;};
    using Shader=std::shared_ptr<const std::vector<uint32_t>>;
    struct DrawPacket {
        uint32_t primitive=0,source=0,count=0,index_bytes=0,address=0,dma_words=0,endian=0,initiator=0;
    };
    // A successful callback must have actually accepted the draw. It may
    // enqueue it; completion status must then remain false until retired.
    struct DrawSink {
        virtual ~DrawSink()=default;
        virtual bool draw(const GpuRing&,const DrawPacket&)=0;
        virtual bool complete()const noexcept=0;
        virtual const char* failure_detail()const noexcept{return "";}
        // Default asynchronous sink still blocks; an executing backend may
        // submit and retire pending work synchronously before acknowledging.
        virtual bool synchronize(){return complete();}
        // A successful swap must have actually presented the guest frontbuffer.
        virtual bool present(const GpuRing&,uint32_t,uint32_t,uint32_t){return false;}
        // Address-free VGT_EVENT_INITIATOR has no memory result. A sink
        // that owns immutable draw packets may hold them in order across
        // this event. Default sinks retain the conservative real fence.
        virtual bool address_free_event(uint32_t){return synchronize();}
        // Present may observe only its immutable source. Other sinks preserve the full fence.
        virtual bool prepare_present(){return synchronize();}
        // Cache invalidation on an immutable snapshot backend is logical
        // ordering, not a completion memory event. Default is conservative.
        virtual bool coherence_event(){return synchronize();}
    };
    void set_draw_sink(DrawSink* sink)noexcept{sink_=sink;}
    // Enqueue an ordered guest IRQ; never call into generated code under
    // the scheduler's pump lock. False means the consumer is backpressured.
    void set_interrupt_sink(std::function<bool(uint32_t)> sink){irq_=std::move(sink);}
    const std::vector<uint32_t>& micro_engine_config()const noexcept{return me_init_;}
    Shader shader(unsigned stage)const{return stage<2?shaders_[stage]:Shader{};}
    const uint8_t* physical_read(uint32_t address,uint32_t bytes)const;
    // Guarded write span: rejects overlap with command and writeback memory.
    uint8_t* physical_write(uint32_t address,uint32_t bytes)const;
    bool can_defer_physical_write(uint32_t address,uint32_t bytes)const;
    bool defer_physical_write(uint32_t address,uint32_t bytes,uint64_t key,
                              std::shared_ptr<const void> payload,GuestMemory::DeferredWriter writer)const;
    std::shared_ptr<const void> deferred_physical(uint32_t address,uint32_t bytes,uint64_t key)const{
        return memory_.deferred_physical(address,bytes,key);
    }
    GuestMemory::DeferredView deferred_physical_view(uint32_t address,uint32_t bytes,uint64_t key,uint64_t mask)const{
        return memory_.deferred_physical_view(address,bytes,key,mask);
    }
    bool physical_readable(uint32_t p,uint32_t bytes)const{
        return bytes&&p<0x20000000u&&uint64_t(p)+bytes<=0x20000000u&&
            physical_.physical_address(0xa0000000u+p)==p&&memory_.mapped_readable(0xa0000000u+p,bytes);
    }
    GuestMemory::DeferredStats deferred_stats()const{return memory_.deferred_stats();}
    void flush_deferred_physical()const{memory_.flush_deferred_physical();}

    std::vector<uint32_t> indices(const DrawPacket&)const;
    static constexpr uint32_t mmio_base=0x7fc80000,reg_base=0x1c0,reg_control=0x1c1,
        reg_readback=0x1c3,reg_read=0x1c4,reg_write=0x1c5;
    explicit GpuRing(GuestMemory& m,PhysicalArena& p):memory_(m),physical_(p){}
    ~GpuRing(){if(installed_)memory_.set_mmio({});}
    struct Scaler {
        uint32_t source_xy=0,source_wh=0,output_xy=0,output_wh=0,front_wh=0;
        bool active()const noexcept{return front_wh!=0;}
    };
    static constexpr uint32_t scaler_signature=0x5343414c; // local ordered SCAL command
    static bool valid_scaler(const Scaler&)noexcept;
    const Scaler& scaler()const noexcept{return scaler_;}
    static constexpr uint32_t swap_signature=0x53574150; // "SWAP", ReXGlue/Xenia PM4 extension.
    // Translate the D3D frontbuffer fetch base from a CPU alias into GPU
    // physical space and build exactly the 64 reserved PM4 words.
    std::array<uint32_t,64> swap_commands(std::array<uint32_t,6> fetch,uint32_t guest_base,
                                         uint32_t format,uint32_t colorspace,uint32_t w,uint32_t h)const;
    bool has_sink()const noexcept{return sink_!=nullptr;}
    uint64_t presented_frames()const noexcept{return presented_frames_;}
    // Optional monotonic microsecond clock for asynchronous hardware
    // display timing. A deterministic clock can be injected by host tests.
    void set_display_clock(std::function<uint64_t()> clock);
    void set_vblank(bool active)noexcept{if(active&&!vblank_&&!display_clock_)++vblank_counter_;vblank_=active;}
    struct WaitStatus {uint32_t header=0,address=0,value=0,reference=0,mask=0,info=0; State state=State::idle;};
    WaitStatus wait_status()const noexcept{return wait_status_;}
    void shutdown();
    void initialize(uint32_t physical,uint32_t size_log2);
    void enable_writeback(uint32_t physical,uint32_t block_log2);
    void submit(uint32_t wptr);
    Progress pump(uint32_t budget=32768);
    std::string pending_packet()const;
    bool active()const noexcept{return bool(regs_);}
    bool pending()const noexcept{return active()&&(read_!=write_||!indirect_.empty());}
    uint32_t read_pointer()const noexcept{return read_;}
    uint32_t write_pointer()const noexcept{return write_;}
    bool read_register(uint32_t index,uint32_t& value)const;
    // Bulk snapshot of the zero-initialized shader register banks only.
    // Missing words are zero; no MMIO side effects or special registers.
    void copy_shader_registers(uint32_t index,uint32_t count,void* dst)const;
    bool write_register(uint32_t index,uint32_t value);
    void install_mmio();
    bool mmio_read(uint32_t a,unsigned n,uint64_t& v){return mm_read(this,a,n,v);}
    bool mmio_write(uint32_t a,unsigned n,uint64_t v){return mm_write(this,a,n,v);}
private:
    static constexpr uint32_t register_count=0x8000;
    struct Registers {
        std::array<uint32_t,register_count> value{};
        std::bitset<register_count> valid{};
        // Bounded upload staging. Immutable shader objects are allocated
        // only on an actual new byte sequence, not every IM_LOAD packet.
        std::array<uint32_t,4096> shader_scratch{};
    };
    struct Stream {uint32_t address,words,cursor;};
    GuestMemory& memory_;PhysicalArena& physical_;
    std::unique_ptr<Registers> regs_;
    std::vector<Stream> indirect_;
    std::vector<uint32_t> me_init_;
    std::array<Shader,2> shaders_{};
    std::array<std::vector<Shader>,2> shader_cache_{};
    DrawSink* sink_=nullptr;
    std::function<bool(uint32_t)> irq_;
    uint32_t address_=0,capacity_=0,read_=0,write_=0,writeback_=0,frequency_=0,since_writeback_=0;
    bool installed_=false,vblank_=false,draw_failed_=false;
    const char* draw_error_=nullptr;
    uint64_t presented_frames_=0;
    uint32_t vblank_counter_=0;
    bool timed_vblank_=false;
    uint64_t display_epoch_=0;
    std::function<uint64_t()> display_clock_;
    void refresh_display_clock();
    WaitStatus wait_status_{};
    Scaler scaler_{};
    // Xenos CP bin predicate state. It spans nested indirect buffers.
    uint64_t bin_mask_=0xffffffffull,bin_select_=0xffffffffull;
    uint32_t mapped(uint32_t p,uint32_t bytes,bool writable,uint32_t alignment=4)const;
    uint32_t available()const;
    uint32_t word(uint32_t offset)const;
    void advance(uint32_t words);
    void store_register(uint32_t index,uint32_t value);
    // CP/MMIO see the zero-initialized register file. Renderer reads still
    // distinguish explicitly defined state from reset-only values.
    bool read_cp_register(uint32_t index,uint32_t& value)const;
    // Validate all side effects in a register packet before publishing any.
    template<typename Index,typename Value> State register_writes(uint32_t count,Index index,Value value);
    State cohere();
    void writeback(bool force);
    static bool valid_shadow(uint32_t i);
    bool register_range(uint32_t offset,uint32_t count,bool typed,uint32_t& first)const;
    bool safe_write(uint32_t address,uint32_t bytes)const;
    bool accept_draw(uint32_t op,uint32_t count);
    static bool mm_read(void*,uint32_t,unsigned,uint64_t&);
    static bool mm_write(void*,uint32_t,unsigned,uint64_t);
};
}
