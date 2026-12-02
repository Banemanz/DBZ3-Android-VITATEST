# M47 — bounded render storage, GPU residency, and scanout isolation

## Trace evidence and direction

Owner supplied two traces. Identify by contents, not filenames: the extended
trace has no GPU READBACK telemetry (M45); the shorter trace through 526
frames has M46 explicit-transfer telemetry.

- M45 reaches frame 2272 and stops with std::bad_alloc in draw/resolve.
  At 2250: 1046067 us wall, 554723 us draw prep, 287596 us submission,
  5619 us resolve, 34145 us scanout; 12658 cumulative texture decodes.
  At 2220: 11905 decodes, so ~25 per frame. Peak guest backing ~264.5 MB.
- The general C++ heap is 80 MiB, 535 consecutive pressure events at
  frames 1737–2271. The old policy dropped ALL optional texture and
  shader tables every event, even hot immutable data. At 2272 heap used
  60640448, arena 79765504, free chunks 19125056 but top only 5704,
  USER free 25112576, CDRAM free 93061120. Total free chunks do not
  imply a large contiguous usable heap allocation. Prior 2270 CDRAM
  free was 87818240 (83.75 MiB).
- M46: explicit transfer starts after first sentinel mismatch but first
  recovery itself failed; subsequent point/linear nine-read synthetic
  probes pass. Real title shader passes all 49 samples at least once.
  Other parity attempts still have 49/49 CPU sentinel. By frame 510:
  293881 us wall, 115693 draw prep, 36607 submit, 8938 resolve, 43383
  scanout, 64022 waits; 42 native graph draws, no CPU draws, 70
  reduced preview draws. Loading (180–450) has ~95–120ms internal
  wall intervals and 33–39ms resolve. Emulator FPS is separately timed.
- Owner reports black on alternating frames. The existing 30-frame
  log interval cannot distinguish odd/even source blackness.

## Implemented resource architecture

1. `render_storage.hpp` / `render_core.cpp`: typed vectors for
   large RGBA payloads and exact guest-byte cache snapshots. Allocate
   >=64KiB requests from one 32MiB max CDRAM memblock; shrink to
   24/16/8MiB if needed, preserving 24MiB free at provisioning.
   4KiB-separated allocations, bounded 1024-span metadata, sorted
   coalescing, mutex, normal heap fallback. Same allocator on the Linux
   test machine with a simulated 32MiB slab. Process-lifetime memory
   preserves vector lifetimes across GXM context reinit. No guest
   backing budget increase. All normal vector semantics retained;
   move payload ownership instead of creating an intermediate
   standard-allocator vector in decoding/capture.
2. `xenos_draw.cpp`: separately budgeted 20MiB texture cache when
   pool >=24MiB (else 12MiB), max 32 entries, pre-evict cold generations
   on miss before allocating replacements. Pressure scavenges heap
   residents >=64KiB, not pooled data or bounded shader translations.
   If a decode truly fails before any draw consumes it, drop optional
   texture cache and retry once. In-flight draws continue owning
   snapshots. Exact raw guest comparisons remain; no hash collision or
   untracked AOT write assumptions. Real native retained/expired
   resources still follow original bounded GPU upload cache.
3. `gxm_renderer.cpp`: map dedicated CDRAM arena once for GPU reads.
   Directly bind compatible immutable RGBA textures whose width equals
   GXM linear pitch, with the decoded allocation itself as texture data.
   Hold strong shared owners until the submitted scene's GPU fence.
   Native target aliases keep priority. Two nonuniform 128x128 device probes must first pass exact sampled parity on successive generations. Mapping or probe failure disables direct binds. Falls back to existing padded
   upload path if alignment/format/pool mapping fails. No direct mapping
   of ordinary heap or D24 texture words. This eliminates the second
   physical image allocation and upload per compatible texture.
   CPU access to CDRAM can be slower than cached USER RAM; benchmark
   separately in emulator and on hardware. If direct mapping fails,
   exact upload remains available, and pool occupancy is reported.
