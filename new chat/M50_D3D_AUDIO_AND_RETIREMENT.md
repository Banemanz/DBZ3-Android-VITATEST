# M50 — SDK boundary hooks, batched audio and state-only retirement

## Evidence from M49 owner trace

At frame 570 graph draws matched all 181 graph attempts, with zero software
or reduced-resolution preview draws in the reported interval. Frame 481
resolve source was nonuniform (72/96 lit, 94 distinct samples). Later frames
511/541/571 also showed 72/96 lit and no sparse-black scanout phase counts.
This demonstrates nonblack source/scanout telemetry, not complete title
visual correctness. Retained GXM targets: 702 reuses, 59 allocations,
122 certified slots primed at frame 480 (M48: 933), no slot failures.
Loading-stage timings 57–70 ms wall, approximately 16 ms draw, 6 ms resolve
versus prior 101–122 ms wall. Later movie/title-stage frame windows 382–409
ms wall, 52–53 ms draw, 98–116 ms submit, 202–210 ms explicit wait, 3 waits
per frame. These software logged windows are not Vita3K title-bar FPS.
Audio: 1328 submitted, 165 nonzero, 1126 mixed, 17203 underruns at frame
573. Underruns can be *caused by* guest/GPU stalls; they do not establish
XMA as the dominant wall-time cost.

## Architecture changes

- **D3D interception:** local scheduled C++ entry probes for 12 named
  SDK boundaries from the fork's reviewed `docs/renut/HOOKMAP_BUDOKAI.md`.
  This covers direct calls as well as function-table dispatch. Rebuild just
  9 of 45 owner-generated TUs. Source-only generator never stores guest
  bodies. Activation is scoped to the exact SHA-256 verified US B3 image,
  after imports bind and before entry. Scheduler checkpoints still execute.
- **Fence actions:** unsigned wrap-safe issued/tag/completed comparison.
  BlockOnFence returns early for zero or already completed tag. Fence
  query replaces the import/device lookup and arithmetic for non-current
  issued tags. Current issued tag may trigger SDK KickOff, so it falls
  through. Pending BlockOnFence also falls through; never fabricate fence
  completion or skip IRQ/wait. Unknown/malformed guest pointer falls back.
  Hook metadata: XDK 21119 device layout, completion at +11024, issued
  +11036. The process-type slot selection agrees with the existing
  generated path and KernelAbi KeGetCurrentProcessType implementation.
  Do not consider DrawIndexed, Swap or Resolve native replacements yet:
  they are counted at entry and execute their original implementations.
- **PM4 state-only barriers:** context zero and pointer invalidation no
  longer force full GPU completion. Immutable draw snapshots and validated
  texture contents mean there is no native pointer cache to invalidate.
  ReXGlue v0.10 command_processor.cpp treats both as state-only/no-op.
  Actual scratch writeback, cache coherence status, timestamp events,
  idle waits, IRQs, DMA resolves, presentation remain ordered.
- **GXM:** stage only necessary frame arrays, lazily allocate CPU replay,
  avoid redundant texture-vector copies. Try proven full uniform depth
  only before grouping mixed color/depth batches; unsuccessful proof
  preserves original grouping. Native depth invalidation/reseeding follows
  existing metadata rules.
- **Audio:** one checked 6144-byte planar sample snapshot instead of 1280
  guest memory loads; Cortex-A9 NEON endian conversion, NaN/Inf handling,
  Lo/Ro stereo fold and exact ties-away quantization; scalar reference
  remains on hosts. Single-client and underrun mix avoid accumulation;
  multi-client mixes after releasing queue mutex and saturate once.
- **XMA:** MSB-first byte extraction, validate/cache continuation once,
  copy contiguous decoded ring segments in bulk; no decoder format,
  alignment delay, padding or PCM quality changes.

## Validation and rebuild

Source tests: `python3 -m unittest discover -s vita/tests -p test_codegen.py`.
Host focused audio:
```
g++ -std=c++23 -O3 -ffp-contract=off -pthread -Wall -Wextra -Werror -I vita/include \
  vita/tests/test_audio_fastpaths.cpp vita/src/audio_transport.cpp vita/src/guest_memory.cpp -o /tmp/vita-audio
/tmp/vita-audio
```
512 randomized planar buffers (262144 output samples), 20000 two-span
MSB bit-copy tests including boundary crossings, fence rollover and
multi-client clipping passed. Host measured 1.66x PCM conversion and
7.34x XMA assembly against old algorithms (isolated, not whole-title
performance). ARM NEON compiled but must still be tested on Vita3K.
Linux full runtime 291/291 and loader 728/728, graph 512 independent,
512 dependent and 1024 wide fallback comparisons. 12 Python tests.

Private AOT rebuild from owner-local scheduled source and existing
matching pinned AOT cache:
```
VITA_AUDIT_JOBS=4 tools/vita/compile-d3d-hooks.sh <scheduled-dir> <m49-object-dir> <new-private-object-dir>
```
Then use this complete new private object dir in existing
`VITA_LOCAL_AOT_OBJECT_DIR` build-probe path. Keep the exact executable
hash, pinned SDK, generated scheduler instrumentation, ARM ABI and flags
the same. Do not mix different game/SDK object sets. 12 hooks across 9
TUs verified, original source and objects untouched. No private AOT or
game bytes in git.

## Next owner checks / next engineering pass

- New `D3D HOOK block=fast/total query=fast/total draw=... swap=...
  resolve=... kickoff=... sync=... begin=... ring=... inline=... blocker=...
  clear=...` counters. Capture through actual title and in-game attempt.
- Compare `GPU STAGES` wait/submit/draw, `GPU UNIFORM DEPTH` elided
  scenes and scanout even/odd counts with M49. Confirm opening movie/
  green loading screen/title correctness. Watch bad_alloc and memory
  backing. Check audible output and underrun/nonzero rate.
- Next large bypass: route the *observed* high-level D3D draw/resolve/
  swap boundaries through a resource lifetime and state snapshot layer,
  native vertex shader lowering and GPU-resident resolves. Explicit
  fences need dependency-accurate retirement; do not invent completed
  tags or bypass physical RAM writes still observed by guest code.
- Measure audio decode vs callback/scheduler vs GPU stall before trying
  async XMA. Current decoder accesses guest contexts and DMA synchronously;
  only immutable copied packets can move across a native worker boundary.
