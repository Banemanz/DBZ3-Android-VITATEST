#pragma once
#include "disc_io.hpp"
#include "guest_memory.hpp"
#include "bridge.hpp"

namespace vita_recomp {
struct LoadedImage {
    uint32_t base=0, size=0, entry=0;
};
// Input is a caller-supplied decoded, *memory-layout* PE32 (RVA offsets),
// not a disk-layout PE, XEX decoder, or executable ARM binary. Validate
// architecture, image extent, section permissions and entrypoint first.
LoadedImage load_mapped_pe(const ReadOnlyDisc& image, GuestMemory& guest);
struct GuestStack { uint32_t base, size, sp; };
GuestStack allocate_guest_stack(GuestMemory& guest,uint32_t base,uint32_t bytes);

// First-thread bootstrap for standalone/generated test cores. A real kernel
// must set TLS, imports, exception frames and thread metadata before launch.
template<class Context>
void call_entry(Execution<Context>& exec, const LoadedImage& image,
                const GuestStack& stack, Context& ctx) {
    if(!exec.lookup(image.entry)) throw Fault(FaultCode::bad_function,image.entry,0);
    ctx.r1.u64=stack.sp;
    exec.call(image.entry,ctx);
}
}
