# M63 — mesh DMA, scan-resistant texture residency, conditional scalar execution
Date: 2026-12-01. Owner-local AOT and VPKs are private. The PR contains source,
synthetic fixtures and design notes only.

## Owner evidence and prioritization

The M61 extended capture stops on DRAW_INDX packet (opcode 0x22), a
473-element U16 triangle strip, 8-in-16 endian, address ending in binary 10.
The command processor rejected the address before calling the draw sink.
The pinned ReXGlue primitive processor aligns U16 DMA to 2 bytes and U32 to
4. The stale EDRAM failure string was not the actual cause. M63 relaxes
alignment in **both** packet validation and the underlying mapped span,
and reads exactly count * 2 bytes for ordinary U16 modes. The existing
8-in-32 and 16-in-32 exchange path remains dword aligned/padded; its
odd-count semantics deliberately remain conservative. The real model
scene itself is not yet verified.

M62 at 2430 presents: native hybrid 30,671 draws, zero CPU draws,
zero depth/profile rejects; draw 585325 us, submit 451930 us, resolve
169276 us, app wall 806630 us, wait 95297 us (some counters overlap).
40 fresh decodes per present for the last several 30-present windows:
1200 decodes and 1200 evictions, 33 live textures ~19.0 MB. The
notification oracle passes 8/8 but of 9,260 submissions only 546
retired via notifications, 8,706 used a finish fallback, zero scoped
readbacks/scanout. Do not infer that the firmware gate eliminated scene
serialization. This is an independently measured bottleneck from the
earlier M61 software/depth fallback phase. M62's final XMA counters are
unchanged across these slow windows (244 work, 42 decode, 30308 us decode,
63735 us work), while audio underruns grow. Audio timing may interact
with guest pacing; this capture does not demonstrate codec causality.

Title-screen screenshot shows an apparently missing UI background/layer
over previous title art. Texture compression, source alpha, channel masks,
depth/stencil, shader lowering and cross-scene color restore are all
plausible. Do not claim the specific layer is fixed without owner capture.

## Changes

* **PM4:** U16 halfword DMA, exact range, separate command decode rejection
  reason. Fixture replays 473 indices at the upper halfword with the end
  exactly at a page end, alongside the older dword-exchange fixture.
* **AOT:** extend checked single-page RAM windows over a bounded whitelist
  of pure integer register assignments, up to 12 per gap. Refuse memory,
  base mutation, calls, jumps, hooks, or other statements. Retain original
  ordered access fallback and register assignments. Over all 45 units /
  11,626 functions: 4,002 -> 5,880 windows, 16,327 -> 26,133 grouped memory
  sites, 12,325 -> 20,253 statically avoidable page walks; 7,440 bridging
  assignments. Static opportunities, not measured runtime page walks.
  Cortex-A9 ARMv7 hard-float NEON, O2, strict FP, symbol inventories checked.
* **Kernel:** move Enter/TryEnter/LeaveCriticalSection ahead of generic
  object/RTL dispatch. Checked 28-byte window, original per-access fallback
  for cross-page/deferred state, reacquire after a blocking scheduler wait.
  Preserve write order, ownership, recursion, and existing errors.
* **Textures:** bounded 12/20 MiB and 128 resident entries unchanged.
  Probation vs protected LRU, hot budget <=75% bytes and entries. Eviction
  history stores only 128 descriptor/sample stamps (no pixel storage).
  A recurring evicted texture may occupy unused protected space, not evict
  current hot content. A sampled stamp only affects admission, never hit
  validity: still check canonical pixels or exact visible input bytes.
  Preserve immutable generations on mutation and reclamation. This handles
  both one-shot scans and a repeated working set larger than the byte cap.
* **Shader execution:** backwards scalar-previous liveness, conditional
  flow joins, side effects and operands retained; skip dead PS operations
  and only resolve sources actually read. Interpreter dynamic-decode
  path remains independent oracle. Depth-only no-kill/no-alpha-test
  programmable draws lower without fragment evaluation; retain positive W,
  viewport and depth clamp restriction. Masked exports require source alpha
  only when enabled RGB equations observe it; MIN/MAX ignore factors.
* **GXM:** exact, bounded rectangle reconstruction of nonuniform depth and
  stencil. Select a common clear pair then merge equal horizontal/vertical
  runs, group by stencil, emit color-disabled depth/stencil geometry before
  ordinary native draw. 4096 rectangle limit and standard vertex/index
  budgets; reject high entropy/nonfinite planes. New gate must compare
  actual GXM images through two dimensions, successive draw scenes,
  partial color coverage and force-loaded depth. Only enabled after 4/4
  readback checks. Does not eliminate the CPU metadata raster or solve
  arbitrary smooth model depth. GXM D24 quantization remains a real device
  constraint, not a proof of arbitrary floating-point equivalence.
* **UI diagnostics:** independent 65x49 destination alpha, scoped scissor,
  RGB/alpha lane mask, source-alpha blending and cross-scene restore probe;
  records blend and untouched-lane mismatches, does not speculate about
  the specific title layer. SDK mask numbering checked (A,R,G,B).

## Testing and next priorities

Host tests use authored geometry, shader words and memory, never title
assets. AOT synthetic compiler tests cover interleaved pure register work,
overflow, RAM window fallbacks and legacy CR scheduling. Shader differential
fixtures compare decoded and dynamic execution, including conditional
PS chains. Test both scan resistance and over-budget cyclic admission.
Native depth host fixture compares color, every depth/stencil value
(with float tolerance), subsequent tests and high-entropy fallback.
Record actual M63 startup gates and same-phase 30-present intervals:
GPU LAYER RESTORE PROBE, GPU DEPTH SEED PROBE, GPU NATIVE DEPTH SEED,
GPU TEX WORKING SET hot_hits, GPU FRAGMENT NOTIFY, CPU/native counters.
Next major architectural target: queue multiple genuinely independent
immutable GPU scenes with per-flight vertex/index/uniform streams and
attachment ownership. A notification alone cannot authorize reuse of a
single shared command/geometry stream. Preserve alias and read-after-write
semantics. Prefer removal of copies/restores and repeated metadata over
unsafe suppression of waits. The opening video problem remains a
separate pacing, decode, upload and scene-cost investigation.

Private rebuild paths: reuse M60 scheduled corpus as input to
tools/vita/compile-armv7-aot.sh with M62 object audit base. For exact
build supply pinned VITASDK, ReXGlue, generic libvita2d shaders, private
owner-local AOT and local FFmpeg codec. Preview4 remains explicitly
approximate; benchmark excludes title data and codec. See M62 handoff.

## Verified result

* ARMv7 recompilation: all 45 object units (44 recomp plus init) pass the
  audited exported-symbol comparison against M62.
* Linux runtime: 295/295, loader 797/797 in scalar and SIMDe-NEON.
  Python: 24/24. Shader execution: 32,768 bitwise differentials plus 1,024
  conditional scalar-previous chains. Existing fetch, resolve, audio,
  native backing, memory windows and dispatch fixtures pass.
* Protected 8 MiB working set survives 116 MiB of changing input;
  the independent 24 MiB cyclical fixture decodes 24 on each of the first
  two cycles, 9 on each later cycle; 66 total vs 96 for cyclic LRU
  without a protected set. 30 protected hits, exact content checked.
* Exact, Preview4 and asset-free native benchmark VPKs linked with ARM ELF
  EABI5 hard-float and passed archive CRC. No actual hardware or Vita3K
  runtime result asserted. Linux test run did not link a host FFmpeg
  decoder; private ARM builds retain the prior licensed native XMA codec.
