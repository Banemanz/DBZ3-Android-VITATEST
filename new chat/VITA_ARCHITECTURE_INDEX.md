# Vita native architecture: source-of-truth index (M84)

Read this before rediscovering the stack.

**Owner priority (M84):** actual title-side subsystem replacement, no launcher preplays. M83 trace: all 1,490 CPU compact submissions admitted, zero late GPU waits, late renderer wall ~53 ms vs prior ~117 ms; user reports ~2 FPS overall. Native SFD preplay occurred at the wrong time, green lines, then original guest intro decoded again. M84 implements real opening start/status/teardown ABI hooks and RGB scanout; actual admission unverified. Player model crash remains separate.

**M84:** [M84_TITLE_MOVIE_ABI_AND_RGB_SCANOUT.md](M84_TITLE_MOVIE_ABI_AND_RGB_SCANOUT.md) — seven title-side movie entry hooks in six audited AOT partitions; native-only admitted opening lifecycle, reduced IDCT and RGB output. No title playback benchmark yet.

**M83:** [M83_CPU_COMPACT_COMPOSITOR_AND_NATIVE_SFD.md](M83_CPU_COMPACT_COMPOSITOR_AND_NATIVE_SFD.md) — bounded native CPU compact compositor, exact logical/packed taps, proven uniform depth specialization, compact CPU root bindings, Vita colon-path SFD fix. 769 synthetic checks; no device performance claim.

**M82:** [M82_NATIVE_COMPACT_OWNERSHIP_AND_SCANOUT.md](M82_NATIVE_COMPACT_OWNERSHIP_AND_SCANOUT.md) — compact arena, target reuse, scoped swap/coherence, fenced scanout mailbox and default native intro in Turbo16.

**M81:** [M81_TURBO_COLOR_AND_NATIVE_VERTEX_TEMPLATES.md](M81_TURBO_COLOR_AND_NATIVE_VERTEX_TEMPLATES.md) — Turbo16 intentionally approximate screen effects/color and native vertex template specialization.

**M80:** [M80_FLAT_MEMORY_AND_SPEED8.md](M80_FLAT_MEMORY_AND_SPEED8.md) — fresh Monster Hunter Tri / Wiitacompiled study, flat tagged 4-KiB VPN translation (45 AOT units rebuilt), Speed8 full-screen same-source neighborhood effect elimination, MSAA-aware compact cinematic producer, bounded native opening skip request/quick launch. 825/825 Linux loader; no actual title FPS claim.

**M79:** [M79_NATIVE_CONTINUATIONS_AND_COLOR_PLANES.md](M79_NATIVE_CONTINUATIONS_AND_COLOR_PLANES.md) — late native Begin/Indexed continuation after exact SDK linkage/allocator, lazy GXM color/depth planes, exact point/grid view composition, opt-in compact three-plane video producer. Latest M78 trace 630 frames; zero whole-Begin hits despite all four native upload paths hitting 100%. No title-speed or model-crash fix claim.

**M78:** [M78_NATIVE_D3D_SUBMISSION.md](M78_NATIVE_D3D_SUBMISSION.md) — native ordinary Begin/Indexed and four register/constant/fetch state upload entry paths; exact private SDK differential and live indexed palette-renderer test. Native hook build extends 16 roles with four changed AOT partitions.

**M77:** [M77_NATIVE_VERTEX_AND_CINEMATIC_HANDOFF.md](M77_NATIVE_VERTEX_AND_CINEMATIC_HANDOFF.md) — typed native programmable vertex plan with relative palettes, predicates and dynamic control; optional native SFD/AVC opening pre-roll and one explicit guest-controlled Start attempt; NEON/pthread experimental movie tier. No claim of proven in-game skip, device timing or crash fix.

**M76:** [M76_PARALLEL_VERTEX_PLANE_REUSE_AND_DRAW_RUNS.md](M76_PARALLEL_VERTEX_PLANE_REUSE_AND_DRAW_RUNS.md) — exact linear plane identity, sparse shader live-in initialization, bounded per-worker vertex witnesses and GXM device-gated ordered draw runs.

