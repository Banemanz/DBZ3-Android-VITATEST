# M55 — physical tile ownership, resolve views, and logical PM4 events

## Owner trace and actual bottleneck

M54 Preview4 trace dated 2026-12-01, through guest frame 990:
- 668/668 dependent graph draws ran on native GPU; zero CPU draws;
  14 validation draws and two successful challenge passes. Graph timing
  1,767,315 us cumulative (~2.65 ms per accepted graph, not frame time).
- Frame 990 rolling average wall 377,203 us, draw 141,496, submit
  101,341, resolve 97,611, scanout 11,769 and explicit wait 203,139 us.
  These timers overlap. Not a measured physical Vita FPS.
- 1,726 EDRAM projections materialized, zero retained, zero exact-layout
  hits or replacements: M54's archive is being defeated by aliasing/clear.
- 1,733 exported native image CPU copies (1,217,126,400 bytes); 737
  shadow handoffs/seed crossings. 3,065 scene finishes; 391 parked retirements.
- 1,980 guest resolve projections installed, 990 materialized, 988
  replaced, 1,978 hits. The old bytes counter is logical installation
  volume, not actual packed bytes. Two live ranges at frame 990.
- 63 readback-primed slots. 97 display submissions and 893 unchanged
  repeats at frame 990. Audio has underruns but is not the measured
  dominant graphics bottleneck.

This is not a shader-compilation problem in this observed segment anymore.
It is physical ownership and serial pipeline work. The user has paused
routine emulator testing; build exact and Preview4 private artifacts
with the same private AOT objects (no title-specific data in public PR).

## Changes

1. **Physical tile journal.** EDRAM projection entries retain a bitset
   of live 80x16 physical tiles. Logical targets may change pitch, dimensions,
   or sample layout without eagerly reading a previous image. If every
   projected lane in an overlapping tile is superseded, its old owner is
   retired without pixel access, even across MSAA layouts. Partial edge
   overlaps first preserve the old covered/padding lanes. Untouched tiles
   keep their old owner. A full-mask full-tile clear replaces its previous
   owner directly, including color-as-depth aliases; masked/partial writes
   preserve old lanes. Eviction remains bounded by four resources and 8 MiB.
   A failed expansion keeps its uncompleted tile authoritative; allocation
   for a replacement precedes retiring any old data.
2. **Observation-driven plane restore.** New reference entries keep
   mismatched nonuniform color and depth backed by the physical journal
   until actual CPU observation, partial raster writes, stencil/depth
   dependencies or nonrepresentative samples require them. Exact complete
   color matches reuse the native image. Full color or depth/stencil clears
   retire stale state without reading it; otherwise preserve all samples.
   The reference path continues to represent sample 0, not claim hardware
   MSAA parity beyond the established representative-sample contract.
3. **Composed resolve fetch views.** For exact full 32x32 macro-tile RGBA8
   layouts, compose resolve endian/RB order with the complete fetch
   swizzle (lanes 0..3, zero, one). Matching composed identity returns the
   producer directly, even if descriptor keys differ. Other permutations
   use a lazy linear RGBA view, skipping tiled packing/decoding; at most
   two derived views cached. Actual alternate-view GXM upload may still
   need a CPU permutation; this is NOT yet native descriptor swizzle.
   No extension to partial/padded/unmatched extents. Swap validation and
   ABI check_read/check_write are mapping-only; actual raw/scalar reads,
   writes, protection changes/unmap still observe bytes as required.
   New stats separate CPU-read, CPU-write, mapping, eviction and flush
   causes, actual packed bytes and most recent address/key.
4. **Address-free PM4 events.** Pinned ReXGlue SDK
   src/graphics/command_processor.cpp ExecutePacketType3_EVENT_WRITE
   simply records initiator for one-word events. Native EDRAM sink now
   holds immutable draw batches across seven recognized address-free events
   (0,1,5,6,9,15,22), with no fabricated timestamp/query result. Actual
   memory-writing EVENT_WRITE_SHD, scratch writes, WAIT_FOR_IDLE, IRQ,
   coherence, swap, unsupported query events and other genuine fences
   keep prior completion ordering. Other sinks retain conservative default.
   This is distinct from overlapping independent GXM scenes: the renderer
   still has one pending scene and a real finish before mutable stream reuse.

## Independent verification

