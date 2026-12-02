# M45 — native execution, presentation transport and test acceleration

## What M44 actually established

Owner trace, frames 1–240 (2026-11-30):
- Independent point ABI: all 49 read pixels zero; dependent point ABI:
  all 49 exact. Independent linear: max RGB difference 3; dependent linear:
  max 5 on three pixels, max alpha 1. A patch event alone is not proof of
  execution. The dependent point result is actual evidence.
- The title's large nine-fetch program emitted and patched (one sampler,
  two varying pairs, 16 float constants, 26 TEMP pairs, 2796 byte GXP).
  Three flat/transparent-black samples matched. The fourth, opaque black,
  was all-zero actual versus FF000000 reference; 49 alpha-only errors.
  M44 permanently blacklisted that pipeline. At frame 150, 75 attempts,
  75 compilations, only 3 successful native graph draws.
- 72 expensive CPU draws consumed 71,719,836 us cumulatively. Frame 120
  wall 1,697,670 us, submit 1,124,943 us, draw prep 168,854 us, scanout
  184,339 us (timers overlap). Even frame 240 without new CPU graph draws
  had 288,872 us wall; scanout 174,546 us of which ~166,482 us was the
  final GXM scene. Work targets both costs independently.
- No proof yet of title-menu correctness, game speed, sound, or resolution
  of M41's allocation exhaustion. Never label host tests as Vita results.

## Changes in M45

1. **GXP dependent sampling and validation.** Four-register SMP destinations
   aligned to vec4 (two aligned TEMP pairs); this avoids split stores across
   the pinned emulator's vec4 register boundary. Existing instruction
   encoder, bounds, oracle, and full-coverage restrictions stay in place.
   Runtime ABI probes now exercise a separate nine-dependent-query,
   larger-constant and register-pressure synthetic graph for point and linear.
   CPU-memory sentinel plus a distinct known-good fixed-color clear in the
   same GXM candidate scene distinguish stale readback from absent generated
   coverage and actual zero output. A mismatching candidate never becomes
   authoritative. Patch errors remain terminal; numerical failure backs off
   1, 2, 4, 8, 16, at most 30 uses and rechecks a later resource generation.
   Flat reference output still cannot certify a shader. Point tolerances
   remain 2 per channel; linear RGB tolerance 5 covers the observed sampler
   precision discrepancy, alpha still 2. Reject nondiverse native output
   when the reference is diverse. This is bounded approximate GPU rounding,
   not permission to ignore shader errors.
2. **Presentation transport.** Unscaled CPU-owned RGBA scanout goes directly
   into a dedicated pair of retired CDRAM-preferred display buffers using
   exact point pixel-center mapping, precomputed horizontal indices and bulk
   copies for replicated source rows. Immutable repeated image identity
   reuses the presented buffer. This avoids uploading a full source texture,
   a separate draw, sceGxmFinish, surface readback and associated waits.
   Nonstandard scaler transforms still use GXM, and allocation/presentation
   errors fall back to the previous path. Separate buffers avoid native
   surface-cache aliasing. No game fragment moved from GPU onto CPU. Logs:
   GPU SCANOUT DIRECT and GPU SCANOUT PHASE direct/repeat counters.
3. **Software safety net.** A node-major 16-fragment evaluator uses four
   NEON/SSE 4-wide vectors per node dispatch, preserving the sample callback
   order per fragment, ordered comparisons, Xenos zero-product and flush
   semantics, and per-lane export predicates. Only existing validated,
   discard-free, depth/stencil-always covered triangles use it. The scalar
   evaluator remains authoritative and handles uncovered/edge cases. Runtime
   differential validation now covers all sixteen lanes.