**M75:** [M75_HOT_AOT_VERTEX_WITNESS_AND_MOVIE_PLANES.md](M75_HOT_AOT_VERTEX_WITNESS_AND_MOVIE_PLANES.md) — Cortex-A9 checkpoint ABI, cached dispatch, native recursive lock, exact vertex-fetch witnesses, real movie plane NEON and split sampler device gates.

**M74:** [M74_PACKED_MEMORY_NATIVE_COPY_AND_REPLAY.md](M74_PACKED_MEMORY_NATIVE_COPY_AND_REPLAY.md) — compact ARMv7 page ABI, update-address stream lowering, broader native D3D submission, full-plane copy forwarding, exact seeded pass reuse and cinematic gate.

**M63:** [M63_MESH_DMA_CACHE_AND_DEPTH_RESTORATION.md](M63_MESH_DMA_CACHE_AND_DEPTH_RESTORATION.md) — U16 mesh DMA alignment, 45-unit broader checked ARMv7 windows, scan-resistant exact cache, scalar liveness, depth/stencil seed gate and UI layer probe. M62 log isolates severe texture churn and residual synchronization.

**M62:** [M62_AOT_WINDOWS_GXM_COMPLETION_AND_SHADER_PACKING.md](M62_AOT_WINDOWS_GXM_COMPLETION_AND_SHADER_PACKING.md) — 45-unit checked RAM-window AOT pass, device-gated fragment completion, native shader register packing and referenced-uniform keys. Extended trace identifies nonuniform depth fallback cascade.

**M61:** [M61_NATIVE_TEXTURE_STREAMING_AND_SYNTHETIC_REGRESSION.md](M61_NATIVE_TEXTURE_STREAMING_AND_SYNTHETIC_REGRESSION.md) — exact single-copy RGBA caching, NEON row ingest and comparison, corrected compact-format gates, native fetch preparation, 24-texture synthetic pressure and GXM benchmark.

**M60:** [M60_WHOLE_AOT_ARMV7_OPTIMIZER.md](M60_WHOLE_AOT_ARMV7_OPTIMIZER.md) — independent whole-AOT ARMv7 normalization, all-unit optimized compile with symbol checks, exact indexed dispatch, cached shader ALU metadata, and corrected per-window evidence.

**M59:** [M59_COMPACT_TEXTURE_INGEST_AND_FUSED_SCANOUT.md](M59_COMPACT_TEXTURE_INGEST_AND_FUSED_SCANOUT.md) — M58.1 trace through 2640, 19 device-gated compact texture profiles, native descriptor composition, byte-storage flight leases, single-pass RGBA and direct scanout, padding-aware identity, cadence and grid failure diagnostics, streaming hardware benchmark and source reference map.

**M57:** [M57_COMPILED_MATERIALS_AND_FEEDBACK_GRAPH.md](M57_COMPILED_MATERIALS_AND_FEEDBACK_GRAPH.md) — Wii-inspired compiled material dispatch, verified native D3D ring/inline allocation, device-gated GPU feedback dependencies; private exact/Preview4 builds.

**M55:** [M55_TILE_OWNERSHIP_AND_LOGICAL_EVENTS.md](M55_TILE_OWNERSHIP_AND_LOGICAL_EVENTS.md) — first M54 owner trace, physical tile ownership and lazy alias restoration, composed fetch views, attribution, address-free PM4 events and expanded external project index.

**M54:** [M54_PHYSICAL_NATIVE_COLOR_ARCHIVE.md](M54_PHYSICAL_NATIVE_COLOR_ARCHIVE.md) — immutable EDRAM physical color archives, exact rebind, alias and padding contracts, logical/native scene lifetime separation, synthetic benchmark and next synchronization work.

