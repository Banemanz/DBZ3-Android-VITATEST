# M57 — compiled material dispatch, native D3D reservations, scene-feedback edges

## Why this pass

M55 is the last supplied title trace; M56 and M57 have not been tested
on the user's Vita3K installation or a physical Vita. M55 frame 1680:
5,817 native draws, 0 CPU draws, 1,374 dependent graph draws, 5,877 context
finishes, 3,066 CPU generation copies (2,219,212,800 bytes), 1,680 physical
color restores, 1,375 derived views, zero guest resolve byte observers.
The high-level SDK trace also counted 21,214 ring allocation and 19,543
inline allocation entries (nested counts, not additive). Neither slow
frame rate nor audio underruns have yet been diagnosed on physical Vita.
This pass deliberately targets repeated CPU work and CPU/GPU serialization
rather than further tuning software rasterization.

## Pinned references and translation decisions

- [Grarak/mh3-wii](https://github.com/Grarak/mh3-wii), revision
  93f167caadb46a7bd83351d65068b43ca0949f6e, specifically
  docs/optimizations/rendering/compiled-dispatch-materials.md,
  scene-feedback.md, gx-replacement.md, and
  docs/optimizations/threading/render-thread.md. The reusable principles
  are compile static state once, bind live values and revisions, native
  GPU scene feedback and retirement, not copying GX or game functionality.
  The Xbox SDK and Xenos state are different; do not directly transplant
  Wii entry points, TEV equations, EFB addresses or game data.
- [ReXGlue](https://github.com/rexglue/rexglue-sdk) and the owner's Android
  fork: preserve the checked PPC ABI and original D3D/PM4 fallback.
- M56's pinned Vita3K and VitaSDK references are still authoritative for
  GXM sync/visibility and memory layout. A scene submission without an
  immediate CPU fence is an experimentally certified optimization, not a
  blanket synchronization guarantee.

## Code and invariants

1. **Compiled materials**: `vita/include/vita_recomp/native_graph.hpp`,
   `vita/src/native_graph.cpp`, `vita/src/gxm_renderer.cpp`.
   Bounded 32-entry MRU material template cache before dynamic fragment
   specialization and GXP emission. Exact bit patterns of guest shader
   uniforms, selected vertices/indices, viewport/scissor, dimensions,
   sampler descriptors and texture-equivalence classes select an immutable
   program. Template contains no texture owner references: current
   immutable generations are rebound from the input slots on dispatch.
   Depth, mask, alpha, blend, coverage and invalid/large geometry gates
   remain strict. Graphs that perform even one uniform texture read
   cannot be cached by this scheme. Patched program parity, tolerance and
   periodic validation remain unchanged. Cache uses complete uniform and
   vertex snapshots deliberately; later compact reachable-constant keys
   or dynamic constant relocations require a separate equivalence proof.
   Log: GPU MATERIAL CACHE hits/misses/stores/evictions/bypass.
2. **Native D3D allocator**: `vita/include/vita_recomp/d3d_ring.hpp`,
   `vita/src/local_aot.cpp`. Existing verified owner-image hook roles 8/9
   are replaced only for aligned, non-wrapping inline-data reservations
   with nonzero frontier, no active kickoff, available consumer epoch,
   and (for inline wrapper) normal device and usage under high-water
   limit. All writable destinations checked before publication. Original
   SDK handles wrap, command-ring mode, wait/recovery, overflow, alternate
   device, initial frontier and any fault. Disabled inline mode returns
   zero exactly. Preserve caller-visible ABI result, no guest stack or
   imported helper calls on success. D3D HOOK ring/inline now native/total.
   Inline success avoids entering the nested ring hook, so denominators
   must not be summed as independent work.
3. **Dependent native scene queue**: `vita/src/gxm_renderer.cpp`.
   Immutable captured GPU generations may be consumed by a distinct
   native graph target while their producer is in flight, if the
   dependent edge passes a real GXM probe. Separately test fixed and graph
   producers, point and linear, independent/dependent consumer programs,
   direct and three separately certified native-swizzle views. For each
   eligible edge, compare two *diverse* serial producer/consumer outputs
   against queued outputs, require actual multiple outstanding scenes
   and no CPU materialization. Device/emulator gates fail closed. Flights
   retain the producer target, input and native backing leases until
   retirement; stream storage distinct. Fixed consumers, mixed filters,
   same physical render target, unknown dependencies, validation,
   new/primed slot transitions and resource eviction may still fence.
   No assumptions that cross-scene caches are always coherent.
   GPU FEEDBACK PROBE profile/edge/pass, GPU FEEDBACK QUEUE graph/fixed
   masks and edges; profiles 0-3 = independent point, independent
   linear, dependent point, dependent linear; fixed producer +4 in
   probe output. Mask bit 0 direct; bits 1-3 view swizzles 60a/a88/a0a.
   Boot-probe edges are included in counters; compare frame-window deltas.

## Verified locally

Linux x86-64: 740/740 loader, 291/291 runtime, 1,526 deferred
resolve/EDRAM, 35 native replay/blocker checks, 512 independent + 512
dependent machine comparisons and 1,024 SIMD/scalar pixels. 40,000
randomized D3D transactions; 7,349 eligible reservations per mode,
exact frontier/accounting and boundary rejection. Nine-query compiler
fixture 200 uncached calls 5,217 us, cached 161 us (~32.4x isolated
compiler-side gain on this host, NOT title or Vita FPS). ARMv7 exact and
Preview4 GXM/private AOT packages built with the pinned SDK and 97 linked
objects, zip verified; no emulator/title execution here.

- Exact VPK SHA-256: 9ca42467867b86bd10b1762aceb44fc749351437c64195327219401dcdae8941
- Preview4 VPK SHA-256: 5911e477ff6431958aa9273601f7804d04373a4e79030ab4dc12b6421f171f9e

AOT, private title executable, generated code, object files and VPKs
remain private; only portable source/tests/docs in upstream PR.

## Next architecture work

Inspect M56/M57 traces for actual mask hits, CPU projection and generation
copies, GXM waits per frame, material miss reasons and ring fast/total
counts before adding speculative fast paths. A 32x compile-only gain
does not imply 32x frame-rate gain. Largest remaining Wii-inspired work:
move vertex shader skinning and model transform to native GXM for proven
shader families, use compact prepared geometry and texture-free typed
draw records, high-level D3D state generation tracking, true scene
scheduling across physical target ownership with certified hazards.
Consider discovering title-specific model dispatch sites from *owner*
symbols/call graphs for semantics-preserving native implementation.
Do not skip or fake rendering or alter game assets. The M56 standalone
Vita benchmark is still the hardware-measurement basis; Linux results
are correctness and CPU microbenchmarks, not hardware performance.
