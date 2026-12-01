# M59 — native texture ingestion, immutable byte leases and fused scanout

## Owner trace and diagnosis

Input: M58.1 Preview4 log received 2026-12-01, through app present 2640.
Keep phase comparisons like-for-like; the owner still reports 1.4–2.0 s per
displayed frame and intermittent loading-screen flashing, with a transient
~10 FPS interval. App clock timings are not reliable external FPS.

| Present | Rolling app wall (us) | Draw (us) | Submit (us) | Decodes cumulative |
|---|---:|---:|---:|---:|
| 30 | 121424 | 35201 | 32076 | 0 |
| 300 | 74995 | 3581 | 4991 | 4 |
| 600 | 173359 | 69093 | 69235 | 13 |
| 1500 | 178856 | 67792 | 69016 | 46 |
| 2520 | 116631 | 20451 | 32206 | 54 |
| 2550 | 343327 | 93523 | 43334 | 65 |
| 2580 | 220565 | 124561 | 61627 | 65 |
| 2610 | 261097 | 161086 | 62419 | 177 |
| 2640 | 375556 | 273609 | 41499 | 667 |

Timer scopes overlap. Do not add draw/submit/wait totals. At 2640 the
trace records 13,382 native draws, zero CPU draws, 2,638 compiled material
cache hits and two misses. M58 EDRAM structural wins are confirmed:
5,466 grid hits, 5,653 projection hits, zero physical tile expansions,
zero materializations and zero ordinary color restores. However, all
native physical-grid, channel-descriptor and feedback dependency probes
failed; there were 9,181 context waits and 5,300 native generation CPU
copies totaling 4,079,616,000 bytes (roughly 1.55 MB per present).
Scanout always used the direct route but native direct backing hits were
zero. 5,280 resolve views included 2,640 derived channel mappings.
The late decode increase (490 in 30 presents) is an important real
texture ingestion/cache cost signal, NOT proof which media codec or
which exact title phase was responsible. Earlier slow movie phases did
not show the same decode spike. The very large difference between the
app clock and external Vita3K FPS warrants native timing and CPU profiling.

## Implemented subclusters

1. **Compact ingestion and native sampler formats.**
   `xenos_fetch.cpp/.hpp` separates guest storage normalization (Xenos
   macro/microtiles, 32-block pitch, packed base offsets, byte endianness)
   from color expansion. R8/RG8 direct GXM component profiles, BC1/2/3
   linear blocks, optional forced opaque alpha. 19 format/component
   combinations; unsigned normalized 2D level zero only. Native compact
   BC requires width multiple of eight and height multiple of four.
   Arbitrary unsupported component permutations and other formats keep
   exact RGBA fallback. No asset conversion or title signatures.
   Pixel ownership is represented by the existing immutable deferred
   Texture interface (no AOT ABI/layout changes). The typed payload
   registry has weak ownership and prunes dead entries. The callback
   decodes normalized data exactly on first CPU observation.
   R8 640x480 is 307,200 bytes, RG8 614,400, BC1 153,600, BC2/3
   307,200, vs 1,228,800 RGBA8. Memory bounds still conservatively charge
   the expanded image in the bridge, so this is not permission to increase
   the existing working-set limit.

2. **Native format certification and lifetime.**
   `gxm_renderer.cpp` maps compact data directly out of the already
   certified render pool. Each profile first compares a structured
   nonuniform image to the exact CPU decoder, then a high-entropy linear
   filtering challenge against an ordinary RGBA upload on the same GXM
   backend. Any mismatch disables that profile. Descriptor init or pool
   failure on a particular source falls back to CPU RGBA. This is
   deliberately strict for BC rounding differences and small-alpha modes.
   Flight records pin the compact byte payload itself: holding only the
   deferred image would be unsafe if a CPU observer released its callback
   during a pending scene. Fixed material channel views of compact images
   remain lazy and compose descriptor selectors when the resulting GXM
   format also has a passed gate. Other view mappings still materialize
   exactly. Point and linear gates are per profile, not a blanket claim
   of signed/integer/cube/mip support.

3. **Scanout/copy elimination and cache identity.**
   `render_core.cpp` fuses pixel-center resize and exact byte-channel
   mapping in one destination pass; specializations for identity/RB swap/
   opaque alpha, generic constants/permutation fallback. The display
   reads retired native backing directly when present, otherwise reads
   the original CPU image without materializing the derived full image.
   Source and destination pitches stay separate. Bridge drops old
   cache-only projection views immediately on a replacement, but cannot
   invalidate a view retained by a queued draw. Cache equality first
   checks raw bytes and, on mismatch, checks only live texel/block lanes,
   so writes solely to guest alignment padding no longer cause another
   decode and GPU upload. Fused RGBA8 untile + endian + channel mapping
   avoids a second color-swizzle traversal even on CPU fallback.
   Source data and all presentation semantics remain exact; no frame
   skipping or deduplication of distinct output.