**M53:** [M53_NATIVE_GENERATION_OWNERSHIP.md](M53_NATIVE_GENERATION_OWNERSHIP.md) — accidental swap materialization, native generation ownership, diverse parity certification, bounded color slots and remaining synchronization gates.

**M52:** [M52_DEFERRED_PHYSICAL_RESOLVE_PROJECTOR.md](M52_DEFERRED_PHYSICAL_RESOLVE_PROJECTOR.md) — latest M51 trace, alias-safe deferred physical resolve projection, compact depth journal, next native-generation fence gate.

**M51:** [M51_EVENT_DRIVEN_D3D_AND_NATIVE_REPLAY.md](M51_EVENT_DRIVEN_D3D_AND_NATIVE_REPLAY.md) — latest M50 trace, SDK blocker event-driven waits, immutable native pass replay, and next gates.

**M50:** [M50_D3D_AUDIO_AND_RETIREMENT.md](M50_D3D_AUDIO_AND_RETIREMENT.md) — D3D interception, audio batching, state-only retirement.

**M49:** [M49_RESIDENT_TARGETS_AND_COMPRESSED_EDRAM.md](M49_RESIDENT_TARGETS_AND_COMPRESSED_EDRAM.md) records successful M48 device gates, target churn, physical target residency, depth-only scene elision, compressed EDRAM and black-source probes. Read this first.

**M48:** [M48_READBACK_AND_EDRAM_PLANES.md](M48_READBACK_AND_EDRAM_PLANES.md) records the M47 trace, pinned emulator synchronization mechanism, two-generation readback certification, uniform depth/stencil proofs and bulk physical EDRAM archive; read it before revisiting native graph parity or black scanout.
 This document maps decisions to
specific implementation files and pinned external references. Read the
chronological `VITA_HANDOFF.md` only for milestone history. Private title
inputs, generated code, object files, VPKs and shader words must never be
committed, attached to the public PR or made part of CI.

## Latest continuation

Read [M47_POOLED_RENDER_STORAGE.md](M47_POOLED_RENDER_STORAGE.md) for the frame-2272 allocation failure and M46 frame-510 telemetry, dedicated CDRAM allocator, direct mapped immutable texture sampling, selective pressure reclamation, fragment sync and odd/even scanout source diagnostics.

Read [M46_NATIVE_RESIDENCY.md](M46_NATIVE_RESIDENCY.md) for latest M45 owner traces, explicit GXM staging readback, uniform-plane ownership and fused texture decode.

Read [M45_NATIVE_EXECUTION.md](M45_NATIVE_EXECUTION.md) first for the M44
owner trace, M45 native graph validation, direct scanout, 16-fragment
fallback, separately labeled private preview, source references and precise
next-test gates. M44's permanent parity blacklist is retired: numerical
failure now backs off and retries bounded later generations. Do not mistake
the private Preview4 reduced postprocessing for the exact native route.

## Measured baseline and priorities

**Latest measured baseline — M43 owner trace, through frame 526.** At frame
510 there were 114 graph attempts/emissions, 114 dependent emissions, but
zero native graph draws, 114 software draws and 117.2 seconds cumulative
software raster time. Two distinct program patch events succeeded, then
both failed sampled parity with max error 255/255. At frame 510: 1829ms
wall, 1308ms submit, 182ms draw prep, 203ms scanout, 116ms wait. Earlier
loading frames 420–450 were ~218ms wall despite still substantial scene time.
Frame 480 heap used 38.49MB, free USER 19.67MB, CDRAM 100.14MB (decimal
bytes divided by 1e6). No new allocation failure is evidenced in this log.

