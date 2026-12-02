# M49 — persistent native render targets and compressed physical EDRAM

## M48 owner evidence

M48 through frame 480: device readback contract passed both two-generation
direct and explicit-transfer comparisons (all sampled pixels exact).
Direct pooled texture probe also passed both generations. 249 direct
bindings and 165090304 cumulative avoided upload bytes by frame 480.
43 of 46 real graph submissions rendered natively, including dependent
sampling; 3 reduced preview fallback draws. Important qualification:
real graph oracle samples were uniformly black and did not certify the
shader for diverse input (existing graph policy retains per-frame parity
until a diverse draw passes). Failures changed from the M47 CPU sentinel
to transparent zero, expected opaque black. Do not confuse a matching
black oracle with correct title rendering.

933 color slots primed by frame 480, despite only one live EDRAM target
at the logging interval. 974 color handoffs, 914 fast clears, 483
uniform metadata proofs and 345 metadata replays. M48 introduced a
large per-allocation priming scene cost because GXM resources were
destroyed at every guest EDRAM alias retirement. This is precisely the
wrong lifetime for a native backend.

Loading frame 180–420 internal wall ~101–122 ms, nested resolve
23–32 ms and submit 20–28 ms. Frame 480 wall 235536 us, submit 146220 us.
Internal timings are not actual Vita3K FPS. Free CDRAM at frame 480
59244544 bytes and free USER 25833472 bytes; heap 13580392 bytes.
Pool ~24.9MB used, 26.1MB peak, no fallback; 3953 allocations.
Sparse scanout at frames 180–480 black in both parity classes.
Tiny visible icons may not be hit by the sparse grid. No new title
allocation failure evidenced in this excerpt.

## Implemented architecture

1. **Separate logical Xbox EDRAM target identity from physical GXM
   geometry and allocation lifetime.** Renderer retires fully fenced
   targets into a bounded pool (2 entries, <=12 MiB charge), reuses
   matching width and height with new logical TargetSpec, invalidates
   color ownership and correctly resets depth when cold. Preserve
   sampled immutable aliases with shared Block ownership and COW slot
   selection. Do not reuse pinned slots. Small boot probes remain
   independent; optional pressure trimming releases idle targets.
   Reallocation resets per-slot certification. Log actual allocations,
   reuse count, idle bytes. The target pool retains GPU mappings and
   synchronization registrations across logical alias retirement.
2. **A certified pure uniform depth/stencil operation is not a GPU
   color scene.** try_uniform_depth_only requires no color writes or
   programmable fragment, exact full-rectangle metadata proof with
   precise bit mask, independent physical sample coverage, and no
   unresolved prior journal unless the new packet fully replaces it.
   CPU canonical depth plane is the authoritative small constant.
   Invalidate only native depth, retain CPU/GPU color validity; next
   actual depth-testing draw seeds GXM from a proven constant or uses
   existing exact fallback. This avoids a restore quad, render target
   creation, priming, readback, and metadata replay for color-free
   clears. Partial/nonuniform depth remains ordinary raster/metadata.
3. **Compressed canonical physical EDRAM.** Fixed directory of 2048
   tile descriptors, one word + solid/valid state for uniform physical
   tiles. Dense 1280-word + bitset storage materializes only on mixed
   or partial modifications. Full overwrite recompresses immediately.
   Full masked tile merge uses exact previous value/initial default,
   dense tiles preserve all unwritten bits and validity. Uniform plane
   proof checks every tile covering physical extent including padding;
   if any mixed tile, conservative ordinary sample-zero restore. Mask
   proof is independent from uniform value and physical lane agreement.
   Uniform mask runs preserve unknown/untouched components and depth
   half-swizzle. Do not conflate unallocated tile with a stored value:
   initial defaults depend on color vs depth interpretation. Existing
   guest-visible EDRAM alias and resolve semantics preserved.
   One spare CPU shadow surface reuses backing arrays on same-sized
   rebinds, released under pressure. Known duplicate clears skip
   redundant mask/fill scans. Full backed resolve clears use direct
   plane API rather than reconstructing a draw/frame and lowering it.
