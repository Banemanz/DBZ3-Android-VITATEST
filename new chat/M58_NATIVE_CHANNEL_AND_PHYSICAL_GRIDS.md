# M58: move channel views and physical grid restores to native execution

## What M57 actually measured

Owner emulator trace, through 2,640 frames (cumulative, includes boot probes):
- 10,678 native draws, zero CPU raster draws, 2,322 dependent graph draws.
- Material cache 2,320 hits / 2,322 requests; D3D inline path 29,600 / 32,244.
- 8,749 whole-context finishes, 4,982 generation CPU copies, 3,688,857,600 copied bytes. About 3.31 finishes and 1.40 decimal MB copied per frame.
- 2,640 physical color restores, 633,600 physical tiles expanded (240/frame).
  Only 70 archive projection hits, count zero at end. 2,323 derived channel views.
- Native texture swizzle probe mask=0; dependent feedback queue disabled by
  numerical probes. Independent queue can pass one probe, not evidence of game
  scheduling. Deferred guest resolves had zero physical-byte materializations.
- Internal frame wall ~261 ms, explicit wait ~112 ms (overlapping accounting,
  not additive). External emulator 1,400–2,000 ms/frame reported by user.
  Preview factor 4 never applied to native compiled graphs (preview_draws=0).
- Audio underruns >112k; likely downstream from producer starvation; no claim
  of an audio codec bottleneck from that count alone.
- Free memory near end ~25.8 MB user, 55.8 MB CDRAM. Reported in emulator,
  not a physical console allocation guarantee.

No multiplier measured for the title. These counts show an opportunity to
remove CPU observation, representation changes and whole-context serialization
from the common path; they do not prove a 4–10x end-to-end gain.

## Two changes spanning the rendering subsystem

1. **Channel selection in emitted USSE.** Xenos resolved texture views retain
   logical RGBA semantics via DeferredTexturePixels. Native graph compiler
   now binds original image rather than a packed/CPU-transformed copy, and
   selects PA iterator or SMP TEMP result lanes (or literal zero/one) at each
   sample_lane node. GXM descriptors remain ordinary, so this path does not
   require the failed native texture swizzle descriptor gate. Cache keys
   include swizzle and folded/unfolded mode, cached records hold no generation,
   challenge reconstruction preserves mapping. Runtime graph parity on actual
   GXM is still required; rejection retries the unfurled logical image when
   an emitted folded packet has failed. Uniform samples intentionally use the
   original reference sampler. Invalid selectors, depth and size-changing
   views never fold. Counters GPU NATIVE GRID shader_views/shader_view_bytes
   count descriptors and logical bytes represented, not guaranteed avoided
   CPU bytes.
2. **Independent physical color-grid ownership.** Complete old projections
   with equal physical base/tile pitch and sufficient extent can now provide
   lazy sample-zero views to compatible 1x/2x/4x grids. Exact logical sample
   zero is defined by physical address; full-sample validity tracked
   separately. Partial/unknown/offset grids still use exact previous
   expansion. Logical reference consumers can directly remap rows without
   expanding every physical tile. Native fixed renderer can sample immutable
   producer color directly with point UV endpoints honoring the first sample
   of each physical group (not averaged). Six directed boot parity probes
   require all pixels equal and original+view unobserved; only certified
   directions may bind the alias. If no alias or failed probe, CPU reference
   path remains correct. GPU GRID PROBE, GPU EDRAM GRID, GPU NATIVE GRID
   mask/restores/bytes expose actual activation. New GPU EDRAM TRANSITION
   logs old/new color base, depth base, pitch, dimensions, AA log2 and restore
   requirement in first four and every 120th frame. Use to diagnose unresolved
   materializations; no assumption that all 240-tile expansions have this
   exact signature. Keep old projections bounded, never fabricate sample data.

## Hardware benchmark

VRTB00001 asset-free native GXM benchmark now includes 640x480 physical
footprint, 4x320x240 <-> 1x640x480, actual producer scene/capture/EDRAM handoff/
restore scene/finish. Old forced physical tile expansion vs new native alias
path, seven samples each, median and worst of seven, terminal wait, context
wait counts and full pixel parity outside timing window. GPU direction reports
UNAVAILABLE if boot gate failed, not zero-cost. Per-grid kernel free memory
reports, device clock measurements, existing nine-query stress, overdraw,
480x272/640x480/960x544, and PM4 workloads. Additional separately labelled
pressure phase reserves capped real USER_RW/CDRAM blocks before GXM startup
(aims for <=62/68 MiB preinitialization, approximate title-sized residual).
Actual achieved headroom logged, no overclock, no forced success. Pressure
failure is reported separately; baseline runs first. Return benchmark.csv,
benchmark-pressure.csv, gxm.log from ux0:data/vita-recomp-bench.
Vita3K's memory and clocks are not proof of physical console timing. Linux
host fixtures only establish CPU logic/code emission/pixel parity.

## PSP secondary CPU research

Primary references:
- https://github.com/TheOfficialFloW/VitaMips — example of using the PSP
  MIPS processor from native Vita homebrew, with shared-memory/RPC experiments.
  In documented implementation sceCompat reserves 64 MiB CDRAM; also notes
  special FSELF capabilities and PSP title/license requirements. M57 free
  CDRAM is only 55.8 MB. Don't use the special environment as a shipping
  dependency, or assume access to the PSP GE concurrent with GXM.
