# M60 — whole-AOT ARMv7 optimization, native dispatch, decoded shader issue

## Scope

M59.1 was profile-selected. M60 is an independent static pass over **every**
owner-generated scheduled recompilation unit, plus the native runtime. No
device trace or title-address list is needed by the compiler. Preserve the
owner's original source, generated symbol inventory, checkpoints and native
D3D entry hooks; do not upload game-derived sources or VPKs to GitHub.

### Latest owner evidence (M59.1)

Frame 810: rolling wall 173317 us (~5.77 presents/s), draw 67251 us,
submit 68732 us, wait 41758 us, 59 sync waits over 30 frames. Stage
timings overlap; don't add them. 2585 native draws, zero CPU draws, 810
graph draws cumulatively. The 22 texture decodes at frame 810 are
**cumulative**, not per-frame; no increment between frames 780 and 810.
New FRAME WINDOW delta counters remove this ambiguity. All 32 async
feedback trials had failed gates; preserve serial behavior rather than
force unsafe async. Independent graph queue gate passed.
XMA decoder work and decode counters stayed zero; 17k audio underruns
show starvation but do not establish decoder cost as the cause. No
alternating scanout hash in the sampled final 30-frame window; does not
disprove earlier flicker. These observations don't prove movie decoding
or audio is the primary bottleneck. The native GXM wait is material.
Compare like-for-like phases on actual Vita before claiming FPS gains.

## Pipeline: automated whole-AOT compile

`tools/vita/optimize_armv7_aot.py` recognizes a deliberately bounded
grammar of the pinned ReXGlue scheduled C++ emitter; comments/string
tokens are masked. It normalizes 64-bit replicated PPC word rotate-and-mask
assignments into a 32-bit rotate with the same low mask, using std::rotl
modulo 32. Only complete assignment RHS with <=32-bit mask is eligible.
It elides local CR materialization only when **every** lexical use is a
declaration or an integer compare immediately consumed by its own
eq/lt/gt (possibly inverted) branch. Casts retain explicit signedness and
width. Any escaping/multiconsumer/unsupported CR or intervening label,
statement or call prevents the rewrite. No guest arithmetic float mode,
memory, indirect call or scheduler checkpoint changes. Native D3D
hook overlays are applied before optimization with function/checkpoint
inventory checks. Original inputs stay unchanged; fresh output is atomically
published. This is a conservative normalization, not arbitrary C++ parsing.

`tools/vita/compile-armv7-aot.sh` compiles every generated init/recomp unit
with pinned GCC for Cortex-A9, NEON, hard float, -O2, no fast-math, no
FP contraction, no strict aliasing. Compare each object's guest-facing
defined symbols to the known-good previous unit. Atomic private cache;
failed compile or symbol diff does not publish it. Set VITA_AOT_OPT=s for
a size-oriented alternative, or 3 as an explicitly experimental tier.
No LTO/whole-program assumptions or blanket reassociation.

Example owner-local reproduction (paths are private, not required for CI):

```sh
export VITASDK=/path/to/pinned/vitasdk
export VITA_REXSDK=/path/to/rex-sdk
VITA_AUDIT_JOBS=6 VITA_AOT_OPT=2 tools/vita/compile-armv7-aot.sh \
  /private/scheduled /private/previous-objects /private/m60-armv7 \
  /private/m50-d3d
# Standard build-probe.sh with VITA_LOCAL_AOT_OBJECT_DIR=/private/m60-armv7/objects,
# VITA_REXSDK, VITA_GXM_SHADERS, VITA_XMA_FFMPEG and VITASDK as in M59.1.
# Separate Preview4 build: VITA_LOCAL_POSTFX_PREVIEW=4.
```