4. Black frame cluster: reserve the display buffers before offscreen
   probe allocations and keep these CPU-only CDRAM blocks entirely
   outside GXM mapping. No previously freed color surface address can
   be reused by the normal scanout buffers in this context. Keep
   separate per-color-slot fragment sync objects; use them in scene
   and transfer calls. First readback now uses explicit transfer.
   Never CPU-paint a sentinel into an existing GPU-authored allocation,
   including a failed transactional graph candidate. Do not skip a black
   frame or accept an invalid sampled parity result.
   `GPU SCANOUT SOURCE` reports sparse RGB-black source samples split
   by zero-based submission parity (reported frame is one-based) before display. If black rates differ by
   parity, investigate upstream EDRAM/source ownership; if not, inspect
   display path or scanout scheduling. Black can be legitimate content.

## Primary source references

- VitaSDK GXM header (local pinned sdk-download; public
  https://github.com/vitasdk/vita-headers/blob/master/include/psp2/gxm.h):
  sceGxmTextureInitLinear, texture alignment 16B, map/unmap, fragment
  sync object, SCE_GXM_TRANSFER_FRAGMENT_SYNC, sceGxmTransferFinish.
- https://github.com/vitasdk/samples/blob/master/ime/src/main.c:
  separate CDRAM allocations and per-buffer fragment sync.
- https://github.com/rinnegatamante/vitagl : memory pool/scratch
  options and texture caching. Use the pool approach, not the OpenGL
  abstraction; avoid adopting code or assumptions unverified for GXM.
- https://github.com/xenia-project/xenia/blob/master/src/xenia/gpu/texture_cache.h:
  explicit texture resource lifetimes, memory-change invalidation and
  scaled resolve ownership concepts. ReXGlue's texture cache and Android
  high-level D3D seam remain pinned in VITA_ARCHITECTURE_INDEX.md.
  Do not use page dirty tracking for uninstrumented AOT stores.
- Vita3K local `renderer/src/vulkan/surface_cache.cpp`:
  protect_surface sets dirty/need_surface_sync on CPU touches,
  check_for_surface only schedules if need_surface_sync was false,
  context.cpp stop_recording calls perform_surface_sync. Display path
  `modules/SceDisplay/SceDisplay.cpp` does not require GXM color surface.
  Existing project Vita CPU startup framebuffer uses the same display API.

## Validation / next targets

Linux stress: 8 512x512 images + exact bytes = 16MiB. 535 pressure events
x 8 lookups, exactly 8 decodes, 0 evictions. Mutation creates a distinct
generation while the old owner retains old pixels; fragmented/out-of-order
frees coalesce; slab saturation falls back safely. In native build inspect
`GPU RENDER POOL`, `GPU RENDER POOL MAP`, `GPU POOL DIRECT`,
`GPU READBACK`, `GPU GRAPH PARITY`, `GPU SCANOUT SOURCE`,
`GPU HEAP` and rolling frame timings. Direct binding and black-frame
recovery not proven on emulator or hardware. Preview4 can override
fast_postfx.txt (0 exact, 2/4/8 preview factor), no title assets changed.

Next: GPU-native compact texture representations (UBC BCn, U8/RG8) with
format/layout/oracle validation and lazy materialization; general vertex
translation (native graph currently takes CPU-lowered vertices); logical
render-target residency and ordered lazy guest resolve only when full
guest access tracking is proven; deeper D3D API hook route, preserve guest
events and full exact fallback. Do not conflate timing inside emulated
Vita with host display FPS. No private AOT or owner trace contents in PR.

### M47 validation checkpoint

- Linux loader: 712/712, including the 535-pressure stress, mutation
  invalidation, pool saturation, coalescing.
- Runtime: 291/291 (real ReXGlue context).
- Native graph machine: 512 independent + 512 dependent nine-query
  differential cases; 1024 wide SIMD-vs-scalar fallback pixels passed.
- Two generations of device pool-sampling probe are compiled into
  the private VPK; success/failure requires owner's emulator logs.
  `GPU POOLED TEXTURE PROBE pass=1` enables direct mapped sampling.
  `pass=0` leaves the exact old upload route in use; the bulk CDRAM
  pool and selective caching remain active.