**M44 correction:** the pinned Vita3K recompiler's TEMP bank is only
20 vec4s (80 scalar registers; see `spirv_recompiler.cpp` REG_TEMP_COUNT and
temp_arr_type). M43's reserved scalar temps 96–103 and 104-register
declaration exceeded that bank, regardless of the low graph live count.
M44 reserves four low pairs, allocates liveness-tracked pairs within
0–39, declares the rounded actual high-water mark and adds independent
bounds checks. Corrected VS output scalar-count byte based on compiled
GXP interface evidence. Four real GXM microprobes distinguish point /
linear and nondependent / dependent profiles, using synthetic textures
and independent sampled reference. Do not drop the oracle on failure.
The new `GPU GRAPH PIXEL` lines show actual vs expected packed RGBA;
`GPU GRAPH PARITY` includes per-lane error, mismatch count and actual
diversity. A successful patch or host test alone does not certify hardware.

**Texture residency:** GPU upload cache remains bounded by the original
logical budget, with ≤2 MiB CDRAM-only rounding slack. ≥256 KiB
upload allocations prefer CDRAM (existing 8 MiB CDRAM reserve, fallback
USER); only expired immutable owners and fully retired scenes permit
same-charge allocation reuse. GPU NATIVE CACHE reports USER/CDRAM,
expired bytes, logical charge, total uploads and reused allocations.
CPU guest backing/resolve semantics are unchanged; no proof yet that
this resolves title allocation failure.

M42 owner log (750 frames, opening movie): 364 native graph attempts, zero
compiled/drawn; first rejection `dependent/nonaffine coordinate`. Movie
draw is 640x480, six indices, four vertices, opaque full target, no depth
write, 43 ops, nine fetches, varying_mask=1, one sampler, no discard; do
not hardcode its ID or assume its uniforms/coordinates are constant.
At frame 750 rolling averages: draw preparation 182510us, submission
1322816us, resolve 5110us, scanout 204580us, explicit GPU wait 115073us,
wall 1845468us. These timers are not necessarily mutually exclusive.
At frame 720 heap used 38483552 bytes, free USER 19677184 bytes, CDRAM
100139008 bytes. The title allocation failure was not retested by this
log. M42 is effectively still a software fragment renderer for the movie.

Priority order and gates:

1. **Shader backend cluster.** Native GXP from generic Xenos IR, including
   dependent texture sampling, dynamic interpolation, special maths,
   liveness, native vertex translation and later arbitrary geometry.
   M43 extends first three; M44 fixes the register ABI; retain exact fallback and device oracle.
   Success = dependent_compiled and dependent_draws both rising, parity
   error <=2/255, CPU draw count flattening; no unsupported shader forced
   to render incorrect color. Native compiler output is not device parity.
2. **Resource lifetime/transfer cluster.** Keep immutable native texture
   and color generations in GPU memory, convert once, correct layouts
   and swizzles, deduplicate samplers. Avoid CPU readbacks/copies when
   EDRAM resolve is never CPU-observed. Do not skip guest-memory
   comparisons until write tracking covers every direct generated
   access and all DMA writes. Track per-pool allocations, fingerprints,
   ownership, fence/epoch and exact guest-visible byte layout.
3. **High-level D3D seam.** Android Renut already identifies guarded
   D3D hooks (27/29) and offline shader inventory. Implement target-
   validated entry guards and generic resource/state/draw mapping with
   a PM4 fallback. Don't import Vulkan or D3D12 itself to Vita. Work in
   this seam can bypass guest D3D implementation, PM4 and repeated
   decode; preserve guest-visible fences, counters and resource destruction.
4. **Submission and synchronization cluster.** Separate CPU preparation,
   queue/finish, render and scanout waits. Use immutable buffers per
   in-flight scene and release only after the fence proves completion.
   M43 adds scanout phase timings, not a speculative removal of fences.
   Preserve direct scanout and scaler geometry; avoid callback-thread
   regressions. Prefer scene batching, state-diffing and GPU-to-GPU copies.
5. **AOT/CPU cluster.** Profile scheduler / instruction count separately;
   replace high-frequency guest APIs at validated boundaries, preserve
   PPC/ARM ABI and guest endian semantics. Existing instrumented AOT
   is a foundation, not an excuse to execute guest GPU work on the CPU.
   Use selective optimization and private batch compilation, not
   indiscriminate -O3 on all generated functions.