4. **Explicit testing-only preview.** Full-quality build defaults to factor
   0; separately labeled private Preview4 defaults to 4. Source build
   option VITA_LOCAL_POSTFX_PREVIEW is accepted only with local AOT objects.
   File ux0:data/vita-recomp-probe/fast_postfx.txt containing 0 overrides
   to exact, or 2/4/8 chooses another factor. It only applies AFTER native
   rejection, and only for proven fully covering, opaque, depth-free,
   discard-free textured post-process draws. Factor 4 evaluates 160x120
   rather than 640x480 (1/16 pixel count) and upsamples using native GXM;
   this is not a 16x measured frame-rate gain or an exact rendering mode.
   Full native color metadata is marked rather than replaying it. Geometry,
   stencil/depth, partial blend, and general gameplay shaders retain exact
   fallback; GPU graph success takes precedence in both builds.

## Primary local/reference source map

- Vita3K pinned source: shader/src/translator/texture.cpp (SMP F32 operand
  decode and store); shader/src/usse_utilities.cpp store() (aligned vec4
  fast path vs cross-boundary stores); shader/src/spirv_recompiler.cpp
  REG_TEMP_COUNT=80 scalar, SA/PA=128; shader/src/gxp_parser.cpp default
  uniform array and dependent sampler offset; modules/SceGxm/SceGxm.cpp
  sceGxmSetUniformDataF, default uniform reservation and draw; modules/
  SceDisplay/SceDisplay.cpp _sceDisplaySetFrameBuf.
- Vita repo: vita/src/native_graph.cpp Compiler, allocate_sample, dependent_graph;
  vita/src/gxm_renderer.cpp Renderer::submit_graph, probe_graph_abi,
  present_image, GxmBackend::submit, Impl::preview_factor.
  vita/src/render_core.cpp scanout_point, validate_fragment, raster.
  vita/src/xenos_program.cpp evaluate_fragment_batch.
  vita/tests/test_native_graph_machine.cpp and test_loader.cpp.
- References already pinned in VITA_ARCHITECTURE_INDEX.md: do not
  rediscover Android Vulkan, Renut, ReXGlue, Vita3K, open-shacccg, libvita2d
  or hardware budgets each turn. M45 uses their actual source rather than
  speculative new interfaces. No Android or game-specific data changed.

## Test gates before next engineering pass

- On Vita3K, first test Preview4 to get a usable trace; verify
  GPU APPROXIMATE POSTFX PREVIEW factor=4. Test exact separately or file 0.
  Collect through the title menu and an in-game frame if possible.
- Compare wall/submit/draw/resolve/scanout/wait from matched frame intervals.
  GPU GRAPH ABI PROBE stress=1, GRAPH PARITY cpu_sentinel/gpu_sentinel,
  GPU GRAPH dependent_draws, GPU HYBRID preview_draws/time, CPU totals and
  native totals tell whether improvement is real. CPU sentinel suggests no
  synchronized surface update; GPU sentinel indicates clear ran but graph
  coverage did not. Both zero plus large reference error suggests real
  output/association error. Do not assume a sentinel is a complete proof.
- If stress probe succeeds but title graph fails, capture privately a
  sanitized bounded native graph packet and corresponding exact inputs for
  an offline Vita3K SPIR-V translation differential, not another guessed
  register tweak. Never publish private generated shaders or assets.
- If direct presentation count stays zero, game uses SCAL transform.
  Implement exact bounded native transfer or separable presentation scaler
  only after verifying transform, clipping and filtering; don't simply
  disable the guest scaler. Next major targets are GPU vertex programs and
  ownership/fence batching; draw prep and waits still separately significant.
- On physical Vita do not extrapolate Vita3K synchronization costs, use
  native profiling and memory budgets. Build through tools/vita/build-probe.sh
  and test-host.sh. Private AOT objects were reused, runtime objects rebuilt
  for changed implementation files, exact/preview variants independently
  linked and packed. Public PR contains only source/test/docs.

## Local verification

- Linux loader/graphics tests: 701/701 passed (including scanout mapping and pitch padding).
- Runtime tests: 291/291 passed.
- GXP machine: 512 independent + 512 dependent nine-query differential cases; 1024 wide SIMD vs scalar pixels; SMP vec4 alignment and TEMP bounds.
- Both private VPK archives passed CRC and required file checks; exact ELF is ARMv7 hard-float EABI. No emulator execution performed here.