- https://github.com/vitasdk/vita-headers/blob/master/include/psp2/compat.h —
  compatibility APIs and SRAM, not a guarantee of an extra freely usable GPU.
- https://github.com/TheOfficialFloW/Adrenaline — Kermit/compat service
  boundary; extra interaction/copy/synchronization overhead.
- https://github.com/Vita3K/Vita3K — primary reference for emulator GXM,
  timing and memory behavior; host backend has different throughput.

MIPS could conceivably accelerate a coarse batch with little I/O in a
legitimate environment, but it is unlikely to beat removal of copying and
fencing on native ARM/GXM path and is currently out of memory budget. Do
not pursue simultaneous GPU stacking without independently verified access and
memory feasibility. No compatibility or license bypass is part of M58.

## Verification and next direction

Linux tests: 1,592 EDRAM/deferred checks including six grid directions at
640x480 physical extent verified against independent physical address map and
point UV; 1,024 additional emitted-machine channel comparisons spanning
independent/dependent reads plus existing 512+512 and 1,024 wide fallback tests;
35 native replay/blocker checks. Native device gate remains to be exercised.
Kernel memory reserve is capacity pressure, not CPU/GPU throttling.
Next: retrieve exact/preview trace after warm title span and compare counter
*deltas*, not boot-total counts. If native swizzle shader challenges fail,
validate actual underlying sampler format. If grid misses remain, use transition
signatures to identify base/pitch/depth alias and expand only proven coverage.
If grid/pack/readback removal fails to shift wall time, instrument AOT
per-thread CPU-time/guest idle reason and PM4 enqueue/drain timing, and
target the dominant frame-critical subsystem rather than more compiler
micro-optimizations. Skinning/model dispatch belongs to actual in-game
geometry, not assumed to be the title-screen bottleneck.

## M58.1: owner New Game trace (later pre-M58 Preview4 log)

The second supplied trace reached frame 3,413 and stopped deterministically
at PM4 words `c0012201 00000000 00050083`, "primitive/index/batch
bounds". ReXGlue xenos.h defines 0x03 as LINE_STRIP; source 2 is
auto-indexed; count 5. This is not a malloc failure. We now accept
line list (2), strip (3), and loop (12) through programmable vertex
evaluation. Homogeneous W/Z clipping, one-pixel raster-space stroke
quads (two triangles/segment), original interpolants, depth and front
stencil semantics; culling disabled. Raster coverage at joins/endpoints
is an approximation versus exact Xenos diamond-exit rules; no silent
skip of visible lines. Synth fixture sends exact logged 3-word PM4,
retires and checks four strokes, list/loop geometry and an unfilled
interior. Exact title transition still needs owner test.

Also observed repeated null sampler binds (4,763 by frame 3,390),
including descriptor `01004800 1d191086 001fe07f 01280c14 00000203
1d183a00` with type zero and a real base/dimensions. Android
`patches/renut/0201-budokai-rendering-fixes.patch` explicitly documents
Budokai's SetTexture(NULL) clearing only type, leaving sampled page and
header metadata (notably projected shadows). ReXGlue
`src/graphics/pipeline/texture/cache.cpp` BindingInfoFromFetchConstant
supports kInvalidTexture with its compatibility cvar; Android enables it.
Native Vita now decodes type 0 only with plausible 2D descriptor and a
mapped base, validates all normal type/format/swizzle/layout checks,
requires the entire level mapped/readable (including deferred resolves).
Type 1/3, missing addresses, or incomplete backing are neutral null or
strict errors as before. Mapped type-0 fetch is allowed in both native
specialized and programmable paths; GPU RETAINED TEX marks real binding.
Exact differential test type 2 vs type 0 and rejection of vertex-type
and incomplete backing. This may fix missing layers, but not proof that
the particular New Game background is fixed.

By frame 3390, 45,727 native draws, 0 CPU draw counter, 513 preview
draws spending cumulative 163.6 seconds (~319 ms per preview draw),
frame wall ~1.29 s; preview path is real software work even though
cpu_draws counter excludes it. 4,763 null samplers. These are later
title/menu phase figures, not directly comparable with earlier movie-only
window. Exact build preferred for measuring fidelity; keep Preview4 only
for isolated A/B. Memory near frame 3360: 25.3 MB user, 45.9 MB CDRAM.
Do not infer that all missing backgrounds are swizzle issues, or that
texture fallback automatically accelerates rendering.

### Release M58.1
Source-only PR; private AOT generated code unchanged. ARM 97-object
exact/preview packages zip verified; asset-free benchmark updated.
- Exact SHA256 1e2428bc522a4d9141cea067c329bcad5c232fdf6e908056300b0fa03ed0ac19
- Preview4 SHA256 e944295424fc1a61b5087932262d89de4d3e6be089037c3007aa0d9def97b436
- Benchmark SHA256 b909850251390a944270fdb7f55b59fd516cb4c8810fda43a3311ad5200c4330
Host 291/291 runtime, 12 Python tooling tests, 35 native replay,
1,592 physical/EDRAM checks, 1,024 new shader channel machine comparisons.
The local host reference images are not captured Vita or Vita3K frames.
Native GPU timing unavailable on this Linux environment; use benchmark CSV,
actual console, and emulator log deltas before estimating global speedup.
Final exact host loader suite: 756/756, including the New Game line
packet, outline pixels, list/loop, mapped retained texture, wrong descriptor
type and physical storage bounds. Final benchmark VPK ZIP CRC validated.