6. **Assets (later).** SDK explicitly has UBC1, UBC2, UBC3, UBC4, UBC5
   and PVRT/PVRTII formats. Try retaining compatible BC compressed
   payloads and retile/endian-correct once, with native format parity,
   not universal PVRTC recompression. Conversion is owner-local and
   version-keyed, lossless where feasible. Consider separate texture
   metadata/cache rather than editing originals. Never ship title assets.

## Local implementation map

| Layer | Files to open first | Boundary / invariants |
|---|---|---|
| CPU and local static recomp | `vita/src/local_aot.cpp`, `tools/vita/{prepare_codegen,instrument_codegen}.py`, `vita/src/guest_scheduler.cpp` | AOT private; scheduler/guest ABI; imports and explicit traps |
| Kernel and memory | `guest_memory.cpp`, `kernel_memory.cpp`, `kernel_pool.cpp`, `kernel_abi.cpp` in vita/src | guest endian, 32-bit addr, page permissions, native memblocks, never assume physical totals are app pool |
| Guest GPU command frontend | `gpu_ring.cpp`, `graphics_device.cpp`, `edram.cpp` | PM4 packet order, hazards, resolve semantics, exact scanout layout |
| Translation/fetch | `xenos_draw.cpp`, `xenos_fetch.cpp`, `xenos_shader.cpp`, `xenos_program.cpp` | guest tiling/endian/swizzle; validated shaders; FragmentPlan DAG and reference scalar/NEON |
| Native lowering | `native_lower.cpp`, `native_graph.cpp`, `include/vita_recomp/native_graph.hpp` | fixed-material fast path first, independent or SMP graph, fail closed |
| GXP serializer/ISA | `vita/third_party/open-shacccg/{gxp,usse}` | portable words + relative-offset descriptors, sampler state, shader patcher lifetime |
| GXM submission | `gxm_renderer.cpp` | cached patcher handles, immutable native target generations, parity, alias views and texture upload, scene completion |
| Tests | `vita/tests/test_native_graph_machine.cpp`, `test_loader.cpp`, `self_test.cpp` | machine-code arithmetic differential, actual GXP ABI parser, renderer and reference fixtures; no guest shaders in tests |
| Audits/build | `tools/vita/{audit-native-graph.cpp,audit-shader-coverage.py,test-host.sh,build-probe.sh,compile-generated-audit.sh}` | owner-local corpus aggregates only, private output; repeat synthetic vs varying dynamic bindings |

## Pinned external references — use the source, not AI summaries

- **Android fork:** current source PR
  https://github.com/Banemanz/DBZ3-Android-VITATEST/pull/1 .
  Local files `docs/renut/HOOKMAP_BUDOKAI.md`,
  `tools/renut/budokai_hook_map.py`, `tools/renut-shaders.sh`,
  `cmake/renut.cmake`, `app/src/main/cpp/renut/renut_glue.cpp`,
  `app/src/main/cpp/android_hooks.cpp`, `patches/renut/0200*`
  are the higher-level D3D bridge and offline shader inventory. Hookmap
  documents device layout and FNV guard over function prologues. Do not
  run an unguarded hook or assume foreign game addresses. The mod/texture
  subsystem already has pack support (TexturePacks.kt, upstream
  MODDING_README) but is not the right first bottleneck.
- **Original parent:** https://github.com/novapowers0/DBZ-Budokai-3-HD-Collection/tree/1dad0c628153ec9b68659a8cf26f6f28ee88e60f .
  Compare its `patches/rexglue-sdk/src/graphics` texture/render target
  caches, shader translator/memexport, and texture replacement seams.
- **ReXGlue:** https://github.com/rexglue/rexglue-sdk/tree/v0.10.0
  (pinned f5337cdc947ff6d4c4196737e2c807a48f2a1fc2; check exact `git rev-parse HEAD` when
  restoring). `src/graphics/pipeline/shader/translator.cpp`,
  `spirv_translator_{alu,fetch,rb}.cpp`,
  `src/graphics/pipeline/texture/cache.cpp`,
  `src/graphics/vulkan/{command_processor,render_target_cache,texture_cache}.cpp`.
  Semantics and resource ordering, not an ARM driver.