Linux C++23 O3 (warnings-as-errors), pinned context headers:
- loader/graphics/PM4 suite 735/735, runtime ABI 291/291.
- deferred guest/EDRAM suite 1511 checks; includes all resolve byte
  endians and representative alternate swizzles with independent eager
  decoder, metadata validation, physical sample lanes, partial tile
  ownership, padding, alias depth clear, retry, mask and bounded eviction.
- native graph machine: 512 independent + 512 dependent cases and 1024
  nine-query SIMD/scalar parity cases (unchanged compiler).
- 40 x 640x480 same-layout archive/rebind: eager 150848 us, projected
  11487 us, 49,152,000 logical bytes avoided.
- 80 alternating 4x320x240 and 1x640x480 physical grids: forced old
  expansion 60773 us, tile supersession 380 us, 18,960 tiles retired
  without observing old generations, final sample exact.
- 160 x 640x480 changing full-tile resolves: eager packing 34731 us,
  deferred publish/fetch 158 us; 159 replacements and exact final decode.
  These microbenchmarks compare narrowly defined host subsystem work,
  not Vita/whole game FPS. No emulator/hardware performance claim.
- ARMv7 Cortex-A9 NEON exact and Preview4 linked against existing private
  objects; zip structures validated. Public source retains no AOT blobs,
  executable data or game assets.

## External architecture index: sources

No verified Xbox360→Vita derivative of ReXGlue or XenonRecomp was found
in the public search. This is not proof of absence. Port references:
- https://github.com/hedge-dev/XenonRecomp — PPC→C++ translator, SIMD
  Everywhere ARM64 backend, native-call boundary options. ARMv7 still
  requires its own host memory and runtime implementation.
- https://github.com/rexglue/rexglue-sdk — pinned local SDK is the
  source of truth for original PM4 behavior, event enumeration
  (include/rex/graphics/xenos.h), native call and texture layouts.
- https://github.com/Grarak/mh3-wii/blob/main/docs/optimizations/README.md
  — closest verified architectural analogue: PowerPC Wii→native Vita.
  The port replaces GX, platform and many hot translated routines,
  not merely executes translated game code over an emulated GPU.
- https://github.com/Grarak/mh3-wii/blob/main/docs/optimizations/rendering/scene-feedback.md
  — GPU producer revisions for render-to-texture, no CPU transfers,
  actual read detection, target reuse after GPU retirement. Direct model
  for M52–M55. Xenos-specific physical sample/address mapping stays ours.
- https://github.com/Grarak/mh3-wii/blob/main/docs/optimizations/cpu/flat-guest-memory.md
  — demonstrates the benefit of eliminating software page lookups.
  Our A/C/E aliases, dynamic physical allocation and deferred observation
  must be handled explicitly before changing the PPC memory ABI.
- https://github.com/Grarak/mh3-wii/blob/main/docs/optimizations/threading/render-thread.md
  — producer/native render packet worker; reported Pi 5 49→145 game fps
  in its workload. Not a Vita performance estimate for this title.
- https://github.com/boomannotjeff/usm_vita — PC x86→Vita recompilation,
  high-level D3D9/DirectSound/input native layer. Not Xbox 360.
- https://github.com/0xl0cal/repentogxm — PC x86→Vita GXM adaptation;
  another high-level native subsystem reference.
- https://github.com/nimauria/Xenon-Recomp — independent Xbox 360
  runtime project, no confirmed playable title or Vita backend.
- https://github.com/Syscallh00k/PS-Vita-Ai-knowledge-Skills — community
  Vita knowledge index; verify technical claims against SDK headers,
  implementation and device evidence rather than treating generated
  skill guidance as a hardware specification.

## Next priority: reduce actual fences, then high-level native seams

Use GPU EDRAM TILES retired/expanded/color_restores/depth_restores,
GPU RESOLVE OBSERVERS read/write/map/evict/flush/packed_bytes/last/physical/key/views/identities/derived,
GPU EVENT ORDER address_free/while_pending, existing GPU SCENE OWNERSHIP,
and frame wall time. Compare with M54's 990-frame baseline. If materialization
still occurs, address attribution identifies whether CPU guest code,
incompatible fetch geometry, or resource-pressure eviction is responsible.

Next major pass: independent native scene stream/cache leases with a
bounded queue and explicit resource hazards; safe GPU-to-GPU feedback and
presentation (not notification-only assumptions). Then high-level D3D
submission and CPU hot function profiling; direct known-region PPC memory
access must preserve alias traps and exact guest semantics. Do not promise
full speed from a light original game: ARMv7 CPU cycles, physical memory,
GXM/SGX limitations, Xbox360 VMX and guest-specific D3D paths still matter.
