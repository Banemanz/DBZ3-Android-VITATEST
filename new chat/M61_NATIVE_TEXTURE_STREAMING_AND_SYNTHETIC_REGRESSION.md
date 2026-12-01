# M61 — native texture streaming, shader fetch preparation, regression workloads

## Rationale and evidence

M60 Preview4 owner capture ends near present 2393, still externally sub-1 FPS.
Do not interpret the app's guest/presentation clock as actual emulator FPS.
At present 2370: wall 325539 us, draw preparation 213597 us, submit 79299 us,
resolve 1413 us, scanout 9622 us, wait 41171 us (overlapping stage scopes).
634 texture decodes in the preceding 30 presents, 2554 cumulative evictions;
only 12 images (18874368 charged bytes) retained. Most late ingestion
records fmt=0 (RGBA8), linear, endian=2, swizzle=0x60a; sizes vary from
128x128 to 256x1024. This is an actual cache capacity/texture processing
problem, not merely a theoretical compiler bottleneck. Some textures may be
genuinely changing; never presume the whole set is static from the log.

M60 also confirms native channel views mask=7, direct readback certified,
386 generation CPU copies / 135168000 bytes by frame 2370 (not two full
copies on every frame), native direct scanout=2370. All cross-scene feedback
queue masks remain zero. Keep serial fallback; no guessed barriers.
XMA decoder still reports work=decode=0; audio underruns demonstrate
starvation, not XMA decode cost. No title movie or player model correctness
claim.

Important certification bug: M59/M60 all 19 compact formats logged
misses=19 and mask=0. Probe payloads 32x32 were smaller than the 64 KiB
minimum mapped-render-pool allocation; they were not GPU-readable pool
allocations. Thus earlier failures did not actually certify compact sampler
behavior. M61 reserves 64 KiB capacity for each probe and its independent
linear-filter challenge, retaining the original logical byte count and
pitch. Binding counter must advance and CPU expansion remain absent;
reports unexercised when no binding occurs. Actual GPU errors still reject,
and the CPU expansion remains exact. This is a bug fix to the gate,
not a guarantee of success on the user device.

## Implementation

- xenos_fetch.cpp: contiguous linear RGBA/D24S8 rows compose the 4 endian
  permutations and 6 selector values. Native ARM NEON vld4/vst4 deinterleaves
  16 pixels, chooses channels/constants, then stores exactly. Identity
  copies via memcpy; scalar tail handles every odd width. Independently
  checked pitch/padding/packed origin from existing layout. D24 retains
  unchanged depth flags; tiled RGBA and all other format paths retained.
- xenos_draw.cpp: immutable canonical linear RGBA8 image is its own
  cache key, not a hash. Compare every visible texel after endian/swizzle
  transformation (NEON vceq/vand); padding and unused channels do not
  affect visible identity. Exact descriptor identity (including physical
  address) still required. Old images remain pinned by frame leases.
  Accounting/eviction uses actual single-copy image charge; optional cached
  raw snapshot still used for tiled, compressed, depth and resolve cases.
  No greater CDRAM/USER budget or unsafe write invalidation assumptions.
  Existing 20/12 MiB budget and 128-entry cap remain. Canonical hits and
  cumulative raw snapshot bytes avoided are added to frame-window log.
- xenos_program.cpp: store validated full/mini/fragment fetch parameters
  (source/dest, slot, stride, offset, format, conversion, exponent,
  swizzle, predicate, rounding, mag/min and half-texel offsets) once.
  Preserve dynamic full-fetch index and inherited mini slot/stride, dynamic
  predicates, callback order and source values. Synthetic unprepared
  programs decode on demand. Common native float attribute layouts 36/37/
  38/57 with zero exponent+identity do direct float decode+finite check.
  Generic conversion remains fallback.
- render_core.cpp: vertex-major specialization of varying uniformity and
  bounds, rather than 64 lane-major passes; same bitwise signed-zero
  distinction and per-lane vertex iteration order for maxima.