- **Vita3K:** https://github.com/Vita3K/Vita3K/tree/ba1e77e529da011638e421e5093e61e10361a08a .
  `vita3k/gxm/include/gxm/types.h` (GXP header and descriptors),
  `vita3k/shader/src/gxp_parser.cpp` (container19 / dependent sampler
  state), `spirv_recompiler.cpp` (iterator/query PA placement),
  `usse_translator_entry.cpp` (opcode bit diagrams),
  `translator/texture.cpp` (SMP F32 result, coord/state banks),
  `translator/alu.cpp` (VFRC = src1 - floor(src2)).
  Reimplement the observed ABI independently; no GPL source imported.
- **open-shacccg:** https://github.com/frangarcj/open-shacccg/tree/26da8ebc44717147d002c60d4a80cd6604aace7f .
  MIT compact writer and semantic ALU subset already vendored.
  `research/BACKEND_COVERAGE.md` distinguishes a prefetch pseudo-op
  from true fragment SMP. M43 extends local writer; don't overwrite it
  with upstream blindly. The project is not yet a complete compiler.
- **Independent public GXP evidence:** https://github.com/xmoezzz/siglus_rs/tree/88f9cee3c65061c90e42f3d39bbc4e804644903f
  under `crates/siglus_scene_vm/src/render/vita/shaders/gxp`, especially
  emote_f, plain_f and wipe_f. Read metadata/instruction fields for
  comparison; do not copy binary programs or game resources into ours.
  Confirmed per-sampler four scalar SA relocation words, base container
  19 and offset 2, F32 SMP 2D, WDF DRC0, iterator descriptor starts at
  interface+20. Emote uses multiple raw F32 interpolators.
- **SGX research:** https://github.com/The1TrueJoe/powervr_sgx/tree/56317ab9f26e60a8b6c17a1a29b2c3fffad783ea
  `docs/ISA.md` SMP/WDF, caution SGX545 evidence is not SGX543
  proof; cross-check with Vita fixtures. Supplemental SGX543
  https://scarletnx.github.io/manual/usse/ ; actual architecture
  docs/decoder semantics only, avoid treating speculative summaries as
  hardware measurements.
- **Melee Vita:** https://github.com/zm2283145/melee-Vita/tree/68f828b9099e863a353c18f74b28e91501c06b85 .
  `platforms/vita/game/gx_render.c` (GXM state epoch, compare-before-
  set, shader/texture state, framebuffer copy), `gxm_game.c` (native
  render queue, present and diagnostic-only GxmFinish), ROADMAP.md.
  Apply generic resource/state/fence patterns; GX/TEV semantics are
  not Xenos. Not a direct replacement for our shader compiler.
- **VitaSDK:** inspect pinned installed `psp2/gxm.h`,
  `psp2/kernel/sysmem.h`, `psp2/display.h` for exact signatures,
  compressed formats, memory budget API. libvita2d pinned
  a8f15ab09d5233f0a4e4ad0e8f6ade0da888cbed provides public basic GXP
  samples. libvita2d is reference, not the guest backend.
- **Community knowledge index:** https://github.com/Syscallh00k/PS-Vita-Ai-knowledge-Skills/tree/main .
  See M42 handoff audit: useful discovery map, not validated technical
  authority. Check SDK signatures and sources; no external skills or
  unverified snippets installed.

## M43 GPU ABI notes (avoid repeating reverse engineering)

- Preserve the vertex output Position + packed float2 TEXCOORD pairs.
  The fragment iterator's descriptor pointer is relative to the
  interface word at +16, points to +20. A 16-byte descriptor crosses the
  32-byte interface; for N records the final 4 bytes are serialized in
  the 8-byte extension. M42's additional record offsets were shifted
  by four bytes; correct both independent and dependent tiers.
