# M62 — reusable ARMv7 memory transactions, native GXM completions, shader packing
Date: 2026-12-01. Continues M61. Source-only Vita branch; private owner inputs,
generated title source/objects, logs, and VPKs stay outside git.

## Latest M61 evidence (extended owner capture)
Capture reached present 3750; no actual crash was recorded. It does not
establish successful gameplay, correct meshes, or emulator real FPS. At
present 570 M60 average app wall 168889 us vs M61 171661 us: no same-phase
speedup demonstrated. Later M61 native path had 44831 native and zero CPU
draws at 2760. The first unsupported shape at approximately that transition
is one-sampler textured geometry, 18 indices/vertices, blend/depth-write;
then reason=2 (nonuniform CPU depth) starts rejecting otherwise native
geometry. Later captures include 780 indices/154 vertices and color mask=7,
depth=3/write=1, predicated 9-op shader; subsequent reason=2 draws are
6-index textured draws. Do not dismiss this as shader compilation alone:
depth ownership causes a cascading hybrid fallback.

Final 3750 counters: native_draws=75893 cpu_draws=3440 unsupported=637
depth_rejects=2803. Last 30: draw=538680 us submit=401616 us resolve=6311 us
scanout=9911 us wall=674390 us wait=41875 us. Stage scopes overlap; don't sum.
decode_delta=0 despite high draw latency. Earlier accumulated decodes=35377,
evictions=35340; 37 entries charging 20168704 bytes. Canonical matches=32371,
raw bytes avoided=931921792 (cumulative). This shows scan/cache churn in an
earlier phase, then rendering fallback even without decode churn.
GXM scene waits=18057, grid restores=3350/4101806080 bytes, native CPU copies
719/503808000 bytes, direct scanout=3750. Feedback gates all zero. Compact
ingest exercised 32 bindings, zero misses, but mask=0; failed equivalence,
do not force enable. XMA decode calls=119/67305 us and work=845/120663 us
cumulative; underruns=144133. Audio decode itself isn't the main cost
in this capture. Keep investigating producer starvation, but don't infer
sound playback is causal. No measurement of M62 on the device yet.

## 1. Whole-AOT compiler reinforcement
tools/vita/optimize_armv7_aot.py detects >=3 consecutive ordinary memory
operations on one unchanged GPR base with literal signed offsets, 8/16/32/64
bit access widths. No crossing bases writes, calls, labels, unsupported
expressions, checked memory/observer calls or control flow. AotWindow in
guest_memory.hpp does one nonobserving proof of a single ordinary RAM page,
full range and permissions with wrap/alias/device/deferred observer
conditions. Fast path performs existing endian-correct accessors directly
on the checked page; slow path is the original sequence in original order,
including partial effects if later access faults. Do not extend across
side effects or change mapping generations during a window.

Owner-local corpus: 45 units, 11626 functions, 4002 windows / 16327 accesses,
12325 *potential* avoided translations (static, not dynamic trace).
All 45 units cross-compiled Cortex-A9 ARMv7 with exact symbol inventories
against M60; aggregate text 14366655 -> 14426499 bytes (+59844 / 0.42%),
initialized data/BSS unchanged. Grammar hardening produced identical
transformed corpus. No generated source or symbol dumps committed.
M60 integer CR/rotate normalization remains enabled.

## 2. GXM completion and resource ownership
completion_fence.hpp: bounded three-slot exact stamped fragment generations.
Volatile mapped notifications, release/acquire fences, generation equality
not >= (stale slots cannot retire new generation). GXM startup trial:
8 distinct raw framebuffer patterns across 64x64 and 640x480, read every
pixel after notification without a prior finish, poll bounded by 100 x
500 us/scene, authoritative finish for cleanup. On failure, retain the
serial finish path, including previous feedback/readback gates.
GXM renderer: finish_pending retires without full drain when all pending
slots proved complete, otherwise finish. observe_completed may permit a
named generation's scoped immutable read or texture binding; all flight
leases remain pinned until retirement. Direct scanout/alias observations
avoid draining unrelated work where safely possible. Never assume same-
or cross-scene feedback safe unless its separate existing gate proves it.
GPU FRAGMENT NOTIFY enabled issued retired fallback scoped scanout_scoped
reported; gate log records checked patterns/timeouts/mismatches.
Asset-free benchmark compares seven full-finish vs seven gated completion
cases, fresh 640x480 generations, whole mapped image oracle, median/p95,
terminal wait and counts of actual full finishes/retirement. Hardware
notification support and benefit remain unverified; emulator can signal
incorrectly, hence certification and bounded fallback.