- gxm_renderer.cpp: avoid duplicate full Frame clone in solid-clear
  eligibility test; restore empty native.draws before regular processing.
  Correct compact gate as above. No change to postprocess fidelity or
  unresolved GXM dependency safety.

## Synthetic verification

tools/vita/test-host.sh now runs the new streaming workload on host scalar
and pinned-SIMDe NEON implementations. Prior loader pressure test now
asserts 8 MiB precisely for eight 1 MiB images, versus previous 16 MiB,
while retaining all previous content/immutability/allocator checks.

- 1536 independent layouts / 1404992 visible pixels on each implementation.
  Includes odd rows, packed-tail origin, all endian settings, permutations
  and literal selectors, last texel writes, ignored padding, bad extent.
- 720 sequential texture requests over 30 cycles (24 distinct 512x256
  textures). Legacy double-copy algorithm vs actual XenosDrawBridge.
  Same 20 MiB budget. Legacy 720 decodes vs 24 new, 696 reuse hits, zero
  evictions, 12 MiB new residency vs 24 MiB double-copy full working set.
  Separate old immutable lease and two-version restoration test. Host
  sample 504296us vs 321110us, SIMDe 924099us vs 842336us (legacy uses
  current row decoder, so isolates cache policy); performance varies and
  these are not Vita timing or whole game speedup.
- 1280 full/mini/fragment execution/dynamic operand checks with independent
  expected resource callbacks; 16 native float endian/layout cases.
- 32768 existing ALU execution differentials, 295/295 kernel, 780/780
  loader on both ordinary and NEON EDRAM fixture replay, 1804 deferred
  EDRAM, 40000 D3D ring, 1024 native graph and 35 replay checks, 22 Python
  tests, native backing, XMA/PCM/math. No regression failure.
- ARM cross object inspected: actual vld4.8, vst4.8, vceq.i8 present.
  Full private Exact and Preview4 reuse M60 45-unit verified AOT cache.
  No game source/code/data included in Git.

## Asset-free native benchmark

vita/tests/vita_benchmark.cpp adds rgba_stream_24: 96 native draws
(4 cycles of 24 distinct 512x256 sources), actual XenosDrawBridge texture
ingestion, real GXM draw/finish, full 32x32 independent pixel oracle.
Logs decode/hit counts, cache bytes, ingest/submit/terminal wait totals,
parity mismatches; CSV median/p95 each draw and wait. Runs in baseline and
pressure configurations alongside existing GXM/EDRAM synthetic benchmarks.
Subject to hardware/profile availability; no device result claimed here.
Local Linux environment lacks usable Vita3K Qt offscreen platform and Vulkan
GPU/display; host oracles are independent of owner logs. Use this
asset-free benchmark to distinguish GPU driver behavior from AOT workload
if testing on actual device becomes available.

## Next major passes (do not blindly force GPU gates)

1. Scan-resistant admission for working sets still larger than 20 MiB,
   exact content alias reuse across relocated guest addresses and compact
   storage-aware charging. Current patch does not guarantee all title
   textures fit or unchanged actual contents. Measure new GPU RGBA CANONICAL
   telemetry; true streaming changes remain misses.
2. Broad native model pipeline: static vertex fetch/ALU -> native GXP
   shader lowering, weight/matrix input mapping, exact clipping and
   depth/stencil. Predecoded CPU fetch is groundwork, not general GPU VS.
3. Native GXM fragment completion: the Wii reference uses
   sceGxmGetNotificationRegion; pinned Vita3K SceGxmEndScene passes
   notifications to sync_surface_data, and sceGxmNotificationWait can
   block indefinitely if completion is never signaled. Develop bounded
   nonblocking completion probe with distinct pattern generations and
   precise buffer/slot leases rather than trusting notifications or forcing
   async feedback. Keep full finish fallback until device validates it.
4. CFG/register residency optimization and verified native movie-decoder
   substitution from owner-local static call graph; typical title movie
   slowdown is not established as XMA and log-based tuning alone is weak.
   Consult M60 and VITA_ARCHITECTURE_INDEX for pinned source references.