- Raw F32 vec2 descriptors: input id i<<12, format/component count,
  size 0x10, texcoord query nibble 0xf; final descriptor bit 25 set.
  Independent F32 texture query: resource/texcoord i, size 0xc0,
  component info 0x30. PA count = 2*N or 4*N depending on tier.
- SMP: explicit F32 2D, implicit LOD, TEMP paired coordinate, SA
  texture-state bank, 4 consecutive *scalar* temp destination
  registers, DRC0; WDF 0xf920000000000000. Relocate source1 after the
  uniform constant count is known; source1 encoding is paired
  (state/2), destination is scalar. All four state layout entries
  exist per resource even if Vita3K only needs the base slot.
- Dedup distinct texture/filter/address state, not merely slot id.
  Stable immutable snapshots. Shader cache key includes GXP code and
  dimensions/sampler state; runtime constants aren't baked as GXP IDs.
- Range proof, uniform-only fold, register limits, supported ops, full
  coverage, no depth/alpha/blend/discard, patch check and sampled
  numerical oracle are separate gates. Never disable the oracle to
  make FPS look better. Pipeline rejection preserves prior target.
- New log `GPU GRAPH ... dependent_compiled= ... dependent_draws=`;
  `GPU SCANOUT PHASE ... avg_scene_us= ... avg_display_wait_us=`.
  This separates actual device execution from GXP generation and
  helps determine next resource/queue change.

## Private rebuild map

Pinned VitaSDK archive and ReXGlue v0.10.0 host CLI, source checkout,
libmspack/simde/FFmpeg submodules, libvita2d fixture revision.
Owner XEX only, no generated source/object in public tree.
`rexglue codegen dbz3_manifest.toml` in local isolated owner working
dir -> prepare_codegen.py -> instrument_codegen.py -> compile-generated-audit.sh
(45 ARMv7 object files, 17 explicit import traps in previous build).
`build-xma-codec.sh vita` pinned FFmpeg, then `build-probe.sh` with
VITA_LOCAL_AOT_OBJECT_DIR and VITA_XMA_FFMPEG. Keep the matching private
ELF/map for fault resolution; only VPK for emulator test. SFO
ATTRIBUTE2=12, VRTP00001. Host tests with VITA_REXSDK and VITA_HOT_OPT=3.
Check final ELF ARM hard-float and ZIP CRC, never claim emulator test
from host reference screenshots.

## M43 measured compiler coverage

Same owner-local corpus (74 decoded PS) and synthetic bindings: M42 14
emissions; M43 47, of which 32 emit actual SMP. With varying mask 1 and
four dynamically varying lanes, 51 emissions (10 dependent), including
the sole nine-fetch plan (1/1 with actual SMP). These are host compiler
measurements; runtime numerical parity and device execution are distinct.
Normal-binding remaining rejects: 15 coverage/state/query, 12 log2
exceptional/unproven range. Extend by family with numerical tests, not
by suppressing rejections. Do not mistake the 74-count re-audit for the
previously reported 72-input subset.

## M50 higher-level D3D boundary + audio

The Android fork's `docs/renut/HOOKMAP_BUDOKAI.md` and
`tools/renut/budokai_hook_map.py` are the SDK role index. Read
[M50_D3D_AUDIO_AND_RETIREMENT.md](M50_D3D_AUDIO_AND_RETIREMENT.md) before
changing guest fence or resource lifetime logic. Owner-only scheduled
entry hook overlay: `tools/vita/instrument_d3d.py`,
`tools/vita/compile-d3d-hooks.sh`; source-only roles and runtime hook
logic in `vita/src/local_aot.cpp`. `vita/include/vita_recomp/d3d_fence.hpp`
is unsigned fence arithmetic. `audio_transport.cpp` is native PCM
conversion/mix; `xma_device.cpp` and `xma_bitcopy.hpp` retain checked
packet/ring state and use byte-granular extraction. Pinned ReXGlue
`src/graphics/command_processor.cpp` context-zero and
INVALIDATE_STATE are non-completion commands; actual observable fences
remain strict. Advance the D3D boundary only after checking role counts
and native resource ownership (GPU-to-GPU resolves before CPU visibility).

