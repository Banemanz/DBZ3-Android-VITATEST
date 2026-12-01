# M54 — immutable native EDRAM color archives

## Why this pass

Continue from M53 without requiring a new owner emulator run. Last measured
M52 log at frame 90 had 149 color handoffs (zero software draws) and an
internal 507 ms wall interval; the owner still reported sub-1 FPS. The
previous graphics ownership boundary had avoided some fetch/resolve copies
but `GxmBackend::Impl::retire` invariably called `sync_color`, copying the
whole native image to mutable CPU color and expanding it to EDRAM words
before the next logical binding. The physical archive must preserve old
words, but it does not require eagerly materializing every color generation.

## Implementation

* `EdramBacking::publish_color` retains at most four complete physical
  color-plane projections and no more than 8 MiB of logical pixel payload.
  Identity is color base, pitch, width, height and MSAA sample layout,
  deliberately independent of depth base. A same-layout overwrite replaces
  an unobserved resource without copying it. Complete covered tiles release
  superseded dense/solid storage; partial tile and pitch padding stays intact.
* `prepare_color` returns the immutable image on exact-layout rebind.
  A different physical layout, color-to-depth alias or partial physical
  overwrite materializes the intersecting generation first. The original
  physical tile representation is retained, including the depth half-swap.
  Materialization processes contiguous rows per 80x16 tile, expanding
  2x/4x sample lanes as required; allocation failure keeps the immutable
  projection authoritative. Ordinary dense read/write loops bypass repeated
  projection searches once their ranges have been resolved.
* `ReferenceTargetRenderer::Entry::color_seed` retains an exact restored
  color generation. Capture/resolve can return the same shared texture
  without CPU observation, depth-only draws/clears do not consume it,
  partial CPU color writes materialize it, and proven full draws can replace
  the placeholder. The mutable reference color array is still allocated
  for reference metadata and fallback invariants, but a reusable placeholder
  need not be cleared just to restore a deferred source.
* `GxmBackend::Impl::retire` archives native color using M53's immutable
  capture, without calling the old eager shadow handoff where eligible.
  Single-sample surfaces are eligible; MSAA requires a full physical-lane
  write-mask proof (including pending metadata). Ineligible surfaces use the
  previous exact path. Depth/stencil archive remains separate and exact.
* A logical GXM target discard no longer unconditionally calls a global GPU
  finish. With one outstanding scene, up to four logically discarded
  renderer targets are parked in a fixed ownership array. Their targets,
  sync objects and allocations survive until actual context retirement.
  Unrelated CPU reads of already retired certified direct-color generations
  need not wait for a newer producer. Actual producer reads, transfers,
  stream reuse, new scene submission and explicit PM4 waits keep their
  actual GXM fence. No unbounded in-flight scenes or unsafely reused storage.

## Timing and tests

Linux fixture, 40 iterations with a 640x480 nonuniform image and alternating
depth bindings over the same physical color layout:
- eager CPU adoption/archive/rebind 166,589 us;
- native-projection archive/rebind 8,521 us;
- 39 supersessions, 49,152,000 logical pixel bytes not copied during archival,
  zero CPU materializations during the 40 iterations;
- final explicit CPU snapshot materializes once and exactly matches eager.

This is a synthetic subsystem comparison (~19.5x for this particular host
fixture), not an emulator or Vita frame-rate measurement. Existing M52
deferred projection and complete old-device test suites remain applicable.
The deferred/physical fixture now passes 686 checks, including all 1x/2x/4x
sample lanes, padding, masked physical writes, depth aliases, eviction,
failed materializer retry, partial CPU updates and depth-only rebinding.

## Synchronization reference and remaining work

Pinned Vita3K `renderer/src/sync.cpp` global finish waits for its mapped VK
request queue, and `modules/SceGxm/SceGxm.cpp` exposes fragment notification
and end-scene behavior. However, `renderer/src/scene.cpp` can signal
notifications early when surface synchronization is disabled; mapped Vulkan
`renderer/src/vulkan/context.cpp` has different fence/notification behavior.
Do not treat notifications alone as universally certified CPU-visible
completion. M54 intentionally keeps the one-scene global retirement for
resource reuse, while avoiding unnecessary waits on logical archive and
unrelated read. Next major step: bounded independent stream/cache leases
and producer/consumer dependency barriers, with device certification before
using finer native notification retirement; then direct GPU scanout/scaling.

New diagnostics: `GPU EDRAM PROJECTIONS` counts hits, materializations,
replacements and resident bytes; `GPU SCENE OWNERSHIP` counts full waits,
parked logical discards, unrelated discards and scoped reads. The prior
`GPU HYBRID color_handoffs` should expose actual remaining CPU transitions.
No new emulator results available; no request for owner testing until ready.