Actual report: 45 units, 11,626 functions, 9 hook units, 15,215 word
rotates, 17,817 branch pairs in 6,639 local CR fields; 3,310 other
matched fields retained. All 45 compiled and preserved symbol inventory.
Aggregate AOT object TEXT size 9,450,178 -> 14,366,655 bytes (4,916,477
extra, ~4.69 MiB, +52%); data/BSS unchanged. This is a real memory/cache
tradeoff. An isolated old/new rotate fixture compiled to identical
ror/bic on GCC; do not count source rewrite instances as saved cycles.
The whole-program -O2 rebuild and native bridge changes are distinct
from the peephole count. If memory/I-cache pressure grows, benchmark -Os
and compare actual image footprints.

## Native subsystem changes

- bridge.hpp: immutable sparse two-level exact-call index. Only occupied
  4 MiB region roots have 16,385 boundaries for 256-byte buckets; bounded
  <=8 linear search or binary fallback, precise align/missing handling.
  Validate before swapping on install/extend. Current title guest entry
  set needs ~64 KiB per occupied region plus top-level directory; two
  occupied regions ~128 KiB plus directory. Recompile all objects that
  include the changed bridge layout.
- kernel_abi.cpp: globally locking/native TLS and IRQL eligibility
  checks belong only to the existing blocking import ordinal set.
  Ordinary nonblocking imports retain PCR/thread validation; all eight
  blocking ordinals still reject raised IRQL/held global lock.
- xenos_program.hpp/cpp: decode validated vertex and fragment ALU issue
  metadata (sources, operand swizzles, opcodes, masks) once at program
  decode; CPU issue paths use cached descriptors, preserving runtime
  constant/address/predication state and paired vector/scalar behavior.
  Manually constructed uncached synthetic program still decodes on demand.
  This is not a new GPU opcode implementation or proof that models work.
- edram.cpp/hpp: frame window deltas for cumulative decode, resolve-hit
  and submission counters. Does not change graphics results or GXM fences.

## Independent validation

Full Linux host regression suite passed: kernel 295/295, loader 780/780,
1804 EDRAM, 40000 D3D ring transactions, native graph machine 1024
differentials, 35 native replay/blocker tests, 22 Python tests. New
compiler test executes 524288 compiled original-vs-transformed cases,
including all shifts, signed/unsigned 32/64 branches and checkpoint
hashes. New shader test 32768 bitwise original dynamic-vs-predecoded
vertex/fragment executions with separately checked descriptor fields.
New dispatch test 11868 exact entries + 500000 random comparisons;
median Linux binary 50061 us vs indexed 2731 us (~18.3x lookup-only).
Existing math, allocation, XMA transport/PCM suites also passed.
These results are synthetic Linux correctness and microbenchmark evidence,
not actual gameplay or physical Vita performance. Never use host timings
to assert Vita FPS.

## External architecture and next work

See VITA_ARCHITECTURE_INDEX.md and M57/M59 architecture docs. The pinned
MH3 Wii static-recomp reference at 93f167caadb46a7bd83351d65068b43ca0949f6e
contains valuable implementation discussions under docs/optimizations:
recompilation/flag-elision.md, translator-call-boundary.md,
cortex-a9-floating-point.md; cpu/native-function-ports.md,
flat-guest-memory.md; platforms/vita-tls-lookups.md;
rendering/presentation.md and scene-feedback.md. Study behavior, not
blindly transplant Wii ABI or memory layout. Xbox Xenon imports and
ReXGlue register context differ from Wii EABI. Do not require kubridge,
relax FPSCR behavior or assume callee-saved guest registers blindly.

Next static pass: construct guest CFG from generated labels/branches,
prove CR/XER liveness across blocks, prove register residency across
known call boundaries with explicit clobber/alias checks. Separate
native scalar/NEON replacements for verified matrix/vector helper
families with randomized bitwise tests. GPU priority: vertex instruction
lowering/skin/model input correctness and safe completion notifications
for EDRAM scene dependencies; preserve readback/alias gates. Video
priority: locate owner-generated decoder via static call graph and
separate decode, upload and frame cadence; XMA idle cannot explain
slow opening. Don't replace a proven serial path just because a
hardware preview is faster. Add source-side and synthetic tests first;
hardware test remains mandatory for final fidelity/performance.