## M56 hardware-measurement and ownership index
See [M56](M56_MASKED_NATIVE_EDRAM_AND_HARDWARE_BENCH.md) for M55 trace,
bounded masked EDRAM projections (edram.cpp), certified GXM graph
flight queue and direct texture swizzles (gxm_renderer.cpp), benchmark
build command, pinned reference repositories and current host limitations.
The native benchmark ID VRTB00001 is independent of private title AOT.

## M58 native channel and grid index
Read [M58](M58_NATIVE_CHANNEL_AND_PHYSICAL_GRIDS.md) first for M57 trace
at 2,640 frames, PSP-MIPS compatibility research, channel-swizzled graph
emission and physical grid remaps, actual GXM benchmark and pressure mode.
Files: render_core.hpp (deferred view metadata), native_graph.cpp
(shader selection/cache/challenge), edram.cpp (physical sample mapping,
transition signatures), gxm_renderer.cpp (device certification and binding),
vita_benchmark.cpp (real kernel memory reservation). Compare per-frame
counter deltas; exact native device parity and FPS still unmeasured.

## M59.1 hot-path index
[Trace-selected compiler, audio, preview route](M59.1_PROFILED_AOT_AUDIO_AND_GPU_PREVIEW.md):
`tools/vita/profile_aot.py`, `compile-profile-aot.sh` (private outputs),
`audio_transport.cpp`, `xma_pcm.hpp`, `xma_device.cpp`,
`kernel_abi.cpp`, `gxm_renderer.cpp` (reduced native scratch),
`render_core.cpp`, `xenos_draw.cpp` (bounded larger LRU).

- [M68 Native movie and ARMv7 batch](M68_NATIVE_MOVIE_AND_ARMV7_BATCH.md)

- [M69 Exact graph replay and ring mode 2](M69_EXACT_GRAPH_REPLAY_AND_RING_MODE2.md)

- [M70 Broad native runtime pass](M70_BROAD_NATIVE_RUNTIME_PASS.md)

**M71:** [M71_NATIVE_COLOR_AND_AVC_HANDOFF.md](M71_NATIVE_COLOR_AND_AVC_HANDOFF.md) — parity-gated GPU point expansion or lazy full-plane logical color lease, integer-scale fused scanout, vertex direct-uniform dependency cache, hot import and SDK blocker windows, local AVC/AAC conversion and native NV12 playback route, owner-local lifecycle candidate analysis. Longer M70 trace exposes large color handoff traffic and a late unresolved GPU memory-equality wait. Actual guest cinematic lifecycle and player-model correctness remain open.

- [M72 Virtual preview color and automatic movies](M72_VIRTUAL_COLOR_AND_AUTOMATIC_MOVIES.md)

- [M73 Batch ARMv7 memory and cinema I/O](M73_BATCH_MEMORY_AND_CINEMA_IO.md) — full generated memory-loop rewrite; ordinary clean/frontier KickOff wrapper; bounded SFD read-ahead and stack witnesses; duplicate scanout cadence.

- [M81 Turbo color and reusable native vertex templates](M81_TURBO_COLOR_AND_NATIVE_VERTEX_TEMPLATES.md) — M80 trace's actual nine-dependent-read class, explicit Turbo16 screen-effect removal, compact detached color/representative MSAA, exact composed color roots and live-uniform native vertex templates; full Linux differential and ARM package receipts. M80 AOT cache unchanged.

- [M82 Native compact ownership and scanout](M82_NATIVE_COMPACT_OWNERSHIP_AND_SCANOUT.md) — dedicated compact producer residency, scoped swap/coherency submission, native display mailbox, Turbo native intro default; M81 trace admission proof and short diagnostic smoke-test instructions.
