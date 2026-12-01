# M48 — device-certified native readback and bulk EDRAM planes

## Owner trace evidence

The M47 Preview4 trace runs through frame 623. At frame 480 heap used
13,578,888 bytes (M46 ~29.1 MB); at frame 600 heap used 13,560,928 bytes;
render arena 32 MiB, ~25.7 MB used, ~27.47 MB peak, 4065 allocations,
zero fallback. Bridge cache ~20.3 MB. Free pools ~52.4 MB CDRAM and
~25.7 MB USER. 48 texture decodes by frame 600. No bad_alloc in this
interval; title/gameplay memory pressure remains unverified.

Frame 120 internal wall 354,955 us (M46 ~592 ms). Loading frames
180–450 wall ~88–101 ms with draw 51–53 ms and nested resolve
33–36 ms. Frame 510 wall 152,231 us (M46 293,881 us).
These timings overlap and are NOT emulator display FPS. By frame 600:
1266 native draws (including 45 reduced preview draws), zero exact
software draws, 1187 color handoffs, 1155 fast clears, 1147 metadata
replays, 1155 explicit transfers. 45 real graph emissions, zero native
graph draws; real graph parity repeatedly returned the exact CPU sentinel
(49/49), rather than GPU clear sentinel or a computed shader color.
Five out of six synthetic ABI probes passed. Pool map succeeded but
two direct sampling probe generations each mismatched 49/49.
No real direct pool bindings enabled. 90/120 sparse black rates by
even/odd were similar; 180–600 both parity classes 15/15 sparse black.
This indicates source blackness, not evidence of alternating physical
display buffers. Sparse probes do not prove the full screen is black.

## Native producer/consumer contract

The pinned Vita3K source (ba1e77e529da011638e421e5093e61e10361a08a)
is crucial. In renderer/src/vulkan/surface_cache.cpp:
- protect_surface uses a callback setting need_surface_sync when the
  CPU touches a mapped linear color surface.
- check_for_surface schedules a late copy only if need_surface_sync
  was false.
- renderer/src/vulkan/context.cpp stop_recording invokes
  perform_surface_sync and enqueues a BufferSyncRequest for DoubleBuffer
  mapping alongside the post-sync request. The late transfer path does
  not necessarily follow this same mapped-buffer copy-back route.
This is a source-level hypothesis for the CPU sentinel, not proof of
the user's Vita3K runtime configuration.

M48 certifies CPU visibility *before* enabling the revised route:
two different nonuniform fixed-shader scenes on the same backing with
16 fixed interior sample checks per scene, direct and explicit transfer
separately. Each newly allocated color slot is primed with a disposable
GPU color scene, fenced and volatile-read to register CPU visibility
before the real producer scene. No depth surface is bound by the
primer, and the marker is never published as guest data. Use direct
CPU snapshot if both generations agree, otherwise explicit transfer
if it passed; if neither passed, retain legacy explicit transfer and
the graph parity fallback. Repeated allocations/slot replacement reset
the per-slot flag; old pinned generations are never overwritten.
Validate the actual graph against the existing independent oracle;
do not treat a shader patch or readback certification alone as shader
correctness. Do not globally switch modes on a failed diagnostic retry.

Direct pooled texture probe now uses a two-generation multi-cell
pattern with sampling well inside cells (important on lowered resolution
emulator), exact RGBA comparison, per-pixel diagnostics. No relaxation
of parity. A mapped pointer without numerical certification still
does not enable direct GPU input. CPU/GPU texture lifetimes are retained
through each scene. Reuse cached native capture at shadow handoff
instead of performing a second color readback for the same generation.

## CPU work eliminated by exact structural proofs

- render_core.cpp uniform_metadata_depth: follows the reference metadata
  rectangle raster proof, requires full pixel coverage, uniform projected
  depth, and compatible stencil pass operations; returns the exact
  write mask as well as resulting values. No title-specific constants
  or guessed coverage. A partial, programmable, alpha-tested, or
  nonuniform draw remains on ordinary metadata raster.
- ReferenceTargetRenderer keeps uniform depth/stencil proof, known
  nonuniform state, all-physical-lane agreement, and full-write-mask
  state separately. A new or partially archived target cannot claim
  full physical-lane coverage from representative sample zero alone.
  Unproven writes invalidate the proof; pending journals replay before
  CPU consumption. When the entire plane is proven, apply metadata
  immediately by bulk fills rather than retaining geometry/textures
  and replaying the journal. Preserve masked stencil and untouched
  physical bits. Repeated same-value depth clears skip fills.
- Uniform D24S8 resolve reuses one immutable packed full-plane image per
  renderer (caller may retain older generations). Avoid per-pixel
  floating-point conversion and allocation; other lanes fall back to
  physical EDRAM reads. Pressure reclamation drops the optional cache.