## 3. Xbox shader compiler
native_graph.cpp: separate scalar lanes within temporary pairs; independent
scalars share a pair. VCOMP destinations retain full pairs, SMP uses two
aligned pairs; active intervals and masks prevent any overlap. Legacy
allocator retained, distinct variant/cache keys and device challenges.
Range-proven truncation for known-sign bounded operands, preserving
mixed-sign fallback; guarded multiplies only when sentinel cannot be
reached. No approximation enabled for exact title builds.
xenos_program.cpp: decoded native uniform read dependencies from raw
operands, special scalar constant-pair and clause boolean reads.
Relative address or manually constructed/unknown program conservatively
keys full bank. NativeGraphCache keys exact bits of referenced uniforms,
not unrelated constant changes. Relevant mutation still invalidates.

Owner-local 74 pixel shader audit, unchanged synthetic full-screen inputs:
baseline/new native 46/47, dependent 31/32, sum declared TEMP pairs
884/768, peak 40/36. Dynamic-input profile 51/51, dependent 10/10,
sum 476/400, peak 40/34, code bytes 34184/34184. These are offline
translation/pressure metrics, not GPU timing/actual title correctness.
tools/vita/audit-native-graph.cpp prints aggregate TEMP/instruction counts;
audit only local owner decoded image, do not publish shader data.

## Tests / build
tools/vita/test-host.sh runs new test_aot_windows.cpp (65,536 randomized
ordinary RAM memory windows; 65,115 fast / 421 fallback, cross-page,
permissions, wrap, alias, endian, deferred observer) and completion model
20,095 reverse-order transitions plus 10,000 stale/retired checks.
Python differential test_armv7_aot.py compiles actual generated windows
with original fallback, 32,768 comparisons including failed preflight
partial-effect parity, and 524,288 existing integer checks.
Native graph machine: new 2,048 differentials, 40 live scalars fit 26 pairs
where legacy allocator rejects; sample shader 12 -> 10 pairs; existing
1024 independent/dependent comparisons plus M58 channel and M45 wide
fallback 1024 each. Loader checks static dependency on decoded program,
irrelevant uniform mutation keeps cached variant, relevant mutation
invalidates. Native kernel/loader 295/295, 783/783; existing replay,
deferred EDRAM and ring suites retained. See terminal/full local run for
additional tests. Source-only reproducibility: use documented M60
build-armv7-aot.sh and build-probe.sh with owner-local AOT input; no title
assets required by test-host.sh or benchmark. Pinned dependencies and
upstream references unchanged; see architecture index and M60/M61.

## Next substantial pass (evidence-driven)
1. Nonuniform depth handoff is now the primary graphics blocker. Develop
   exact native depth/stencil seeding or retained depth ownership across
   hybrid transitions, test independent generated depth/mesh workloads
   (overlap, blend masks, compare functions, stencil, odd sizes, clipping).
   Compare all depth/color pixels and prove correct native restoration
   before enabling. Avoid blindly forcing native or discarding CPU writes.
2. Compile arbitrary masked/blended geometry without full CPU rasterization.
   Exercise the logged shape classes with asset-free generated vertices,
   predication, and one-sampler shaders; verify GPU and CPU results.
3. Bound scan pollution: cache admission based on reuse/stream classifier
   with exact immutable identity and no bigger memory budget; simulate
   long alternating 20 MiB pressure / changing same-address content.
4. Address 4+ GB native grid restore churn and thousands of scene waits
   using exact physical generation/subresource ownership. Evaluate M62
   notification counters and actual hardware benchmark before extending.
5. Continue AOT compiler batching: full-page/checkpoint aware register
   lifetime and protected MMIO paths, measure separately from GPU fallback.

Do not promise FPS/playability or remove exact fallback. Preview4 remains
optional reduced postprocessing, not exact rendering. Keep actual private
VPKs owner-only; github PR contains only runtime/compiler/tests/docs.