4. **Fix dangerous CPU/GPU color ownership transition.** M48 seed_color
   wrote CPU color directly into a GXM render-surface allocation and
   subsequently sampled it as GPU texture. Vita3K's mapped-surface
   dirty/protection/alias caches can interpret that address as an old
   GPU-authored surface. M49 removes that path: CPU restore is an
   immutable sampled texture through normal certified pool/upload
   cache, with nearest/clamp restore. Its descriptor is prepared with
   actual draw textures so it cannot be evicted during the scene.
   Full-overwrite draws need no restore. A prior native generation
   uses the existing pinned GPU alias only when valid.
5. **Actual size visibility gate.** M48's 32x32 boot oracle did not
   certify real-size allocations. After normal priming, new real-size
   (>=64 in both axes) physical slots render a second distinct known
   color; verify 16 interior pixels. If direct fails, try explicit
   staging transfer and choose per-slot transfer when it passes.
   If both fail, refuse the candidate and use CPU reference fallback
   for the relevant hybrid draw/preview or existing graph fallback;
   do not publish the invalid slot. Only while M48 boot device
   contract is certified; if that fails retain legacy policy. On
   certified idle target reuse, do not repeat these warm-up scenes.
   The gate cannot prove all later shader output, and does not
   guarantee black screens are fixed.
6. **Source provenance log** GPU RESOLVE SOURCE: guest physical plane,
   dimensions, sample count/selection, depth/color, clear bits,
   destination base, rect, center and 96 sparse samples. Compare
   with GPU SCANOUT SOURCE to identify if missing color first appears
   at a native capture, EDRAM resolve, guest texture fetch or display.
   No raw asset/shader data in PR.

## Relevant pinned primary sources

Read M48_READBACK_AND_EDRAM_PLANES.md for Vita3K's protection callback,
late check_for_surface vs ordinary stop_recording mapped-buffer copy
and pinned source paths. M49 avoids CPU writes into native render-target
storage altogether instead of relying on emulator-specific behavior.
Renderer/GXM APIs are from local VitaSDK gxm.h. ReXGlue pin
f5337cdc947ff6d4c4196737e2c807a48f2a1fc2 has a separate render target
cache, texture cache, and physical memory view; apply lifetime and
alias invariants rather than importing Vulkan/D3D12.

Android Renut integration is the next major seam. Review
docs/renut/HOOKMAP_BUDOKAI.md, tools/renut/budokai_hook_map.py,
app/src/main/cpp/renut/renut_glue.cpp (guarded DrawIndexedVertices,
Swap hooks), patches/renut and cmake/renut.cmake. The current guarded
hook map includes Set/Draw/Resolve, shader registration, resource
destruction with distinct executable variants. Do not blindly use
addresses or skip guest synchronization. Native vertex/fragment
compiler and resource state must be independent of device variant.
Target-specific workload reduction is the long-term route away from
guest D3D PM4 processing and repeated CPU vertex preparation.
See VITA_ARCHITECTURE_INDEX.md for the external source map.

## Verification

- Linux loader/rendering: 727/727, including nine new tests for
  compressed uniform tile proofs, masked COW, recompression, default
  and edge validity, GPU-free depth operation and exact MSAA rebind.
- Runtime: 291/291. Native graph 1024 cases; wide fallback 1024 cases.
- ARMv7 Cortex-A9 NEON exact and private Preview4 packages. Existing
  AOT object corpus maintained privately; source-only PR.
- Same Linux M48 vs M49 benchmark, vita/tests/bench_uniform_depth.cpp:
  24 full uniform tile archive + rebind + resolve: 339875 us vs 15124 us
  (~22.5x), identical cumulative checksum=197568512176. Other two
  stable plane workloads preserve identical checksums as well. Host
  measurements during build concurrency vary. No title FPS claim.

## Next owner test

Preview4 first, exact as quality baseline. Check:
GPU COLOR SLOT, GPU TARGET RESIDENCY, GPU UNIFORM DEPTH (elided_scenes,
solid_tiles, dense_tiles, archive_bytes), GPU READBACK (slot_failures,
slot_transfer, primed_slots), GPU RESOLVE SOURCE, GPU SCANOUT SOURCE,
GPU FRAME, GPU GRAPH PARITY. Expect dramatically fewer primes relative
to logical rebinds and lower color handoffs when uniform depth-only
proof fires. If the new real-size slot proof fails, inspect actual
mapping mode; if parity passes but stable black source persists, trace
producer/resolve/fetch ordering and shader input provenance. Do not
treat sparse black as proof every pixel is black or a fully uniform
expected oracle as proof a graph shader is correct for nonuniform
content. Keep private binaries out of the source PR.
