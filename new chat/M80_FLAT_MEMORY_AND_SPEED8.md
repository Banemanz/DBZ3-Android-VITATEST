# M80 — flat AOT memory translation and whole-pass Speed8 rendering

## Read this first

Owner asks for genuinely large native subsystem replacements, not another long
Vita3K playthrough after each revision. Earlier model crash (e.g. Goku) is
still unresolved. **Do not infer a playable frame rate or a crash fix from a
synthetic benchmark.** The private source-only PR is Banemanz/DBZ3-Android-
VITATEST #1 / vita/armv7-runtime. Original disc data, generated AOT source,
AOT objects and linked title builds must remain owner-local.

The NEW M79 trace is `Pasted text(20261202-104328).txt`, NOT the previous
10:20 file. Ends at 1,368 logical frames (118 heartbeat samples, final
723,693 imports, 23,614 yields), no observed explicit crash. M79 late native
D3D Begin continuation 3,283/3,283: substantial ABI replacement really
admitted. Whole Begin 0/3,283; 37,551/37,551 register and 6,566/6,566
constant native uploads. The bottleneck is not those remaining Begin bodies.
At frame 1,350: 938 presented / 412 repeated, 253,333 us renderer wall,
126,118 us draw / 188,217 submit / 95,842 resolve (overlap, don't sum),
5,316 us explicit waits across 30 frames. 1,350 approximate graph previews,
77,140,407 cumulative graph us, 795 three-plane draws, 2,151 detached
batches, 3,099 scene ownership waits. **Compact fixed attempts and draws
both ZERO.** 1,350 MSAA draws, 943 native physical-grid restores,
graph/fixed feedback and fixed queue failed their device gates. 2,700
deferred physical resolutions / 0 observed CPU reads, writes, or
materializations. Vertex plan zero, CPU draws zero; do not attribute the
movie bottleneck to software vertex rasterization. At 1,320 free USER
25,563,136 and CDRAM 54,788,096 bytes. Native plane memory and compact R8
ingest did improve, but don't imply sufficient frame rate. No guest movie
close or later character-model crash in the new trace.

## Updated external architectural study

- Grarak/mh3-wii, https://github.com/Grarak/mh3-wii/blob/main/docs/optimizations/README.md
  summarizes measured native replacement on real Cortex-A9 hardware: a
  separate frame-packet renderer; static material lowering; native mesh and
  skinning; logical step and audio; flat guest memory; hardware-compatible
  offline movie conversion. Its authors report Pi 5 render-thread overlap
  improving 49 to 145 logical fps for one scene. These are their measurements,
  **not** B3HD results.
- https://github.com/Grarak/mh3-wii/blob/main/docs/optimizations/cpu/flat-guest-memory.md
  describes fixed guest windows through the kubridge plugin. Wii MEM1/MEM2
  are fixed RAM ranges. Xbox 360 virtual allocations, physical aliases and
  deferred physical projections are not; blindly installing that mapping
  would violate our memory or introduce a new plugin dependency. Instead
  use flat tagged translation plus authoritative sparse ownership below.
- https://github.com/Grarak/mh3-wii/blob/main/docs/optimizations/recompilation/translator-call-boundary.md
  emphasizes register persistence across only proven ABI boundaries.
  Native math leaves, register-localization and independent native work
  queues are real future targets. Do not assume unknown Xbox ABI callees
  obey Wii EABI or concurrently access our current one-token scheduler.
- https://github.com/Grarak/mh3-wii/blob/main/docs/optimizations/assets/hardware-movie-decoding.md
  documents converting THP assets offline to a supported video codec before
  hardware playback. Our existing verified AVC/AAC path uses the same
  principle but original SFD native MPEG/ADX uses CPU decode; Vita hardware
  MPEG-2 decode is not established.
- https://github.com/Grarak/mh3-wii/blob/main/docs/optimizations/threading/render-thread.md
  explains immutable frame packets and render separation. Actual native
  full-frame queueing requires guest fence/readback/resolve ownership
  proofs; do not force the failed feedback queue gates.
- https://github.com/redluigi323/Wiitacompiled documents separate workers,
  streaming GPU vertex rings, native NEON SDK/model routines, and its own
  32-bit compact guest memory. Independently reimplemented concepts, no
  GPL code taken into this repo.

## One broad pass of implemented changes

1. **Flat direct translation plane.** Each 4 KiB VPN indexes one tagged
   host page pointer in a dense 1,048,576-entry map; no sparse-directory
   walk or missing-directory branch on the scalar AOT RAM path. Sparse
   block/alias tables stay authoritative for ownership and slow paths.
   Every commit, alias, unmap, protection change, deferred trap and
   deferred materialization publishes the same tag to the flat plane.
   Cross-page, protected, MMIO, unmapped and deferred accesses retain exact
   checked semantics. This costs 4 MiB additional metadata on ARMv7
   (8 MiB on 64-bit Linux); explicitly reported. No extra game RAM or
   plugin demanded. Every AOT unit and runtime translation unit must
   be recompiled for the changed GuestMemory/Execution layout.
2. **Speed8 whole-pass elimination.** Optional preview factor 8 omits a
   full-size, depth-independent, opaque, no-discard, fully covering
   two-triangle screen-space neighborhood effect when every sample reads
   the same immutable source, its bounded coordinate expression stays
   within eight source texels of identity, the source is exact size or
   integer-scalable, and RGB depends on like-channel samples. Check live
   graph, actual draw vertices, W, scissor, sampler and alpha convention,
   not title ID. Forward the immutable texture via the original EDRAM
   all-samples publication before generic lowering, eliminating the effect's
   fragment execution, GXM scene, and scratch target; never read pixels
   for selection. The speed tier intentionally removes qualifying blur,
   sharpening and color math; **not color-equivalent generally**. Ordinary
   exact and Preview2/4 keep original behavior. Reject distortion, other
   resources, depth/alpha/discard, partial bounds, perspective and other
   unsupported shapes; reduced graph fallback is 80x60 at 640x480 (factor
   8, vs 160x120 Preview4). Admission on the title remains unverified.
3. **Native cinematic compact producer now reaches MSAA.** Speed8 allows
   detached color-only video when the full target is overwritten or all
   previous MSAA colors are already authoritative/equal. Independent sample
   colors remain full resolution. Use existing immutable backing and
   virtual-preview certification, 160x120 when aligned (16x fewer shaded
   pixels than 640x480), otherwise attempt 320x240. Real previous seed or
   uniform clear required. Retain original full-resolution depth/stencil
   journal; never downscale ordinary mesh/character/depth geometry. Actual
   admission before/after measured by GPU SPEED SOURCE and GPU COMPACT FIXED.
4. **Quick opening launch.** Square normal (current build fidelity);
   L+Square asks the original title to skip its opening after exact path,
   handle and known 512 KiB read gate; R+Square plays original SFD outside
   translated code (AVC/AAC cache uses hardware when present, otherwise
   native MPEG/ADX CPU+GXM) then same bounded guest Start request. L alone
   remains native movie test. Up to eight normal Start pulses, release and
   cooldown between, stop on close, physical input or exhaustion; no fake
   EOF, spoofed object status, patched movie lifecycle or unsafe forced
   return. Neither skip success nor in-engine movie replacement has been
   proved. This option avoids demanding another full intro if game honors
   Start. No preliminary transcode necessary for native SFD playback.

## Verification

- All 45 owner-local ARMv7 optimized AOT units compiled and symbol-audited
  versus M79 inventory; preserve original hook continuations (must use
  the two M79 changed units in the complete source input).
- Linux real SDK context core 301/301; full loader 825/825; native replay
  19,548 checks; deferred physical and EDRAM 1,804 checks. Flat memory 12M
  exact aliased reads and protection, remap, cross-page and deferred tests
  passed baseline and new, ASan/UBSan new passed. Three interleaved Linux
  runs old 96.10/96.03/93.75 ms, new 82.95/67.67/76.05 ms (median 1.26x in
  this lookup-heavy synthetic workload; not title FPS).
- Nine-tap 640x480 synthetic changing source admitted without reading
  any texels. Full reference 62.24 ms, reduced Preview4 reference 4.61 ms,
  100 Speed8 immutable forwards 2.795 ms total (27.95 us average).
  **Different reference work, not a 165x Vita FPS claim.** Smooth gradient
  example mean RGB error 0.323/255, worst 1/255; no general fidelity claim.
  Full all-sample 640x480 lease regression preserved depth; displaced,
  perspective, partial, repeat-address and writing-depth cases reject.
- 1,024 legacy opening launch replays plus 9 bounded retry/close scenarios,
  physical cancellation passed. No actual title run performed.

## Reproduction

With exact complete M79 prepared source, including the M79 unit 6 and 41
continuations, use:

```sh
export VITASDK=/owner/pinned/vitasdk
export VITA_REXSDK=/owner/pinned/rexglue
VITA_AUDIT_JOBS=6 VITA_AOT_OPT=2 tools/vita/rebuild-prepared-aot.sh \
    /owner/m79-complete-source /owner/m79-objects /owner/m80-objects
# link via tools/vita/build-probe.sh with VITA_LOCAL_AOT_OBJECT_DIR pointing
# at m80-objects, VITA_GXM_SHADERS, VITA_XMA_FFMPEG, VITA_NATIVE_MOVIE=1.
# Exact: VITA_LOCAL_POSTFX_PREVIEW=0, portable codec.
# Speed8: VITA_LOCAL_POSTFX_PREVIEW=8, accelerated codec.
```

Do not mix object ABI versions. M80 no change to original assets or Android
build. Private AOT/codec checkpoint is separate from GitHub. No title test
needed to verify the above fixtures.

## Still open — only major work from here

Actual CRI lifecycle and decode boundary, whole-frame GPU packet scheduling
with tested fences/readbacks, hardware vertex/palette and native engine model
subsystems, direct native hot math leaves and AOT register-localization.
The user does not want another 45-minute test to reach crash. Profile and
exercise model paths with asset-free and owner-local isolated fixture
extraction; a model crash is not yet proved fixed. Prior performance
figures were internal renderer windows, never end-to-end title FPS.

## Private build receipts

- B3HD-M80-exact.vpk: 9309115 bytes, SHA256 85857ce3d45666ad006b3dc2089e4fc0fefe4739d2472a16e3aa851f2d403363.
- B3HD-M80-private-build-cache.tar.gz: 12774832 bytes, SHA256 7f5457913f3c9acf76471cf942f5e07fe2d2f821b0cd11e9552233932de23578.
- B3HD-M80-speed8.vpk: 9330922 bytes, SHA256 d38915b860a8627d05b05bc275530ffbe854ffecc25da073f72db445d113cf60.

Both ELF32 ARM EABI5 hard-float builds link complete 45-unit AOT inventory; unchanged import trap list and valid VPK ZIP integrity. No hardware/title execution.