4. **Correctness and cadence diagnostics.**
   Preserve exact physical-grid parity; test both coarse and fine
   producer patterns with independently read owner pixels, report first
   bad destination pixel, actual producer mismatch count, and whether the
   native descriptor path bound. This discriminates producer/readback
   errors from grid/UV or cache-alias errors. Do not relax gates to chase
   FPS. Sparse RGB cadence hash separately counts A/B alternating
   nonblack frames and consecutive repeats; no frame suppression.
   Vita3K's SceDisplay implementation uses the submitted framebuffer
   descriptor and an emulator-side prediction/cache path in
   `modules/SceDisplay/SceDisplay.cpp`; `GetFrameBuf` does not distinguish
   the two sync modes. Therefore querying it cannot independently certify
   displayed pixels. GPU scanout evidence is diagnostic, not a guaranteed
   fix for the missing loading/title layers or observed flicker.

## ReXGlue / Android / Vita source map

Pinned ReXGlue f5337cdc947ff6d4c4196737e2c807a48f2a1fc2:
- `src/graphics/pipeline/texture/info_formats.cpp` defines the original
  data formats and physical block dimensions, including DXN, DXT3A,
  DXT5A and CTX1 (not yet supported by this compact subset).
- `src/graphics/pipeline/texture/util.cpp` GetSubresourcesFromFetchConstant
  and SwizzleSigns: base level pitch/tail and channel signedness only for
  actually selected lanes. Preserve constant 0/1 semantics.
- `src/graphics/pipeline/shader/spirv_translator_fetch.cpp` around 1290
  and 1855: signed-vs-unsigned host binding and post-sample remaps.
  Replication into multiple guest components prevents assuming
  signedness, bias or gamma are properties of the physical host lane.
  Future signed/biased/gamma fetch, mip/LOD and dependent-coordinate
  support should follow that separation rather than baking arbitrary
  shader results into CPU RGBA textures.
- `src/graphics/vulkan/texture_cache.cpp` around 2459: BC host format
  mapping and capability gates; Android `patches/renut/0020` similarly
  uses compressed format support and shader decode only when needed.
- Android `patches/renut/0210`, `0211`, `0201` reference lazy resolve
  mip generation, keeps render passes open, and texture/depth correction.
  Those are architectural precedents, not source to blindly transplant.
- upstream B3 1dad0c628153ec9b68659a8cf26f6f28ee88e60f
  `src/video_sfd.cpp`/h: a Windows-only native SFD path for Infinite
  World imported scenes; MPEG2, ADX audio, audio-clock sync and a
  large RGBA queue. This is a useful design reference, NOT evidence
  that the original Xbox 360 opener uses that same stream or ABI.
  The current VitaSDK `psp2/videodec.h` exposes HW AVC decode, not a
  guaranteed hardware MPEG2 decoder. Before replacing guest movie
  code, identify actual owned movie container, codec, function and
  pause/skip/clock/EOF contracts. Then prefer a small ring of native
  YUV planes and audio-clocked native playback; optional one-time
  user-local transcode may be a separate choice later. Do not ship
  converted game videos/assets or assume the PSP compatibility hardware
  is a concurrent coprocessor.
- Vita3K ba1e77e529da011638e421e5093e61e10361a08a:
  `renderer/src/vulkan/gxm_to_vulkan.cpp` maps one/two-channel swizzles;
  `renderer/src/texture/cache.cpp` handles compressed/linear layouts.
  SDK `psp2/gxm.h` lists U8, U8U8 and UBC1/2/3.
  Native hardware support is certified by runtime pixel probes, not
  inferred from an enum or a Vulkan emulator's existence.

## How to test and next priorities

- Exact private VPK is the default for correctness. Preview4 remains
  an explicitly approximate postfx diagnostic, not a speed target.
- Asset-free GXM benchmark adds seven 640x480 streaming ingestion
  iterations per mode, real 320x240 GXM submissions and completion
  waits, baseline vs native output exact comparison. Reports separate
  `BENCH COMPACT` ingestion median and aggregate timings, and marks
  unqualified profiles UNAVAILABLE. The benchmark uses the same
  backend under normal and memory-pressure runs.
- New trace keys: `GPU COMPACT PROBE`, `GPU COMPACT MASK`,
  `GPU COMPACT INGEST`, `GPU INGEST` format/dimensions/endian/swizzle/
  original/compact bytes and decode microseconds, `GPU GRID PARITY`,
  `GPU SCANOUT VIEWS`, `GPU SCANOUT CADENCE`. Compare after discarding
  short boot probe counts. If mask=0, do not credit compact GPU work;
  CPU improvements and fused scanout still apply. If packed binds
  increase but CPU materialization returns, audit native graph oracle,
  fixed remaps, pool fallback and texture leases.
- Next highest-scale cluster: actual CPU hotspot profile of the movie
  decode and guest scheduler/PM4 dispatch, plus isolate GPU feedback
  producer/consumer failures across gated barriers. The old trace's
  minimum 75 ms app interval means eliminating only streaming texture
  work cannot, by itself, prove 30/60 FPS. Use identical scene windows,
  cache and memory diagnostics, real hardware benchmark, and external
  FPS. Do not claim a 50x uplift, new-game crash resolution, or flicker
  fix without field data.