- EdramBacking::fill_run and archive_uniform write complete proven
  uniform EDRAM tiles contiguously; depth half swap and incomplete
  tiles handled explicitly. Nonuniform / partially written plane
  remains exact scalar archive. No change to guest-visible alias rules.
- pack_resolve_rgba8 recognizes a uniform image and uses contiguous
  macro-tile copies with exact endian and RB swizzle. Partial tile
  writes preserve all bytes outside requested rectangle. Nonuniform
  path unchanged. Does not skip any guest-observable resolve.

## References (pinned local primary sources)

- https://github.com/Vita3K/Vita3K/blob/ba1e77e529da011638e421e5093e61e10361a08a/vita3k/renderer/src/vulkan/surface_cache.cpp
- https://github.com/Vita3K/Vita3K/blob/ba1e77e529da011638e421e5093e61e10361a08a/vita3k/renderer/src/vulkan/context.cpp
- https://github.com/vitasdk/vita-headers/blob/master/include/psp2/gxm.h
  (local VITASDK header used for scene, transfer, memory map and sync).
- Android upstream local pin 1dad0c628153ec9b68659a8cf26f6f28ee88e60f:
  patches/rexglue-sdk/src/graphics/vulkan/texture_cache.cpp,
  patches/rexglue-sdk/src/graphics/d3d12/texture_cache.cpp,
  patches/rexglue-sdk/src/graphics/dbz3_texture_pack.cpp.
  These contain texture lifetime/upload/replacement pipelines rather
  than Vita-specific GXM. ReXGlue SDK pin f5337cdc947ff6d4c4196737e2c807a48f2a1fc2.
  See the main architecture index for Renut's offline shader and hook
  inventory. Native packed texture representations remain the next
  resource conversion layer; compression transcoding belongs offline
  or one-time on resource creation, not in the per-frame draw loop.

## Next emulator test gates

Test private Preview4 first; exact VPK is the quality baseline.
Look at boot GPU READBACK CERT, GPU READBACK CONTRACT, GPU POOL PIXEL /
GPU POOL PARITY, GPU POOLED TEXTURE PROBE. In title trace inspect
GPU READBACK certified/primed_slots, GPU GRAPH PARITY / GPU GRAPH draws,
GPU POOL DIRECT, GPU UNIFORM DEPTH fast/resolves, GPU SCANOUT SOURCE,
GPU FRAME timings and GPU HEAP / GPU RENDER POOL. Readback certification
and direct texture sampling are device/runtime tests: Linux cannot
claim them passed. Neither skips rendering nor synthesizes background.

If readback remains uncertified, isolate CPU-visible surfaces by memory
type/renderer mapping and collect provider-specific sync evidence, not
more arbitrary delays. Once verified, graduate the graph path to
GPU-resident color resources so a CPU copy only occurs at actual guest
observation. Do not defer guest writes blindly: instrument all AOT
loads/stores and DMA or exploit a proven high-level D3D resource seam.
Investigate the Android resource/constant/vertex hooks and offline
shader inventory in parallel with native compact texture formats;
do not implement Vulkan on Vita. Next milestone should target native
vertex translation and safe direct GPU-resource resolves, not more
small changes to CPU shader emulation.

## Validation results

- Linux loader: 718/718. All pre-existing color/depth/stencil/resolve
  regressions pass; the prior M35 journal-count assertion now expects
  a certified full overwrite to retire immediately (0 pending, 9
  superseded, 1 uniform fast path), with unchanged D24S8 parity.
- Linux runtime: 291/291. Native graph: 512 independent and 512
  dependent random differential cases; 1024 wide-vs-scalar pixels.
- VitaSDK ARMv7 Cortex-A9 NEON: both private exact and Preview4 VPKs
  linked successfully with the existing 97-object private AOT corpus;
  ZIP CRC and eboot/param.sfo entries verified. No private material in
  source commit or screenshot.
- Reproducible component benchmark: vita/tests/bench_uniform_depth.cpp,
  compiled with g++ -O3 -std=c++23 -pthread -I vita/include and the
  corresponding milestone's host object files. Same Linux host,
  640x480, cumulative checksums identical between M47 and M48.

| Workload | M47 | M48 |
|---|---:|---:|
| 80 uniform depth clear + resolve | 184956 us | 803 us |
| 80 uniform native depth metadata + resolve | 188483 us | 46 us |
| 24 full uniform tile archive + rebind + depth resolve | 305018 us | 167756 us |

These intentionally stable, uniform-plane cases isolate discarded work;
they are not representative of nonuniform gameplay, Vita hardware or
Vita3K timings. The scene/readback certification must be evaluated on
the user's emulator. No claim of a whole-game speedup.
