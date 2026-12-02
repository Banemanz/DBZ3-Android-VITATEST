# Vita experimental runtime

This target is independent of the Android build. It is an early native media installer and runtime for existing static
recompilation on a 32-bit ARMv7 host, not a playable game. The default probe VPK
contains no game binary, generated game code, game-derived shaders or assets.
M15 additionally supports an explicit local link with an existing, user-supplied
ARMv7 AOT object set; that build is for private owner testing, not CI or distribution.

## M84 title-side opening movie lifecycle

See [M84 handoff](../new%20chat/M84_TITLE_MOVIE_ABI_AND_RGB_SCANOUT.md).
M83 launcher preplay was incorrect; it did not replace the title's own
movie. Turbo16 Square (or explicit R+Square in Exact) now arms the actual
verified title-side start/status/teardown hooks. The ordinary guest load
screen runs first. Native playback occurs inside the admitted opening
start call, using the already active graphics backend, then returns the
actual completed/cancelled lifecycle to the title. Original guest fallback
on admission/playback failure; other files or loop/track contracts remain
unaltered. Software MPEG reduced IDCT defaults to level 2 in Turbo16,
level 0 in Exact; `native_movie_lowres.txt` may contain 0, 1 or 2. Original
SFD is CPU MPEG/ADX, verified owner AVC/AAC cache uses AvPlayer. Both paths
use RGB scanout (not the previous GXM YUV descriptor path). L+Square is
still the distinct explicit quick-start skip request. No guest title
native intro admission or device throughput has yet been verified.

## M83 native compact color and local SFD opening

See [M83 handoff](../new%20chat/M83_CPU_COMPACT_COMPOSITOR_AND_NATIVE_SFD.md).
Turbo16 can replace eligible compact fixed color GXM scenes with a bounded
native CPU compositor reading immutable logical, physical-grid and packed
R8/RG8 views without full-size expansion. Depth side effects stay journaled;
strictly proven trivial depth comparisons can be removed. GPU fallback is
retained. `turbo_cpu_compact.txt` containing `0` disables those admissions.
Native SFD uses explicit local file protocol for Vita mount paths and reports
stage-specific errors. Native MPEG/ADX remains CPU; owner-local validated
AVC/AAC cache uses hardware AvPlayer. Compare `GPU CPU COMPOSITOR` and frame
wall/wait, not just GPU counters. No device FPS or player-model crash claim.

## M82 resident compact producers and native scanout

See [M82 handoff](../new%20chat/M82_NATIVE_COMPACT_OWNERSHIP_AND_SCANOUT.md).
Turbo16 retains certified compact color targets (including sub-64-pixel
shapes) in a separate bounded native arena, submits source-scoped swaps and
logical coherence without unrelated GPU drains, and uses a fenced native
three-surface display mailbox with synchronous fallback. True completion
writes, interrupts and WAIT_FOR_IDLE retain real fences. Turbo Square now
selects native opening playback automatically; L+Square quick skip and
Exact Square/R+Square remain. Native SFD is software MPEG/ADX; hardware
AvPlayer needs a compatible verified owner-local AVC/AAC cache. No device
FPS or player-model crash claim; compare the first 30-60 frame windows.

## M80 flat translated RAM / Speed8

See [M80 handoff](../new%20chat/M80_FLAT_MEMORY_AND_SPEED8.md).
The dense tagged VPN plane replaces sparse lookup in scalar AOT memory
access, retaining all checked slow paths, ownership and deferred aliases
(4 MiB ARM metadata overhead); recompile all AOT objects after the ABI
change with tools/vita/rebuild-prepared-aot.sh. Separate factor 8 speed
tier intentionally omits admitted same-source full-screen neighborhood
effects and reduces admitted detached cinematic producers to quarter-axis
resolution including eligible equal-color MSAA. Ordinary exact path
unchanged in rendering policy. Square normal, L+Square quick request
opening skip, R+Square native pre-play + skip request, L native movie test.
Guest title must accept its own skip controls. Native SFD MPEG/ADX is
CPU decoding; verified compatible AVC/AAC cache uses hardware.
No claim of playable title FPS or player-model crash fix.

## M79 native continuation / color planes

See [M79 handoff](../new%20chat/M79_NATIVE_CONTINUATIONS_AND_COLOR_PLANES.md).
Native draw packet continuations run after original linkage and allocation;
color-only GXM targets allocate depth and alternate colors only on demand.
Exact integer point/sample-grid composition avoids full expanded buffers.
Experimental Preview4 also reduces eligible three-plane cinematic producers
to half dimensions, keeping depth metadata and models on the original route.
Normal exact launch and M77 native movie modes remain.

## M78 native D3D submission

See [M78 handoff](../new%20chat/M78_NATIVE_D3D_SUBMISSION.md). Native packet batches
replace ordinary BeginVertices/DrawIndexedVertices and four dirty-state upload helpers,
retaining the original SDK for ring rollover, recording, complex linkage and invalid
resource states. Source-only synthetic fixtures and optional owner-local differential
oracle validate exact PM4 and device state. No title-speed or device-certification claim.

## M77 native replacement milestone

See [the M77 architecture and handoff](../new%20chat/M77_NATIVE_VERTEX_AND_CINEMATIC_HANDOFF.md) for
the current runtime, latest trace and limitations. The normal Square launch stays unchanged.
R+Square explicitly chooses native opening playback (verified local AVC cache or original SFD), followed
by one ordinary guest Start attempt during the opening-file session. This is experimental; if the title
does not honor Start, its original playback continues. Native MPEG slice/NEON codec tier is optional
(`VITA_NATIVE_MOVIE_ACCEL=1`) and not represented as device-certified hardware MPEG playback.

## Status (M1–M16)

- Sparse 32-bit guest address space with a 4 KiB-page two-level table; handles
  endian scalar loads/stores, unaligned accesses, non-contiguous page crossings
  and budgeted, zero-initialized backing. Direct pointers are only available for
  explicit-size contiguous spans with access and alignment checks.
- Physical A/C/E views share backing (the E view is offset by one page).
- Per-mapping protection, unmap and alias lifetime accounting.
- MMIO routing and typed dispatch preserve the v0.10 generated function calling
  convention. Missing mappings or MMIO handlers produce explicit faults.
- Offline overlay for generated PCH memory/dispatch and recognized raw
  vector/cached-zero/atomic instructions; conversion of the multiply-high
  expressions that otherwise need the unavailable 128-bit integer type.
- A local header overlay against ReXGlue v0.10.0
  (`f5337cdc947ff6d4c4196737e2c807a48f2a1fc2`) enables ARMv7 platform
  identification, VFP FPSCR and existing NEON vector shift routines; SIMDe
  remains the instruction-level SIMD portability dependency.
- Native one-time streaming ISO importer with exact supported US executable
  hash, required-file checks, bounded tree traversal, 64-bit offsets and
  transactional extraction. It does not modify or remove the disc image.
- Bounded mapped PE and XEX security-page loaders, stack allocation, and
  translated entry invocation for synthetic cores. The original Android XEX
  decoder is compiled without the Android runtime for local owned-media tests.
- Actual upstream generated PCH brought up with native recursive locks,
  timebase, real weak aliases and explicit unresolved-trap errors.
- Exclusive guest virtual arena with 64 KiB reservation granularity, 4 KiB
  separate commit/decommit, budgeted backing and rollback. Per-thread TLS
  slot allocator with generation-based free/reuse.
- M4 adds single-thread PCR/KTHREAD and static/dynamic TLS initialization,
  including actual guest r13/r1 binding and the guest-facing TLS block.
  Thread state deliberately excludes scheduler/process objects and host pointers.
- Native kernel ABI: 22 implemented API entry points (virtual reservation,
  commit/decommit/release/query, physical allocation/free/translation,
  allocation size/protection, TLS, clock, basic RTL string/memory routines).
  Native C-linkage `__imp__` wrappers use the real SDK context and can be
  registered at thunk addresses; unsupported APIs remain unresolved.
- Physical allocator shares one backing across A/C/E with 4 KiB, 64 KiB,
  16 MiB views, explicit physical range/alignment constraints, budget and
  protection. Cache flags are recorded, not actual GPU cache synchronization.
- XEX metadata parser records TLS info and import-library descriptors; it
  validates and pairs original value/thunk records by ordinal. Variable
  relocator requires actual mapped guest export addresses, rejects missing
  or duplicate slots, and restores security-descriptor page protection.
  The 12 title variable exports still need concrete kernel objects/state.
- Original ISO is required for a fresh import, producing the completion
  receipt only after transactional extraction. Legacy extraction requires
  byte-for-byte revalidation against the ISO; no file overwrite.
- M5 adds a guest slab pool, named/unnamed manual-reset and auto-reset
  dispatcher events, semaphores, handle duplication/close, typed pointer
  references, wait-any/all and recursive critical sections. M6 extends
  these services to cooperative guest workers.
- Read-only mounted files support case-insensitive explicit guest paths,
  synchronous open/read/seek/info, partial/EOF results, event completion
  and shared handle cursors. Native NT call dispatch extracts r3–r10
  plus the ninth argument at stack+0x54. M6 adds directory/catalog queries,
  scatter reads and synchronous I/O completion callbacks.
- Main module records and verified original XEX header are mapped into
  guest memory, with typed object descriptors, actual command line,
  imported ABI version, virtual hardware info, device pointer slots
  and an initialized video critical section. Nine of the twelve actual
  variable imports have storage; missing exports still prevent binding.
- Native input adapts a Vita gamepad to the big-endian XAM structures,
  with packet numbering, capability masks and disconnect handling.
  No rumble hardware or L2/R2 emulation. Calendar and Unicode/string
  conversions, pool ownership and basic NT status mappings also work.
- Native GXM backend: validated clip-space indexed draw packets, two
  CDRAM display surfaces, depth/stencil, color and texture shader
  patching, opaque/alpha states, CPU upload and vblank presentation.
  Separate host reference renderer tests packet semantics. This is a
  reusable graphics backend, **not** an Xbox D3D/Xenos translator.
- M6: native host worker threads preserve generated C++ stacks while one
  guest owns the execution token. Thread creation/startup trampoline, exit
  state, resume/suspend, wait-any/all, deadlines, TLS isolation and critical
  section contention work. At most 56 worker address slots (4 MiB each,
  committed only for actual stack/state); completed workers release their
  stack and are reaped after the last reference. No arbitrary preemption,
  no guarantee that a call-free CPU busy loop yields, no system-process thread
  emulation or real priority/affinity scheduling.
- User APCs queue by guest thread and run at alertable wait/delay returns
  through a copied register context and bounded nested guest stack frame.
  Synchronous read/write/scatter/gather complete before queuing the guest
  callback. No kernel APC rundown, asynchronous disk worker or arbitrary
  exception unwinding. Raised-IRQL spinlocks track the guest
  PCR owner; blocking while raised is rejected.
- Read-only catalog directory cursors support case-insensitive wildcards,
  actual sizes and volume information. Explicit separate save mount accepts
  flat safe filenames only, with file-length cap of 32 MiB, create/open/
  overwrite, synchronous read/write and gather, real flush, and file length
  queries. No delete, rename, nested save folders, sharing enforcement,
  content-package mapping or save volume capacity claims. Existing game
  media remains read-only. Host tests reject symlinks and traversal.
- XAM pool allocation/free, original module execution ID and imported ABI
  version, English default language, and opt-in local offline profile
  serialization (signed out by default; no Xbox Live authentication).
- M7 adds generated function-entry scheduling points (256-entry quantum),
  disabled when the native guest global lock is held or guest IRQL is at
  dispatch level or above. One guest CPU still owns the execution token.
  No asynchronous preemption or instrumentation of call-free loops.
- Pointer-based notification/synchronization timers with full PPC64 due-time
  register, relative and absolute 100 ns deadlines, cancel/rearm, periodic
  ticks and auto-reset synchronization waits. A scheduler pump wakes
  waiting tasks without a runnable guest. DPC initialization/queue/removal,
  duplicate suppression and four-argument callbacks on a dedicated guest
  worker at IRQL 2. Timer DPC system arguments are currently zero; no
  native handle-based timer APIs or guest dispatcher-list emulation.
- Native XAudio render-driver register/submit/unregister transport,
  speaker config and unity category volume. Guest callback receives a
  pool-owned 4-byte argument wrapper; native output only consumes copied
  256-sample 48 kHz PCM frames. Six BE float planes (FL FR FC LFE BL BR)
  downmix to stereo S16 with -3 dB center/surround, LFE omitted, headroom
  and finite/clipping guards. Up to 8 concurrent clients, 8 frames queued
  per client, actual backpressure and stale-handle rejection. Vita output
  uses SceAudioOut, with a paced native thread; Linux fixture opts into
  a deterministic manual sink. No XMA decode or complete XAudio mixer stack.
- M8 adds an explicit prelinked module registry: real guest loader records,
  case-insensitive module names, reference counts, version checks, resident
  system libraries, unload/reload with non-reused handles. Procedure lookup
  is case-sensitive by name or numeric ordinal and validates that a callable
  dispatch mapping actually exists. The SDK-context setup helper
  `install_runtime_exports` adds kernel/XAM wrapper call tokens in reserved
  read-only guest pages (0x6c800000 and 0x6c801000). It preserves existing
  mappings. No arbitrary XEX loading/code generation, dynamic DllMain,
  dependency resolution or unloading of native machine code; prelinked
  code remains resident. Unknown modules and procedures return errors.
- Bounded printf-family implementation with full PPC64 GPR argument width,
  8-byte BE va_list records and stack slots (ninth slot SP+0x50, its
  right-justified low word SP+0x54). Supports signed/unsigned integer,
  hex/octal, 32-bit guest pointers, floating-point, width/precision, mixed
  narrow/wide strings and UTF-16 output. Each host numeric conversion uses
  a sanitized typed format, not arbitrary guest variadic parameters.
  Legacy _snprintf truncation and _vsnprintf required-count behavior follow
  pinned SDK; no %n, positional directives, locale-specific conversions
  or unbounded output. Caps: 4096 format units, 8192 field, 65536 output
  units, 256 arguments. DbgPrint writes bounded text to stderr.
- Small consistent virtual settings profile (NTSC-U, VGA-like non-PAL
  display, current language, UTC clock bias, widescreen and stereo);
  unsupported settings fail rather than claiming network or security
  capabilities. Managed pointer references retain actual dispatcher
  ownership. Unicode uppercase table uses Unicode 15.0 singleton BMP
  mappings, not an exact Windows/Xbox NLS table.
- Synthetic host tests and cross-compiled, independently installable VPK.
  Interim builds are not game builds and have no game-derived AOT code.

- M9 adds local saved-game package creation/open/close, creator lookup,
  device capacity/state, and sorted bounded content enumeration; each
  profile's canonical package header and data directory are stored in a
  separate private content root. Package mounts reuse the safe flat-file
  save layer. Existing packages cannot be destructively overwritten by
  CREATE_ALWAYS or TRUNCATE_EXISTING. No STFS, DLC, marketplace licenses,
  external user profiles, or direct host paths are exposed.
- XAM overlapped calls publish pending status and deliver their result,
  length, event and optional user APC on the cooperative scheduler.
  Local filesystem operations themselves complete synchronously; no
  native background thread may access guest mappings. The guest must
  retain the overlapped record and output memory until completion.
  Exited issuer callbacks are suppressed; event references survive handle
  close. Notification listeners use a 64-bit category mask, version
  filter, bounded FIFO and shared dispatcher handles. Only explicitly
  posted events exist; no fabricated sign-in/UI/network notifications.

- M10 adds a bounded independent resource/device layer: persistent vertex
  and index buffers and linear texture resources (24 MiB, 1024 live
  handles); guest BE float/byte vertex attributes, BE U16/U32 indices,
  base-vertex rebasing, triangle lists/strips/fans, and linear pitched RGBA,
  BGRA, ARGB, BE RGB565 and BC1/2/3 decoding. Frames retain immutable
  texture snapshots across updates/releases. Geometry caches exact buffer
  revision/range/layout within a frame; no Xenos fetch or tiled addressing.
- Native GXM consumes multiple per-draw textures, row-vector transform,
  depth comparison/write, culling, opaque/alpha/additive blend and point/
  bilinear clamp/repeat sampling. Textures cache by immutable identity
  across frames with an 8 MiB padded allocation budget plus page rounding.
  Reference renderer clips in homogeneous coordinates and interpolates
  attributes perspective-correctly. Fixture uses two textured objects,
  including non-power-of-two dimensions and 32-bit guest indices.
- PM4 transport supports the real ring pointer MMIO registers, VdInitializeRingBuffer
  and VdEnableRingBufferRPtrWriteBack, bounded register packets 0/1/2,
  NOP, indirect buffers, register read/modify/write, register-to-memory,
  memory writes and WAIT_REG_MEM. Incomplete or unsupported commands
  remain unacknowledged, wait packets yield to the scheduler, physical
  mappings are checked. Draw, shader load, event/interrupt and swap
  packet execution are NOT implemented; the resource API is not yet a
  Xenos front end. No fake register reset values or title-specific shader
  code included.

- M11 extends the ring with typed/direct/memory-backed register constant
  writes, immutable instruction-memory uploads (IM_LOAD/IM_LOAD_IMMEDIATE),
  conditional writes, WAIT_FOR_IDLE, VS/PS completion memory events,
  and DRAW_INDX/DRAW_INDX_2 for DMA U16/U32 and auto-index sources.
  Draws require an explicit backend sink that really accepts them.
  Completion waits only acknowledge after the caller retires submitted draws;
  unsupported packets remain at the ring cursor. No immediate-index packet
  or query/predication support.
- Xenos vertex fetch descriptors (96 slots) and texture fetch descriptors
  (32 slots) decode independently of host C++ bitfield layout. The 2D
  base-level path handles GPU byte-lane endian modes, tiled bank/pipe
  addressing, linear 256-byte row pitch, RGBA8, R5G6B5, BC1/2/3,
  descriptor swizzles and point/bilinear clamp/repeat. No mips, 3D/cube,
  texture arrays, anisotropy, signed or gamma surfaces.
- A narrowly verified straight-line shader specialization decodes packed
  48-bit EXEC/EXEC_END control flow, full VFETCH and unpredicated MAX
  moves, DP4 position exports reading four float constants, and a single
  base-level 2D TFETCH or UNORM8 color interpolator pixel export.
  It lowers supported programs into existing native matrix/color/texture
  GXM shaders, not universal replacement shaders. No dynamic control flow,
  scalar ALU, complex lighting, memexport, or general shader compiler.
- `XenosDrawBridge` records actual PM4-generated frames into GXM's
  validated packet format, with single externally bound full-screen
  target, exact subset of viewport, depth, blend and cull state,
  source vertex-range checking and U16 rebasing. Shader plan identity
  and decoded texture cache survive frames (12 MiB total source+decoded
  cache, 16 entries; exact source bytes compared to prevent stale data).
  Source streams are mapped once per draw, and allocation growth is
  geometric. The Triangle test now submits real synthetic PM4 packets,
  not direct native draw construction. M13 extends this via a bounded
  multi-target EDRAM adapter; GPU IRQ and guest swap remain outstanding.

- M12 extends the straight-line specialization with component-wise
  provenance for MAX aliases and masked DP4 temporary writes, including
  a later position export. The fragment subset recognizes a sampled
  RGBA vector multiplied by one PS float4 constant (c0..c255), directly
  or through full-register temporaries. Native GXM uses the pinned
  libvita2d texture-tint fragment program, shares the existing texture
  vertex program, and binds a draw-local fragment uniform. Tints outside
  finite [0,1] are deliberately refused. The host reference multiplies
  before blending. No general ALU or arbitrary material approximation.
- Vertex readback now decodes normalized unsigned 10/10/10/2,
  16-bit UNORM2/4, and IEEE binary16x2/4 (including subnormals and signed
  zero, rejecting nonfinite values) alongside existing formats. The
  specialized position must still have implicit W=1, and UVs are
  constrained to an exact two-component fetch; color remains UNORM8.
- Immutable instruction uploads and shader-pair specialization now use
  bounded 32-entry per-stage / per-pair LRU caches, respectively.
  Unsupported shader pairs are cached too; both compare full words for
  collision-free reuse. Independently held snapshots remain valid after
  eviction. The PM4 fixture alternates plain/tinted shaders, half UVs and
  masked DP4 writes, retaining one decoded texture and two plans across
  frame/ring wraps.
- M13 adds `EdramBridge` over the existing shader/draw specialization.
  Single-sample RGBA8 and D24S8 color/depth targets map to disjoint
  80×16-sample EDRAM tile ranges; at most four mappings, no wrap or
  reinterpretation/alias support. The viewport and both scissors must
  describe the whole target, with zero window offset. Target dimensions
  up to 1024×1024; first bind initializes color to opaque black and depth
  to one (deterministic probe convention, not a claim about hardware
  power-on contents).
- WAIT_FOR_IDLE and shader-completion events can synchronously submit
  accepted work through the backend and retire it before acknowledging
  the packet. An asynchronous sink without this capability still blocks.
  Target switching also flushes pending work. The native backend retains
  depth with GXM force-store/load, and preserves color via GPU-resident
  ping-pong surfaces and a restore quad. When the first draw provably
  covers the whole target (two opaque unculled triangles, no depth
  rejection), skip the restore and reuse the color buffer.
- Copy mode rectangle draws (primitive 8, auto indices 0,1,2) decode
  float2 VF0 geometry and half-pixel adjustment. The bounded subset
  supports 8-pixel aligned in-target rectangles, RT0 sample zero,
  tiled RGBA8 round trip, raw/identity-convert, four dword endian modes
  and optional R/B swap. Full copy may clear both surfaces afterward,
  with depth one and stencil zero; partial or independent clears remain
  unsupported. Guest writes are checked against contiguous backing,
  primary and indirect command streams and the read-pointer writeback
  slot before submission. A failed unsupported packet remains at its
  cursor. The resolved bytes can be consumed by normal texture fetches.
- Fast RGBA8 decode eliminates the intermediate linear byte image;
  resolve and decode calculate one tiled address per up-to-four-pixel
  segment and use word endian transforms rather than scattered individual
  bytes. Native final presentation samples the GXM target directly.
  Explicit guest-visible resolves still use synchronized CPU readback and
  retiling. M14 removes the subsequent decode and GPU upload for supported
  full identity resolves: the backend captures the immutable source image
  before clear, and the fetch cache associates it with exact guest bytes
  and descriptor identity. Guest writes through any physical alias,
  descriptor/format differences and partial or channel-swapped resolves
  fall back to the ordinary decoder.
- M14 native texture association owns the retired GXM color backing
  inside the renderer, not in the guest-facing CPU image. A bounded 8 MiB /
  64-entry association cache can be evicted transparently to CPU upload;
  the CPU image remains independently valid. Two color slots plus a lazy
  third slot avoid allocating every frame in the common render/resolve/
  clear loop. Pinned slots are never overwritten, including when all three
  are pinned (allocate new backing). No deferred guest memory writes:
  existing raw memory span APIs make untracked lazy coherence unsafe.

## Build and test

Linux with GCC and Python 3:

```sh
bash tools/vita/test-host.sh
SANITIZE=1 bash tools/vita/test-host.sh
```

CPU-only tiled RGBA8 fetch throughput benchmark (optional baseline from
git history):

```sh
VITA_FETCH_BASELINE=8c666f8 bash tools/vita/bench-fetch.sh
```

Outputs include a checksum and milliseconds per decoded 960×544 texture.
This does not measure Vita performance, GPU or display submission.

For the real SDK instruction context, not just a synthetic context:

```sh
git clone --depth 1 --branch v0.10.0 https://github.com/rexglue/rexglue-sdk.git /path/to/rexglue
git -C /path/to/rexglue submodule update --init --depth 1 thirdparty/simde thirdparty/libmspack
VITA_REXSDK=/path/to/rexglue bash tools/vita/test-host.sh
git clone https://github.com/xerpi/libvita2d.git /path/to/libvita2d
git -C /path/to/libvita2d checkout --detach a8f15ab09d5233f0a4e4ad0e8f6ade0da888cbed
VITA_GXM_SHADERS=/path/to/libvita2d VITA_REXSDK=/path/to/rexglue \
  VITASDK=/path/to/vitasdk bash tools/vita/build-probe.sh
```

The VitaSDK toolchain used for the initial cross-build was the hard-float
`sdk-snapshot-20261128.981.1` Linux bootstrap (GCC 15.2). CI pins its archive
checksum. The output is `out/vita/VitaRecompProbe.vpk`; the GitHub Actions
workflow builds and uploads it. No external game binaries or Android SDK are
needed. Omitting VITA_REXSDK builds a smaller stand-alone synthetic probe.
The VPK is intentionally not checked into the repository.
The GXM build uses only five generic color/texture/tint shader object files from
MIT-licensed [libvita2d](https://github.com/xerpi/libvita2d/tree/a8f15ab09d5233f0a4e4ad0e8f6ade0da888cbed).
The pinned source also contains the corresponding Cg shader sources. The
license is in `vita/third_party/libvita2d-LICENSE.txt` and in the VPK.
Omitting VITA_GXM_SHADERS builds the runtime without the native GXM backend.
No game GPU program or asset is packaged.

### Optional open shader compiler experiment

[open-shacccg](https://github.com/frangarcj/open-shacccg/tree/26da8ebc44717147d002c60d4a80cd6604aace7f)
is an MIT-licensed GXP/USSE compiler workbench, not a complete shader
translator. A separate host-only test builds its portable core and
compiles two independently authored SPIR-V fixtures twice, inspects GXP
stage/size/parameter metadata and checks that malformed input fails with
no output. No compiler or generated shader is linked into the probe.

```sh
git clone https://github.com/frangarcj/open-shacccg.git /path/to/open-shacccg
git -C /path/to/open-shacccg checkout --detach 26da8ebc44717147d002c60d4a80cd6604aace7f
VITA_OPENSHACCCG=/path/to/open-shacccg bash tools/vita/test-open-shader.sh
```

The script applies a compiler command-line `-include array` workaround
for the pin, without changing upstream source. The dependency-free
backend accepts the matrix+UV and fragment multiplication profiles; its
clip-space passthrough path requires the optional SPIRV-Cross frontend
at this revision. Generated binaries are deliberately not used by GXM
until validated in a real/emulated Vita execution environment.

## Vita3K: install original data once

1. Install the VPK as usual; it contains no game files and does not need
   an ISO for launch. Start it so it creates the data directory.
2. In Vita3K, find your actual Vita filesystem (Open > Vita FS; configuration
   calls this the emulated storage path). Close the app before copying files.
3. Copy the original **USA Xbox 360 HD Collection** disc image to
   `ux0/data/vita-recomp-probe/disc.iso` in that filesystem. The app shows
   the exact path in Vita notation: `ux0:data/vita-recomp-probe/disc.iso`.
4. Reopen the VPK and press Cross to import. Only the B3 executable and its
   required/known optional data archives are copied in 256 KiB chunks.
   XISO, XGD2, XGD3 and XGD1 partition offsets are recognized. The supported
   directory layout is DBZ3/yae3_xenon.xex and DBZ3/us/; other layouts fail
   explicitly. Free space must accommodate the extracted files in addition
   to the ISO (write failures leave no completed install).
5. Completed files live under `ux0:data/vita-recomp-probe/DBZ3`.
   You can remove the ISO manually after successful import. Upgrading the VPK
   leaves the data directory in place. M2/M3 installs without a receipt
   must revalidate once with the original ISO (Cross); existing data is
   checked byte-for-byte, not overwritten. If a forced process kill leaves
   `DBZ3.importing`, remove that incomplete directory manually before
   retrying; the importer never overwrites prior files automatically.
6. On a successful import, the SDK-enabled build verifies the executable
   hash, uses the existing project decoder, maps the actual image using
   XEX security descriptors and allocates the initial guest stack, PCR,
   KTHREAD and TLS. A displayed
   "EXECUTABLE IMAGE MAPPED" means exactly that, not game execution.
   There is no linked title AOT core yet. Start exits. Logs are at
   `ux0:data/vita-recomp-probe/probe.log`.

### Native GXM test

Press Triangle from the setup screen to enter the native GXM path. M14
submits original synthetic PM4 packets for a 128×96 offscreen target,
then WAIT_FOR_IDLE and shader memory event, resumes depth-tested
rendering, performs a rectangle resolve to guest tiled RGBA8, clears
the smaller target, samples the resolve in a 960×544 target, and directly
presents the latter native surface. The normal and fallback setup paths
both use this fixture (M13's normal path still selected the single-target
fixture). Circle returns to setup; `probe.log` records scene count, resolves,
exact-byte cache hits and native surface samples. For the fixture expect
one resolve, one hit and one native surface sample per rendered frame, and
four target submissions. No original
disc is required for this standalone test; the media import gate still
applies to actual title data. Linux output:
`out/vita/host-import-screen.ppm.edram-target.ppm` and
`out/vita/host-import-screen.ppm.edram-composite.ppm`.
Earlier independent PM4/resource fixtures remain in the host suite
(`host-import-screen.ppm.pm4-reference.ppm` and
`host-import-screen.ppm.graphics-device.ppm`).
These are CPU semantic references, not Vita3K captures. Native scene
submission and presentation remain deliberately synchronous.
M6 replaces the initial CPU-only bitmap presentation with an actual GXM
textured setup-screen draw and normal display queue callback. The status
surface uses a 1024-pixel pitch with a 960×544 visible image; queue completion
and vblank are synchronous for bring-up. If GXM initialization or presentation
fails, the renderer restores a CPU framebuffer and re-submits it on vblank.
No emulator execution verification yet. M5's user-provided log reports
115/115 native checks and the ISO gate; it does not report a GXM draw.
Thus the reported black screen is not an early guest/runtime crash.

Vita3K storage docs: https://vita3k.org/quickstart and https://vita3k.org/faq
The bitmap status screen is only for setup/progress; it is not the game
renderer. The native importer/decoder have been cross-compiled, not run on
Vita3K by the developer. The previous green screen was confirmed by the
user in Vita3K.

## Local owned-image validation

With the pinned SDK (including libmspack) and a local supported US executable:

```sh
VITA_REXSDK=/path/to/rexglue bash tools/vita/test-owned-image.sh /path/to/yae3_xenon.xex
```

The supplied US B3 XEX was tested on Linux: 7,143,424-byte image; 262,144-byte
stack; 64 TLS slots; 372 import records (192 distinct exports: 160 xboxkrnl,
32 XAM; 12 variables). This exercises the existing decoder and the actual
memory-mapping path. No assembly, game data or executable output enters git.
The M4 boot path also pairs all 192 imports and builds guest thread state.
The standalone PE loader is for synthetic/ordinary mapped PE input; real XEX
uses the security descriptor table because PE sections may share 4 KiB pages
and PE SizeOfImage is smaller than the XEX allocation.

For inspection only, the original `tools/xex-image` host reader and
`tools/vita/inspect_imports.py` can inventory local imported API names using
the SDK's public export tables. Keep the decoded image and output in ignored
`out/vita/`.

## Using the local generated-code overlay

If you have run the pinned SDK's PC code generator with your own executable,
prepare an isolated copy:

```sh
python3 tools/vita/prepare_codegen.py external/dbz3/generated out/vita/generated-us
```

The script refuses existing outputs and unknown raw-address patterns. It
does not regenerate or edit the original generated files, work around title
checks, or include copied content in the repository. The result is only the
memory/dispatch and wide-multiply adaptation stage: it still requires a
Vita-specific kernel/import services and a title core before a complete
executable can link. The PCH overlay now provides a minimal timebase, trap
handling and recursive global lock. Do not build that overlay using the
unchanged Android CMake.

## Local ARMv7 codegen audit

The existing upstream project intentionally excludes its generated code.
Use its manifest and ReXGlue v0.10.0 **locally** with your own executable.
Once the overlay is prepared, the standalone generated init and recomp
translation units can be audited without the full desktop kernel:

```sh
VITASDK=/path/to/vita VITA_REXSDK=/path/to/rexglue \
  bash tools/vita/audit-generated.sh out/vita/generated-us
VITASDK=/path/to/vita VITA_REXSDK=/path/to/rexglue \
  bash tools/vita/compile-generated-audit.sh out/vita/generated-us
```

The second command compiles local objects at -Os, records section sizes
and unresolved external symbols, and intentionally does not link or package
the title. Both commands skip the upstream full-kernel registration/DLL
module glue. Outputs are ignored by git. Increase VITA_AUDIT_JOBS to match
available CPU/RAM. The actual user-supplied US XEX generated approximately
47 MiB of C++ and the overlay converted 6,921 recognized raw accesses;
45/45 standalone generated init/recomp translation units passed Vita GCC's
frontend. All 45 also compiled to optimized native ARMv7 objects at -Os.
Object section sizes total 9,273,339 bytes (8.84 MiB), including 9,155,743
bytes of text. This is pre-link section size, not final process footprint.
The cross-object symbol audit found 236 unresolved external symbols,
including 180 actual import-function symbols; the remaining 56 are
runtime, compiler, libc/libstdc++ or platform references. The XEX metadata
also identifies 12 guest variable imports requiring memory patching.

## Runtime contract / known limitations

- `base` in generated functions is an opaque execution token; direct
  `base + guest_address` anywhere in hooks, SDK or Renut must be migrated.
  The current adapter audits generated C++ only, not external SDK/hook files.
  `raw_read/write` pointers become invalid when their final backing is freed.
- KernelAbi serializes guest execution across native worker call stacks.
  Cooperative waits, user APC delivery, bounded save writes, XAM input and
  GXM native drawing are implemented. M7 adds bounded function-entry
  scheduling, timer/DPC delivery and PCM transport. No preemptive busy-loop
  scheduling, kernel APC rundown, exception unwind, arbitrary new XEX
  modules, STFS/content archive mapping, XMA decode or Xbox graphics API
  translation beyond the M13 partial command/fetch/shader/EDRAM bridge and independent resource
  backend. M8 resolves explicitly prelinked modules and callable
  exports, not external executable files.
  File metadata timestamps are unspecified; unopened/unauthorized paths
  return errors. The exported kernel version is the required import ABI
  version, not a claim of full kernel completeness.
  Memory APIs support the ordinary read-only/read-write cases and subset
  of guest heaps; unimplemented allocation flags fail rather than lying.
  The disc receipt is a local progress/version marker, not cryptographic
  proof of ownership or a DRM system. The exact executable hash is still
  checked at every startup.
- Function table setup occurs before execution. Mapping mutation is safe
  only under the serialized guest token, with other guest workers parked.
  Render/background workers must not touch guest mappings concurrently.
  The allocator is not a preemptive concurrent Xbox kernel heap.
  Partial decommit of a backing block does not release the allocation until
  all mappings into it disappear.
- The budget counts unique backing, not process RSS; page tables, alignment,
  native heap, executable, stacks, texture cache and CDRAM all need separate
  budgets. No assumption that the entire 512 MiB Xbox physical address space
  fits in available Vita application RAM.
- Raw atomic forms keep the upstream CAS-style semantics (not a faithful
  PPC reservation monitor). Native synchronization, timebase and thread
  lifecycle require further differential and emulator testing.
- VFP FPSCR mapping and SIMD shifts compile for ARMv7; floating-point edge
  cases and the full instruction corpus need device validation.
- Native GXM consumes the independent validated frame format only. Textures
  are expanded to linear U8U8U8U8 with 8-pixel row alignment. The native
  backend uses U16 indices (the device converts supported U32 ranges).
  Frame budget: 65,535 vertices, 196,608 indices, 1,024 draws, 64 textures,
  8 MiB padded texture bytes. Callers must release finished frames promptly
  to bound retained snapshots. Display queue/scene finish are deliberately
  synchronous. Native clip/depth/cull parity with the reference renderer
  remains unverified on hardware/Vita3K. No title shader execution, XMA
  decoding or fake success stubs. M13 lowers a deliberately restricted
  set of decoded shaders, draw states and EDRAM resolves; unsupported
  packets do not advance the ring. The bridge is connected to independent
  PM4 fixtures only, not a title execution context. Target aliasing,
  format reinterpretation, MSAA, depth resolves, partial/independent
  clears, arbitrary viewport/scissor, deferred guest-visible resolve, GPU IRQ
  and guest swap remain outstanding.

### Graphics implementation references

- [VitaSDK GXM headers](https://github.com/vitasdk/vita-headers/blob/master/include/psp2/gxm.h):
  texture, shader patcher, render-target and per-draw state contracts.
- [Pinned libvita2d](https://github.com/xerpi/libvita2d/tree/a8f15ab09d5233f0a4e4ad0e8f6ade0da888cbed):
  linear texture row alignment and independent color/texture shaders.
- [Vita3K SceGxm](https://github.com/Vita3K/Vita3K/blob/master/vita3k/modules/SceGxm/SceGxm.cpp):
  emulator texture-mode checks; mirror wrapping restricted to swizzled
  textures, so the generic linear adapter supports clamp/repeat only.
- [vitaGL](https://github.com/Rinnegatamante/vitaGL): alternative GL
  abstraction; its shader-compiler dependency is not needed by this
  native GXM path.
- Pinned ReXGlue v0.10.0, `src/graphics/command_processor.cpp` and
  `include/rex/graphics/xenos.h`: PM4 framing/register and fence semantics.
  See also `include/rex/graphics/format/ucode.h`, `registers.h` and
  `register_table.inc` for CF/ALU/fetch and state fields.
- [Xenia GPU architecture notes](https://github.com/xenia-project/xenia/blob/master/docs/gpu.md)
  and [texture address model](https://github.com/xenia-project/xenia/blob/master/src/xenia/gpu/texture_address.h):
  tiled block addressing and separation of render backend/EDRAM.
  [Resolve geometry and register semantics](https://github.com/xenia-project/xenia/blob/master/src/xenia/gpu/draw_util.cc)
  clarify half-pixel correction, alignment, destination pitch and scissor.
- [Daytona arcade recomp Vita development notes](https://github.com/alphanu1/daytona-arcade-recomp/blob/main/platform/vita/README.md):
  independent example of measured per-core performance, avoiding repeated
  shader patching, and keeping native geometry work on GPU. Different
  hardware/guest workload, not a performance prediction for this runtime.
  These are protocol/architecture references; the M11–M14 fixtures are
  original and contain no title capture, shaders, data or AOT.

## Next milestones

1. Expand kernel APC lifecycle, exception/unwind, dynamic image provider
   and dependency/initialization lifecycle, and content/save APIs.
   Extend the M9 local content package implementation as needed; original
   disc stays read-only. Implement XMA context and codec
   services above the native audio transport; verify actual Vita3K output.
2. Remaining imported APIs and three unresolved variable exports. No
   guessed pointers or bypasses: complete graphics/clock/cert monitor
   contracts only where their actual semantics are known.
3. Expand the verified PM4 specialization into a real shader IR with
   general vertex ALU/constant operations, additional fetch formats,
   varying interpolation, and pixel operations. Extend the M13 bounded
   target/resolve path to aliasing, more formats and depth/MSAA, reduce
   synchronization and remaining readback with safe deferred GPU-resident copies and implement
   GPU IRQ and guest swap. Do not silently substitute a universal shader
   or acknowledge asynchronous events before actual scene retirement.
4. 960×544 / 60 Hz presentation target; simulation cadence independent
   of frame rate. Optimize after Vita3K/physical device validation.
   Validate audio, texture caching, effects with measured budgets.

For reference, the fork's Renut hook census identifies 27 mapped hooks out of
29 in the source reference, and 108 unique shader containers for B3 (34 VS,
74 PS), of which the earlier frame capture exercised around 33. Use the
existing hook guards and extraction tools as references; do not bypass the
verification or bundle their output.


## M15 — per-draw viewport/scissor and optional local AOT launch

The GPU bridge distinguishes render-target extent from viewport and window
scissor, applies signed window offsets, intersects the screen scissor, and
preserves depth range. Non-tile-aligned scissors are lowered into bounded
homogeneous triangle clipping for GXM; this avoids reliance on tile-aligned
region clipping or emulator-specific stencil behavior. The default viewport
continues to use the previous reference raster arithmetic. Triangle runs the
multipass EDRAM fixture with a deliberately offset, clipped composition.

The default build remains the generic probe. When all 44 already-generated
translation units and the mapping-table translation unit have been compiled
with the current ARMv7 runtime overlay, optionally set
`VITA_LOCAL_AOT_OBJECT_DIR` to that object directory when invoking
`tools/vita/build-probe.sh`. Set `VITA_BUILD_JOBS` to parallelize runtime
compilation. The linker enumerates missing runtime imports, emitting explicit
stop-on-call traps, never synthetic successes. The original game data remains
external; the local launch checks the importer receipt and exact original
executable hash, validates the linked image and function mapping, binds
implemented variables, and faults if any guarded unresolved variable is
dereferenced. Square attempts the actual translated entrypoint; Triangle is
still the independent graphics fixture. Unsupported graphics initialization,
shader and presentation operations remain blockers; a successful native
link is not proof of playable game execution.

Do not commit generated code, local objects, local AOT VPKs or disc files.


## M16 — direct boot UI, ordered PM4 scanout and GPU callbacks

The startup/status/ISO menu uses the CPU framebuffer directly. No GXM
context, mapped executable, native worker self-tests or AOT entry runs
automatically during boot. Select runs the separate runtime tests;
Triangle initializes GXM only for the graphics experiment. Returning from
the graphics experiment restores the CPU screen. Local AOT remains
opt-in, with the same original-disc and exact-image checks.

VdSwap now reads all ten PPC arguments, including the ninth and tenth
low-word save-area values, validates a resident RGBA8 2D frontbuffer and
translates its guest virtual alias into a physical fetch address. It writes
the 64-word ReXGlue/Xenia PM4 swap sequence (fetch register packet, swap
marker, NOP padding). The ring acknowledges a swap only after prior
accepted draws retire and the backend really presents the decoded image.
The native renderer uses the existing immutable texture cache and
captured GXM surface association, preserving correctness if the guest
writes through any physical alias. It does not present an arbitrary
current render target in place of the requested frontbuffer.

Triangle now exercises an actual final 960x544 tiled resolve followed by
that ordered swap packet, in addition to the existing offscreen resolve
and clipped composition. Current supported scanout is single-layer
RGBA8, with 2D tiling or linear pitch, endian and swizzle decode. Other
frontbuffer formats are explicitly unsupported. Guest-visible resolves
still incur CPU readback and retiling; no measured Vita performance claim.

The virtual fixed 960x544/60 Hz display info/gamma, engine lifecycle,
system-command-buffer tokens, identity scaler and display-mode APIs
are implemented for the represented subset. Graphics callbacks run on
a dedicated cooperative guest worker at IRQL2. The virtual vblank
cadence is approximately 60 Hz; ordered PM4 interrupt source-1 events
are queued with finite backpressure after preceding work retires.
No actual Xbox microcontroller, hardware interrupt registers, multi-CPU
interrupt affinity, or arbitrary graphics notification API emulation.

## M19 — XMA MMIO and optional ARMv7 decoder

The runtime now dispatches XMA at 0x7FEA0000 and Xenos at 0x7FC80000
independently using the existing guest-memory MMIO ABI. XMA includes a
320-slot, shared physical 64-byte context array, little-endian register
transactions, the global lock/unlock, context kick/disable/clear commands,
and context creation, release, physical-address mapping. GPU ring
initialization/shutdown no longer replaces the XMA dispatcher.

The optional compressed-audio path uses ReXGlue's pinned LGPL FFmpeg
`xmaframes` decoder. Codec state is allocated only when a context actually
has valid input/output; compressed frames are assembled from guest DMA
packets, decoded to big-endian PCM and written to the bounded output ring.
The ARM FFmpeg API is isolated behind a scalar C ABI because VitaSDK's
default short-enum ABI is incompatible with FFmpeg's int-sized assumptions.
No game-specific audio streams are required for the generic tests.

```sh
git -C /path/to/rexglue submodule update --init --depth 1 thirdparty/FFmpeg
VITA_REXSDK=/path/to/rexglue VITASDK=/path/to/vitasdk \
  bash tools/vita/build-xma-codec.sh vita
VITA_REXSDK=/path/to/rexglue bash tools/vita/build-xma-codec.sh host
VITA_XMA_FFMPEG="$(pwd)/out/vita/xma-codec-host/build" \
  VITA_REXSDK=/path/to/rexglue bash tools/vita/test-host.sh
```

For a native build, set `VITA_XMA_FFMPEG` to the absolute
`out/vita/xma-codec-vita/build` path in addition to the existing VitaSDK,
ReXGlue, GXM and optional local AOT options. The source revision is
[0604b464c7cb4ebc94940cf1f324a3b26b87717c](https://github.com/wmarti/FFmpeg/tree/0604b464c7cb4ebc94940cf1f324a3b26b87717c)
as recorded in the ReXGlue FFmpeg submodule; the build script obtains
the revision from that checkout, not an arbitrary installed decoder.
The license is included in decoder-enabled packages, and the script
rebuilds the two static libraries from source. Builds without the optional
decoder support context/control operations but explicitly reject active
compressed decoding.

Limitations: currently only non-looped mono/stereo streams are handled,
with bounded two-packet frame assembly and the decoder-delay carry.
Cross-buffer starvation, end-of-stream carry, loop/subframe behavior and
actual compressed game audio require real-media validation. Unknown
device registers remain fail-closed. No claim of first frame or verified
in-game audio.

## M20 — batch AOT control-flow and import audit

A generated function-entry-only scheduling quantum cannot service a guest
polling loop inside a single compiled function. The local CFG instrumentation
pass detects backward branches in ReXGlue's goto-based output, inserts
safe points at their target blocks, and tags every generated entry with its
guest address. It preserves branch instructions, conditions, registers and
memory operations. Each 256 sites it polls the cooperative runtime; a
500-us host-time throttle bounds native handoffs. GPU command processing
continues during guest critical regions without switching guest CPU threads.

For a local generated core, the repeatable batch pipeline is:

```sh
python3 tools/vita/prepare_codegen.py /path/to/generated out/vita/armv7-generated
python3 tools/vita/instrument_codegen.py out/vita/armv7-generated \
    out/vita/armv7-scheduled --report out/vita/cfg.json
VITA_AUDIT_OUT="$(pwd)/out/vita/scheduled-objects" \
    bash tools/vita/compile-generated-audit.sh out/vita/armv7-scheduled
python3 tools/vita/audit_aot_coverage.py out/vita/cfg.json \
    out/vita/scheduled-objects/unresolved.txt --json out/vita/coverage.json
python3 tools/vita/audit_aot_graph.py out/vita/armv7-scheduled \
    out/vita/scheduled-objects/unresolved.txt --entry 0x8221ddb0 \
    --json out/vita/reachability.json
```

The comparison uses real undefined import symbols from the compiled object
set, implemented export declarations, static call sites, and direct reachability
from the linked entry. Indirect calls, callbacks, runtime branches and
GPU packets built from asset data cannot be solved by this static analysis;
an absent direct path is not evidence of unreachability.

M20 implements virtual filesystem aliases confined to mounted storage,
title-object membership, SHA-1, balanced virtual L2 locking, local XAM
message completion, real local device capacity selection, title exit, and
honest offline sign-in/achievement results. No additions alter the ISO/XEX
verification requirement. Remaining unsupported APIs still stop explicitly.

A local AOT build records a heartbeat roughly every two seconds, showing
the last sampled guest site, active task, last import and LR, MMIO address,
GPU ring read/write positions, presented-frame count and scheduler yields.
The watchdog reads only atomics from a separate host thread; it does not
inspect guest RAM or force a timeout. Phase 1 = guest, 2 = import, 3 =
scheduler/GPU pump, 4 = MMIO; a sample may be taken between updates.
No game-specific generated code or audit inventory is committed.

### M21 startup compatibility

The verified title mount now establishes the standard Xbox optical-drive
alias `D:` in addition to `game:`. Opens relative to registered read-only
directory handles are supported, with no drive changes, absolute paths,
or parent traversal. The private preflight reached an actual directory
open before asset access; the Linux fixture exercises the identical
access/options and reads a real registered fixture file.

Virtual heap commits use reclaimable 64 KiB backing chunks. A large-page
decommit returns that backing to the allocator; ABI buffer validation accepts
scattered guest pages without relaxing permissions or alignment. Raw
contiguous spans remain required for physical GPU buffers and codegen
vector loads. Fixed commit-only requests into an unreserved range establish
a reservation; recommits preserve bytes while updating protection.
Vita allocations of at least 1 MiB may use native user-RAM memory blocks
if sufficient free memory is reported; other allocations use aligned
newlib heap backing. The nominal 160 MiB backing ceiling can grow by at
most 64 MiB while preserving 32 MiB reported native memory headroom.
Actual allocation failure is still returned honestly.

On Vita, scheduler handoffs signal a counted semaphore for the selected
task instead of broadcasting condition-variable notifications. A bounded
native delay handles all-blocked finite deadlines. Linux retains its
condition-variable handoff path; finite deadline and allocator regressions
are part of the host runtime test. The `VM` heartbeat reports allocation
count, failures, last request flags/size/status, backing and peak estimates,
and scheduler idle polls. No frame is fabricated; all original disc
verification and fail-closed import checks remain intact.

### M22 bulk guest memory

Large virtual commits now use up to 8 MiB storage segments carved into
independently mapped, reusable 64 KiB slices. The allocator acquires
all backing before publishing pages or zeroing memory. Holes returned
by virtual decommit are reused even across reservations; a segment is
released to its backing allocator once its final slice/alias is gone.
Physical and DMA allocations keep the existing contiguous contract.
Backing accounting separates live guest bytes, actual retained bytes,
native bytes, and reusable capacity, so partially free segments cannot
silently exceed the real guest budget.

The Vita build uses an 80 MiB newlib heap for host runtime and small
allocations; larger buffers and virtual segments prefer native memblocks.
Native segment allocation can shrink to fit fragmented memory before
falling back to the heap. The guest budget is 160–288 MiB according to
reported free native RAM, with a 256 MiB lower ceiling when at least
192 MiB native RAM is reported free. Real allocation errors remain
errors. The new VM heartbeat includes `retained`, `native`, `reusable`,
`segments`, `why` (1 budget, 2 virtual address space, 3 host backing,
4 narrowly cached backing failure) and `cached`. A 200 ms cache of an
identical rounded request avoids re-acquiring/rolling back a huge
allocation up to 64 times during one guest heap sizing probe.

Tests include a host replay with 104,337,408 bytes precommitted and a
150 MiB commit-only CRT allocation, plus a host syscall shim compiling the
native memblock branch with a finite memory budget and disabled heap
fallback. It verifies successful native allocation, smaller segments
under fragmentation, and transactional failure/recovery. It is not an
actual Vita3K execution test.

### M23 Xenos bin programming and Vita memory placement

The M22 owner run reached the command stream beginning with
`c0006000 ffffffff c0006200 ffffffff c0006100 00000000 c0006300 00000000`,
followed by a type-0 register write. These are four writes to the
64-bit PFP bin mask/select. Implement the split commands 0x60–0x63,
combined high-then-low commands 0x50/0x51, and the type-3 predicate
bit using intersection of the two masks. A false predicate consumes
the framed packet with no state change, including skipped indirect
buffers, writes and draws. An executing unsupported opcode still stops.
Predicated synthetic XE_SWAP commands are skipped, following pinned
ReXGlue behavior. Initialization resets both masks to 0x00000000ffffffff.
The zero-context update and address-free deallocation/completion/cache
flush events are ordered against real backend retirement. The remaining
screen-extent, visibility and depth-sample queries need actual query
semantics; no visible/sample values or fake frames are generated.

Vita's physical RAM specification is 512 MB main + 128 MB video RAM,
but those totals do not describe its available application memblocks.
The M22 Vita3K report was 298,844,160 free user bytes (285 MiB) with a
288 MiB logical guest backing budget, before the runtime's other costs.
GXM now prefers CDRAM for large color and depth/stencil render surfaces,
respecting 256 KiB granularity and an 8 MiB reserve, with allocation
fallback to uncached user RAM. Retain scanout's existing CDRAM policy;
do not switch guest backing or small texture allocations wholesale to
CDRAM. Report free CDRAM with the initial native-user-memory report.
This is a hardware-oriented memory placement policy, not an observed
performance gain on hardware.

At 960x544 there are 522,240 pixels (approximately 56.7% of 720p).
The application aims to use the native GXM rasterizer and reusable
shader/texture snapshots, not reproduce Xenos GPU timing or all of its
eDRAM behavior. The CPU-side vertex specialization, endian conversion,
tiled resolve readbacks, synchronous submission/retirement and guest
scheduler may dominate frame time even with relatively light assets.
The current renderer's shader and state subsets are still limited.
A 60 Hz scanout target is not a claim of 60 FPS gameplay; profiling on
real hardware will only be meaningful after valid frames are observed.
Sources: pinned ReXGlue command_processor.cpp and xenos.h; VitaSDK
psp2/kernel/sysmem.h and gxm.h; Sony's PCH-1000 specification
(https://sonyinteractive.com/en/corporate/release/2011/111019b.html);
Microsoft/IBM Xbox 360 hardware architecture presentation
(https://old.hotchips.org/wp-content/uploads/hc_archives/hc22/HC22.23.215-1-Jensen-XBox360.pdf).

### M24 — batch Xenos-to-GXM draw-state comparison

The M23 owner log now stops at `c0003601 00030088`: predicated
DRAW_INDX_2, auto-indexed three-vertex rectangle list. The trailing
words are command-stream context, not a register dump. An offline
inspection of the owner's local executable found analogous static
rectangle templates for EDRAM convert and no-write copy operations,
but does not establish which live register values caused the failure.
The following contract fixes were made together rather than adding a
success-only opcode stub:

| Xenos contract | Vita implementation in M24 | Remaining limitation |
| --- | --- | --- |
| Rectangle/quad primitives | Two triangle lowering, including per-vertex affine fourth corner for axis-aligned/right-angle rectangles with equal homogeneous W | General projected rectangles, line/point topology and arbitrary shaders |
| Screen/window scissor | Signed window offsets, clipped scissor and surface bounds; 8192 reset is not a surface dimension | Complex viewport/multi-target inference |
| EDRAM copy and clear | 8-pixel aligned signed resolve region; HiZ pitch independent from color pitch; single-sample selection; initial non-aliased EDRAM modeled as opaque black; first full clear creates real target | MSAA, overlapping/multiple render targets, depth resolves and partial clears |
| Null copy | Only supported no-destination, no-clear rectangle form; ordered retirement, no fake draw or frame | Other null-copy state remains fail-closed |
| RB blend and channel mask | Independent RGB/alpha factors and ops, GXM ABGR mask conversion, bounded cached fragment variants, host reference oracle | Constant factors and unsupported modes |
| Depth-only render mode | Mask color output and specialize VS without requiring a PS | Stencil, alpha test, complex VS/PS |
| Rejection context | Current draw registers plus reason appended to pending-packet report | Does not imply complete GPU emulation |

References checked: pinned ReXGlue graphics/util/draw.cpp,
graphics/registers.h, graphics/xenos.h and SPIR-V translator;
VitaSDK psp2/gxm.h and libvita2d. GXM provides native blend factors,
ops, color write masks, viewport/scissor, depth and rasterization; it
does not implement Xenos PM4, eDRAM tile aliasing or its shader ISA.
The implementation caches at most 48 fragment variants per pipeline
and retires old variants only outside a scene. Initial opaque black
is a deterministic model of undefined initial color, not a guarantee
about actual Xbox EDRAM. No claim is made that the failing live command
has the exact same copy mode as the offline templates.

The Android repo's D3D_MAP.md and PLANO_RENDER_NATIVO.md document a
known 1280x720 -> 320x184 -> 160x96 -> 80x48 render chain and a
higher-level D3D hook strategy. The current raw PM4 bridge still limits
individual target/texture dimensions to 1024, so 1280x720 guest
intermediates are a known outstanding issue even when the native display
is 960x544. Next structural work: decouple guest logical pitch/extent
from output resolution with a pixel/byte budget, reuse native RTs
across resolves, implement actual EDRAM alias/MSAA/depth state where
needed, and evaluate an optional D3D-level GXM path using the known hook
map and title-specific shader inventory. A native shader path and
GPU-local resolve/bloom should reduce the current CPU specialization
and tiled memory conversion costs. Don't assume a 60 Hz panel means
60 FPS, nor infer hardware timings from Vita3K.

Validation: Linux runtime 281/281, loader/graphics 298/298 (11 new
checks), tooling 11/11, ARMv7 math 124,584 cases plus rounding mode,
native backing shim all checks. Native Cortex-A9 hard-float ELF
built with the existing 45 local AOT objects and unchanged 17 unresolved
import traps; ZIP verified. New native GXM variants were cross-compiled,
not executed in Vita3K here. No original ISO is available in this
workspace, so the owner's next run is required to validate game boot.

### M25 — multisample guest layout, pre-transformed vertices, stencil

The M24 owner's rejected `c0003601 00030088` is a color/depth
rectangle (RB_MODECONTROL=4), not an EDRAM resolve (6). The live
register state is more informative than the earlier offline templates:
RB_SURFACE_INFO=0x05020140 (320-pixel pitch, 4x samples, HiZ hint),
RB_DEPTH_INFO=0x710, PA_CL_VTE_CNTL=0x300 (already divided XY/Z,
viewport transform disabled), RB_DEPTHCONTROL=0x8777 (always depth
and stencil test, depth write, stencil replace on pass), PA_SU_VTX_CNTL=4
(D3D zero pixel center), vfetch word1=0x10000056 (21 dwords, endian2,
reserved bit28). The stale 640x480 viewport must not set the target
size. Reference: pinned ReXGlue registers.h, xenos.h,
graphics/util/{draw.cpp,draw_extent_estimator.cpp}, shader interpreter
and ucode.h, and VitaSDK GXM public header.

- Preserve actual guest 2x/4x tile accounting: 2x doubles sample rows;
  4x doubles rows and columns. The observed layout can hold 240 rows
  at 320 pitch before the depth allocation reaches EDRAM's end.
  For a reset scissor with disabled Y viewport, infer a bounded,
  non-aliased extent from that capacity; finite scissors are not
  treated as the reset. Native rasterization remains single-sample
  intentionally, both for GPU fill and memory budget. Sample resolves
  use the single representative color; AA edges and individual
  sample values are approximate, not exact MSAA emulation. Overlap,
  wrap and actual sample-dependent EDRAM still fail closed.
- 0x300/0x700 screen-space vertex exports with unit W lower through
  the default native viewport, signed window offset and D3D half pixel
  correction. Preserve the existing homogeneous matrix fast path.
  Arbitrary W and mixed viewport enable combinations remain unsupported.
- Stencil compare, all eight update operations, bit masks, reference,
  depth-fail and pass handling in GXM and independent CPU reference.
  Initialize and preserve D24S8 storage across scenes; nonzero stencil
  clear supported with depth clear. Native two-sided state follows
  winding mapping, not verified on physical Vita. Alpha test still
  unsupported.
- Ignore reserved vfetch descriptor high bits, using 24-bit dword
  count and checked physical bounds. Support compiler mini fetch with
  inherited validated slot/stride, keep swizzle, float fetch flags,
  literal 0/1 exports and per-vertex expression positions using
  existing bounded DAG; MIN/MAX added alongside ADD/MUL/MAD.
  Scalar result/predicate/address/kill operations and non-unit
  W in CPU position path still fail closed. Preserve fast matrix path.
- Guest intermediate render targets, fetches, resolves and scanout
  descriptors allow axes to 2048 provided aligned RGBA storage is
  no more than 4 MiB. Thus 1280x720 fits, 1920x1080 does not. Vita
  display remains 960x544; no increase to decoded allocation budget.
- Small rejected shaders can include their live words locally in the
  owner's stop log. No title shader blobs are committed.

Regression: a synthetic 27-dword VS and 9-dword PS, 84-byte
pre-transformed rectangle with mini fetch, literal W and arithmetic
position, the owner's observed register values (explicit synthetic
stencil ref/mask and mapped test address), clipped native-resolution
presentation contract, stencil replacement and compare after scene
retirement, nonzero stencil clear, all-sample guest resolve; 2x/4x
tile extents and 720p budget. These are independently authored
fixtures, not the actual title's shaders. Offline PE scan did not
reliably identify the live shader pair. Native GXM functions compile
but their runtime behavior needs Vita3K confirmation.

Validation: 281/281 Linux runtime, 307/307 loader/graphics, 11/11
tooling, 124,584 arithmetic cases plus nondefault rounding, native
backing shim all checks. Cortex-A9 hard-float ELF and VPK archive
verified; 45 existing owner-local AOT objects linked, 17 unresolved
import traps unchanged. Original-disc gate unchanged. No game ISO
local, no in-game frame claimed.

Next structural issue: render-target reuse/overlap; allow replacing
aliasing regions only when overwritten and track stale tile contents
rather than returning fake black for previously used EDRAM. Shader
translation remains a subset. D3D-level interception and native shader
pipeline remain the intended broader performance direction, and
60 FPS is still unmeasured.

### M26 — Xenos vertex fetch contract, scene budgets, EDRAM ownership

The owner's new log is now a live, small VS/PS capture. The pinned
Xenos instruction fields and the Android fork's ESTADO.md (0041)
identify the XDK Clear shader structure: position and color from
a 28-byte interleaved stream, position export and color export.
The full vfetch writes position to r1; the mini vfetch writes color
to r0, overwriting the original vertex index *after* address creation.
A scheduled ALU slot with neither write mask set is inert for safe
vector arithmetic and scalar RETAIN_PREV. The M25 specialization
incorrectly rejected those two cases. A local-only replay using the
owner's captured pair with independently generated vertex data passes
the reference rectangle, stencil, resolve and binding tests. Raw
captured microcode stays out of git.

This is a contract audit, not a new PM4 opcode bypass. Hardware/backend
differences driving the implementation:

| Guest Xenos contract | Native Vita/GXM implementation | Outstanding |
| --- | --- | --- |
| Full/mini vfetch address reuse, temporary lifetime | Preserve last validated index-derived address; track whether r0.x still contains index; allow r0 destinations and write-free safe ALU scheduling slots | Relative/index expression/predicated fetch, memory exports |
| 15 vertex formats (pinned Xenos VertexFormat) | Byte-order aware packed 8/10/11/16/32-bit unsigned/signed integer, UNORM, SNORM, alternate signed fraction, f16/f32, exponent adjustment; zero unavailable components and apply literals after conversion | General vertex ISA, arbitrary W/multiple varyings and native GPU-side geometry translation |
| 2048 addressable EDRAM tiles, real aliasing across targets | Historical tile ledger, retire before replacing, prove full color/depth/stencil coverage; preserve resolved immutable textures even when native target is freed | General byte-for-byte ownership transfers for partially written/overlapping/differently formatted surfaces |
| 4x Clear then 1x target reinterpretation | Transfer uniform planes via native clear when both views share exactly the same physical sample grid and bases, including separate depth-only clear; a partial or nonuniform update invalidates proof | General transfer of per-sample geometry, mixed color/depth bases, 64bpp/MRT, depth copy |
| Large ordered ring and heterogeneous draws | Bounded native scenes; retire and retry one accepted draw on capacity pressure without advancing unaccepted guest packet or losing depth/color/stencil | A single oversized draw, asynchronous native command submission and resource upload optimization |
| Unified programmable guest shaders | Existing bounded expression vertex path + generic GXM color, texture and tinted pixel pipelines | General scalar/vector predicates, kill/alpha test, multiple samplers, texture-dependent postprocessing and full shader translator |
| Xenos tiled textures and render-to-texture | Existing checked tiled/endian conversions, BC decode, immutable resolved image/native alias cache | More formats/mips/cube, true GPU-local resolves and compressed native textures |
| 512 MB unified Xbox allocation vs split Vita memory | Existing measured guest arena limits, single-sample native targets and caps on target count, surfaces and batch memory | Real hardware memory and fill-rate profiling; guest virtual heap tuning and further scene/pipeline reduction |

Audit sources: pinned ReXGlue graphics/format/ucode.h,
graphics/xenos.h (VertexFormat, SignedRepeatingFractionMode),
pipeline/shader/{interpreter.cpp,spirv_translator_fetch.cpp};
VitaSDK psp2/gxm.h; Xenia src/xenia/gpu/{ucode.h,xenos.h,
draw_util.cc,dxbc_shader_translator_fetch.cc}; Android docs
D3D_MAP.md and ESTADO.md (0041–0047). The latter already identifies
the 4x clear -> 1x transition and later depth/color restore chain,
~33 shaders observed in one profiling run, and costly multiread
postprocessing. Never skip those draws merely because their shaders
or state are not supported. A dedicated offline shader compiler and
higher-level GXM path using known D3D draw/resource entrypoints are
the structural way to address that remaining inventory; the current
runtime only specializes a subset.

Use single-sample native surfaces at this stage, with 960x544 output.
The physical sample-grid carry is exact only for proven uniform
planes under matching sample-space dimensions; do not substitute
black for stale EDRAM or approximate nonuniform transfers as clears.
Neither a 60 Hz output nor the game originally being PS2 ensures
16.67 ms presentation on real Vita hardware. No timing claim until
there are real frames and hardware measurements.

Validation: 281/281 host runtime checks, 324/324 public loader and
graphics checks (+17), and separate 324/324 private replay with the
owner's exact VS/PS pair substituted into the original fixture.
Tooling 11/11, 124,584 ARMv7 arithmetic cases including rounding
mode check, native backing shim all passed. Cortex-A9 hard-float
ELF/ZIP checked; same 45 local AOT objects, same 17 unresolved import
traps. ISO verification and installation paths unchanged. Game boot
and native scene execution cannot be verified here without the
owner's ISO in Vita3K.

## M27 — programmable Xenos shader path and whole-executable coverage audit

The live `DRAW_INDX` failed because the shader pair is not reducible to
the old native color/texture/tint signatures. Instead of adding another
signature, the runtime now decodes and caches a bounded programmable
instruction stream and executes it on ARM when the fixed GXM pipeline
cannot represent the shader. The native fast path is retained. In local
AOT mode only, an independent CPU target shadow preserves prior color,
depth and stencil; the first programmable draw switches the game targets
to the CPU reference renderer, while actual display presentation still
uses GXM at 960x544. No visible draw is silently skipped or substituted
by an artificial screen.

### Verified coverage (owner-local, no shader data in git)

The offline coverage tool reads ordinary shader containers from an
already decoded owner-local PE, using the virtual/physical segment layout
described in XenosRecomp's `shader.h`. It passes their microcode to the
same decoder and prints only aggregate counts:

| Inventory | Structural result |
| --- | --- |
| Embedded pixel shader containers | 74/74 decoded |
| Embedded vertex shader containers | 34/34 structurally decoded |
| Vertex templates requiring runtime fetch patching | 34/34 |
| Largest decoded VS / PS instruction stream | 148 / 85 |
| Pixel programs using textures | 59/74 |
| Most distinct texture slots in a pixel program | 4 |

The 34 vertex templates have unpatched format/stride placeholders, not
executable fetch declarations. Offline audit mode marks them and refuses
execution; live shader uploads must have fully valid fetch encodings.
Containers and runtime-created microcode are distinct. This is a
structural coverage result, not a claim of correct rendering of every
shader, every live D3D helper, or every material. The captured live
VS/PS pair (not copied to git) separately passed decode, full/mini
slot-95 fetch, position and two-interpolator export, both predicate
branches against independent expected RGBA, and a private PM4 replay
using the reported draw state and generated vertex data, retired into
a 640x480 reference EDRAM target.

Run the aggregate-only audit with the existing owner-decoded PE:

```sh
g++ -std=c++17 -O2 -Wall -Wextra -Werror -I vita/include \
  tools/vita/audit-shader-coverage.cpp \
  vita/src/{xenos_program,gpu_ring,guest_memory,kernel_memory}.cpp \
  -o out/vita/audit-shader-coverage
python3 tools/vita/audit-shader-coverage.py /path/to/owner/image.pe \
  out/vita/audit-shader-coverage
```

### Cross-platform graphics contract

| Xenos requirement | M27 approach | Remaining native/backend gap |
| --- | --- | --- |
| Unified vector/scalar ALU microcode, masks/swizzle/negate, predicate and prior scalar, special exports | Decode bounded instruction groups, paired ALU, supported scalar/vector ops, sequential conditional EXEC, full/mini vertex fetch and immutable constant snapshots | Native GXP lowering; loops/calls/jumps, memory export, depth/MRT export, and unverified special ALU details |
| Multiple vertex outputs and reciprocal W control | Clip coordinates reconstructed per PA_CL_VTE_CNTL, up to 16 float4 varyings, smooth perspective-correct interpolation and homogeneous clipping | Flat/centroid distinctions, point/line geometry and additional system-generated inputs |
| Multiple texture samplers and offsets | Base-level 2D; normalized/unnormalized coordinates, signed half-texel offsets, existing checked format/tile/endian decode, immutable texture snapshots | Mips/LOD derivatives, cube/3D, nonuniform filtering, gamma and other texture modes |
| Blend/depth/stencil and alpha rejection | Existing state lowering, shader kill and alpha test before reference-plane writes | Per-sample MSAA/alpha-to-coverage, further blend factors and exact depth precision |
| Xbox eDRAM and Vita split user RAM/CDRAM | Preserve proven uniform alias transfer, bounded scene budgets, CPU shadow to avoid dropping prior target contents when falling back | Arbitrary partial EDRAM ownership transfers, native GXM render-target-to-texture and GPU shader resource management |

CPU fallback is for functional bring-up, **not** a performance target.
An emulator or physical Vita can be very slow with CPU fragment
evaluation; the compiled game still runs separately as ARM AOT.
The next architecture effort is offline native GXP shader compilation
and resource binding for the actual instruction inventory, then high
level render interception and performance measurement. The Android
repository's `docs/D3D_MAP.md` and `docs/ESTADO.md` describe the
D3D draw/resource interception points and observed render passes.
References: pinned ReXGlue `graphics/format/ucode.h`,
`graphics/registers.h`, `pipeline/shader/interpreter.cpp`, XenosRecomp
`XenosRecomp/shader.h`, VitaSDK `psp2/gxm.h`, existing pinned
open-shacccg experiment (not a validated complete Vita compiler).
No gameplay or 60fps claim until measured.

All original-media checks and data import paths are unchanged. Private
local AOT objects, original executable, PE and shader bytes remain
outside source control. On a programmable retirement the test build
logs `AOT GRAPHICS PROGRAMMABLE CPU FALLBACK (GXM SCANOUT)` once.

## M28 — viewport, clipping and sampler state compatibility

M27 advanced past the previous shader-specialization failure. The next
draw had PA_CL_VTE_CNTL=0x400 and PA_CL_CLIP_CNTL=0x90000: raw W,
viewport transform disabled, D3D clipping convention, clipping disabled.
The previous code accepted only four complete VTE register words.

This pass decodes the six viewport enable bits independently, reconstructs
homogeneous coordinates for all eight XY/Z/W format combinations, supports
both D3D and GL depth conventions, and applies signed window and half-pixel
offsets. With clipping disabled, guest screen coordinates are mapped into
the actual target bounds rather than clipped to the original [-W,W]
volume. Depth is clamped after interpolation. With clipping enabled the
original guest homogeneous clipping volume is preserved before viewport
mapping. Active user clip planes and unsupported boundary modes still
fail explicitly. Native GXM, reference viewport, and PM4 fixture Y-scale
construction now explicitly convert unsigned heights to float before
negating them; the earlier unsigned negation could produce a huge positive
scale, especially affecting initial native presentation/scissor lowering.

The sampler decoder separates texture storage constraints from sampling
state: unused mip address/LOD and base-map mip_filter fields are no longer
rejected merely for being nonzero. All eight U/V addressing modes have
a bounded CPU sampling path, with black or white border; native GXM can
also express mirror-once edge clamp. Mixed min/mag no longer aborts the
programmable path: the temporary base-level reference policy uses bilinear
if either filter requests it. This is deliberately not derivative-driven
LOD/mixed filtering or a claim of identical hardware sampling at border
ties. Active mip chains, packed storage, anisotropy above 1:1, signed /
gamma formats, YUV border colors, and exponent adjustments remain explicit
boundaries. Clip-disabled target sizing now avoids deriving the allocation
from stale viewport state when the screen scissor is reset.

Safe early depth/stencil tests skip CPU fragment instruction evaluation for
occluded pixels only when shader decode proves no kill instruction is
present, and alpha test is disabled. Shader discard and alpha-test paths
retain late testing. This does not make CPU rendering a 60 fps backend.

Reference contracts: pinned ReXGlue graphics/registers.h (PA_CL_VTE_CNTL,
PA_CL_CLIP_CNTL), graphics/util/draw.cpp (GetViewportInfo), graphics/xenos.h
(xe_gpu_texture_fetch_t, ClampMode, TextureFilter); VitaSDK psp2/gxm.h
(SceGxmTextureAddrMode, sceGxmSetViewport). The six enable bits, independent
format bits, clip modes and depth conventions are covered by exhaustive
original-data tests rather than additional shader or register signatures.

The owner-local PE contains two embedded 147-dword pixel programs;
one has no sampler and the other uses slot 0. Both decode and retire an
independent 640x480 CPU raster test with generated varyings, constants and
textures. Their length alone does not prove that either is the precise
runtime-uploaded program, so this is bounded compatibility coverage, not
a replay of the entire failing game scene. The new PM4 regression uses
the reported VTE/clip state with independently authored microcode, and
tests actual pixel writes. Original media gate and title ID are unchanged.

The next large architectural gap remains native GXP lowering, nonuniform
EDRAM ownership transfers and real render-to-texture/resource residency.
The user trace has about 250 MiB of backed guest memory already, and still
zero swaps. Keep scene/texture/guest backing budgets bounded and avoid
claiming speed or gameplay from host tests.

### M29: shared physical EDRAM ownership

The reported 320x240 4x -> 640x480 1x bind (RB_SURFACE_INFO
0x0a000280, RB_COLOR_INFO 0, RB_DEPTH_INFO 0x710) was not a new
opcode or shader signature. Logical host surfaces with different pitches
refer to the same physical Xenos tiles. The prior backend rejected that
transition when the old contents were not uniform.

The AOT reference backend now uses a sparse, persistent 2048-tile
archive, with 80x16 32-bit sample words per tile. Color and packed
D24S8 depth use the Xenos tile order, including the depth half-tile
swap. Logical surfaces are materialized from physical tiles, and
retired on overlap or LRU pressure (maximum four live surfaces).
Per-pixel color channel, depth, and stencil write masks preserve
untouched sample words and bit lanes across rebinding and eviction.
This handles altered pitch, color/depth reinterpretation, and changed
1x/2x/4x sample grids without adding render-target signatures.

The resolve path supports stale aliases, sample selection / color
averaging, raw D24S8 copies, independent partial color/depth clears
after the copy, and D24 texture decode/sampling without first reducing
depth precision to eight bits. The GXM backend switches to the
reference renderer for required transfers and retains GXM scanout.
Full archive payload including validity masks is bounded at 10.32 MiB
(2048 * 5280 bytes, excluding pointer table and allocator overhead).
The ordinary native-only fixture retains its previous strict behavior.

Reference comparison: ReXGlue/Xenia graphics/xenos.h and registers.h,
graphics/util/draw.cpp, pipeline/shader/spirv_translator_rb.cpp,
and D3D12 texture cache depth swizzles. VitaSDK GXM and vitaGL are
host raster APIs, not Xenon EDRAM implementations. XenosRecomp's
HLSL/DXIL/SPIR-V output is not Vita GXP; open-shacccg and psp2spvc
are potential compiler components, not a complete Xbox 360 to Vita
translation runtime. Prefer these subsystem contracts to a lookup table
of title-specific register combinations.

Limitations: geometry still rasterizes one representative sample per
pixel and replicates written lanes in multisample targets; preserved
physical sample words are accurate but this is not true per-sample
MSAA rasterization. 64bpp/float-depth layouts, wraparound, simultaneous
overlap within one draw, advanced formats and native programmable GXP
lowering remain explicit boundaries. No claim of hardware speed or
actual game-frame rendering. The source regression replays the reported
target layout with independently generated geometry and shaders.

Validation: runtime 281/281; loader/graphics 367/367 (17 new checks);
tooling 11/11 and math/native backing regression checks from the initial
M29 pass. Final ARMv7 hard-float link with 45 owner-local AOT objects and
17 fail-closed runtime imports, VPK verified. Original ISO installation
and verification unchanged.

### M30: command completion / display initialization

M29 advanced beyond the EDRAM rebind. The next emulator trace reached
the scaler import and held the parent ring at RPTR=34, WPTR=67 with zero
presents, despite guest threads and audio continuing to execute. These
numbers are dword ring pointers (not frame or individual packet counts).
The trace did not identify the blocked packet, so M30 addresses the
documented synchronization contracts rather than inventing a fence value.

* SCRATCH_UMSK / SCRATCH_ADDR and SCRATCH_REG0..7 now implement ordered
  big-endian guest-memory writeback across Type 0, Type 1, SET_CONSTANT2,
  REG_RMW and COND_WRITE. The entire packet's destinations are validated
  before a mutation, and an enabled write cannot publish before older
  backend work retires. Ring, indirect-list and RPTR overlap remain
  rejected. Disabled lanes remain ordinary register writes.
* COHER_STATUS_HOST writes assert busy; WAIT_REG_MEM retires the actual
  queued work and then clears the status before comparing it. The texture
  cache already validates guest contents on reuse. Blocked/incomplete
  commands publish only the previously consumed primary read pointer.
* EVENT_WRITE_SHD bit 31 writes the virtual 60 Hz vblank count rather
  than the literal packet operand. Vblank status is high during the
  real serialized guest IRQ, with an explicit CP pump in that interval
  so a display wait cannot miss a short callback.
* PM4_INTERRUPT queues the actual CPU mask bits in ascending order.
  Guest KTHREAD+0xBF, PCR+0x10C and PCR processor mask reflect the
  interrupt CPU (vblank CPU 2); ordinary KeSetAffinityThread also
  updates that guest-visible state.
* VdInitializeScalerCommandBuffer emits an ordered, signature-checked
  local SCAL packet in the original reserved buffer and preserves the
  remaining NOP padding. It accepts validated nonidentity geometry
  instead of returning zero for every scaled/cropped display.
  When the subsequent VdSwap executes, source crop and output
  rectangle are mapped into a 960x544 textured quad, with a clear
  outside the destination and linear filtering. The Vita path uses
  GXM, not CPU frame resizing. Advanced hardware filter coefficients
  are not emulated.
* In the heartbeat, a nonretiring packet now includes the actual wait
  header, address, observed value, ref, mask and info where relevant.
  No busy-waiting or fabricated success for an unresolved memory fence.

Reference contracts: pinned ReXGlue command_processor.cpp
(WriteRegister, MakeCoherent, WAIT_REG_MEM, EVENT_WRITE_SHD), graphics
system DispatchInterruptCallback/MarkVblank, X_KTHREAD/X_KPRCB layout
and xboxkrnl_video.cpp scaler ABI. The scaler local opcode is an
explicit host extension, like the existing XE_SWAP, not a Xenos
hardware command. Unknown packets, invalid geometry and unsupported
resource formats remain fail closed.

Validation: runtime 292/292; loader/graphics 374/374; 11 tooling tests;
124,584 ARM math cases and native backing shim. Tests include a truly
blocked scratch fence, multiple register packet forms, masked scratch
write, coherence dirty/clean transitions, unsatisfied external memory
wait, IRQ mask ordering, vblank wait, and independent cropped 544p
presentation. The private host startup replay without the original
disc reaches an unmapped indirect target before the reported stall;
that is not a complete end-to-end game boot or evidence of actual
gameplay. Native programmable shader lowering remains outstanding.

The final nested-ring test verifies parent cursor 34/67 through the
scratch/coherency/vblank sequence and exactly once retirement to 67.
Final ARMv7 hard-float AOT link (45 owner-local objects, 17 explicit
fail-closed imports) and VPK archive validated. Media gate unchanged.

## M31 — command-processor register bank and conformance sweep

M30's emulator log now reaches the display controller command
`c0022100 00001841 fffff8ff 00000000` (PM4 REG_RMW on
D1GRPH_CONTROL), then shows writes to DC_LUTA_CONTROL (0x1930),
D1GRPH_PRIMARY_SURFACE_ADDRESS (0x1844), and D1MODE_MASTER_UPDATE_LOCK
(0x1838). The RMW rejected an unwritten register, although the pinned
ReXGlue RegisterFile constructor initializes the bank to zero. This was
a general CP reset contract problem, not a missing unique title shader.

* Separate CPU/MMIO and CP register reads from renderer state validation.
  Unwritten in-range shadow registers read as reset zero for RMW,
  register-backed conditional writes, WAIT_REG_MEM and REG_TO_MEM.
  Renderer reads still require explicit state, so absent fetch/target
  descriptors cannot silently become valid. Invalid aperture and protected
  ring transport destinations remain rejected.
* Treat a literal zero packet header as one padding dword as upstream
  ExecutePacket does, not as a type-0 packet with a payload. Correct across
  ring wrap and nested buffers. Retain the full bounded ME_INIT payload;
  WAIT_FOR_IDLE accepts its opaque one-word control operand.
* SHD timestamp events now accept documented VS/PS, cache flush,
  cache flush-and-invalidate and VS fetch completion, ordered behind
  the backend. REG_TO_MEM, MEM_WRITE and memory COND_WRITE cannot publish
  a fence ahead of prior accepted work. Do not fake query data.
* AOT installs an independent monotonic virtual display clock. The
  60 Hz counter and short blank window advance even if the guest IRQ
  worker is delayed or absent, with existing serialized IRQ assertion
  retained. Counter updates are elapsed-time based rather than counting
  guest callback invocations. The 1.5 ms blank window is a compatibility
  approximation, not a hardware scanline cycle model. Blocked transport
  gets a bounded 1 ms re-poll deadline even if guest threads all wait.
* Add an upstream dispatcher inventory tool:
  `python3 tools/vita/audit-pm4.py /path/to/rex-sdk`. It parses the
  pinned upstream Xenos enum and reference implementation, then compares
  the Vita dispatcher. It explicitly tracks gaps and fails if the gap
  list drifts. Currently 30/33 upstream-dispatched opcodes have a local
  handler; 14 enum-only opcodes lack an upstream handler as well. This
  is handler coverage only, not support for every operand/state variant.
  Remaining reference handlers: VIZ_QUERY, EVENT_WRITE_EXT and
  EVENT_WRITE_ZPD, which require visibility, extent and sample-count
  feedback from an actual renderer. No fabricated result/forced skip.
* Host regression includes the observed display-control shape (the
  truncated final register write's payload is independently constructed),
  40,825 independent RMW reset/source-mode cases across ordinary 13-bit
  register destinations; 96 comparison/endian combinations; fresh
  register read variants, zero padding, ordered memory and timestamp
  fences, clock-controlled WAIT without a guest IRQ and counter
  progression. Special state such as scratch, coherency and ring control
  has dedicated prior tests rather than random invalid side effects.

Public source references: ReXGlue v0.10.0
f5337cdc947ff6d4c4196737e2c807a48f2a1fc2, RegisterFile constructor,
ReadRegisterValue, ExecutePacket, ExecutePacketType3_REG_RMW,
ExecutePacketType3_EVENT_WRITE_SHD, ExecutePacketType3_WAIT_FOR_IDLE,
graphics register_table.inc and xenos.h Event/Type3Opcode.
Xenia's command processor is the parallel upstream reference; Mesa
Freedreno's adreno_pm4.xml helps corroborate related PM4 packet layouts,
but is not an Xbox 360 register map (different chips/semantics).
The Vita target remains 960x544; original media verification unchanged.

M31 final host validation: runtime 293/293, loader/graphics 387/387,
11 tooling checks, 124,584 ARM math cases, native backing shim, and
automated opcode inventory passed. Synthetic PM4 → EDRAM → 544p
resolve/scanout image matches the guest reference across ring wraps.
This does not constitute a real Vita3K game boot.

## M32 — texture-tail support and software renderer retirement cost

M31 owner emulator trace progressed to 60 guest swap completions at
roughly 0.1–0.2 FPS and stopped on a texture descriptor rejection.
GPU state identifies a BC2 (DXT3) base texture in the first fetch slot;
the recorded rejection combined several unsupported fields, so the
precise triggering bit was not captured. Guest backing was stable at
261,689,344 bytes with zero allocation failures. The uniform tan image
alone is insufficient to identify the movie, asset, or failing stage.

* Decode packed mip-tail base offsets for both tiled and linear 2D
  textures, including block-coordinate offsets for BC1/2/3. Align the
  base row pitch in blocks; honor BC alpha-to-one before swizzle. Treat
  absent mip storage as base-only. Cache identity includes packed and
  forced-alpha state. Actual non-base mip selection, signed/integer
  formats, exponent adjustment and storage border remain explicit gaps.
* Analyze pixel shader initial-register reads conservatively across
  conditional clauses and co-issued instructions. Only proven full
  unconditional writes kill a dependency. Skip unused interpolators
  and hoist input-independent pixel execution to one evaluation per
  draw (including discard/alpha behavior). Bulk-fill proven full-screen
  native color clears; hoist blend/write masks and bypass inert
  stencil/depth tests. This is not a native programmable GPU compiler.
* Use the representative color plane directly for sample-zero resolves,
  and avoid physical sample reads/averaging when the entire resolved
  word has been overwritten. Retain byte-identical resolved texture
  identities so existing GXM upload cache can reuse them.
* The owner log now includes sparse frontbuffer pixel samples and bounded
  per-frame timing windows (draw includes resolve, which may include
  submit; these counters are nested, not additive). This separates
  expensive guest drawing/resolve from native scanout and distinguishes
  uniform source content from incorrect native upload. Actual rejected
  draws report all present type-2 texture descriptors, not just words 0/1.
* Independent synthetic coverage: packed offsets and block pitch for
  linear/tiled RGBA8 and BC2, alpha override, missing mip address,
  constant versus varying shader inputs, exact color/depth/stencil/write
  mask comparison with forced per-fragment execution at 640x480.

Sources: pinned ReXGlue f5337cdc947ff6d4c4196737e2c807a48f2a1fc2,
`include/rex/graphics/xenos.h` (fetch fields), and
`src/graphics/pipeline/texture/util.cpp`
(GetSubresourcesFromFetchConstant, GetPackedMipOffset,
GetGuestTextureLayout). Native target remains 960x544, no game-specific
content modifications, no change to original disc verification.

Linux M32 validation: 293/293 runtime, 391/391 loader/graphics,
11 tooling checks, 124584 ARM math cases, native backing shim passed.
On the Linux host a 640x480 synthetic constant shader took 6,652 us
with hoisting versus 53,461 us with the general interpreter
(8.0x on this fixture, not a device FPS benchmark).

Final loader-only retest: 393/393, including a distinct four-color BC2
packed-tail pattern and rendered 320x320 reference image. Its 256 decoded
source pixels match independently computed expected colors. The second
synthetic shader benchmark measured 10,914 us versus 64,977 us (~6x)
under concurrent ARM build load.

## M33 — per-target hybrid native GXM and bounded resolve reuse

M32 owner Vita3K screenshot shows the loading-screen sprite (not verified
gameplay), with multi-second frame latency. The global permanent CPU
fallback was the wrong granularity: a single unsupported pixel shader
should not force all subsequent compatible draws to run in software.

* `native_lower` symbolically follows decoded Xenos shader instructions,
  including temporary registers, source modifiers, paired exports,
  boolean clauses, fetch swizzles, base-level filters and signed
  half-texel offsets. It recognizes constant color, U8-exact interpolated
  color and single-sampler affine UV / multiplicative tint expressions.
  The stock libvita2d GXP shaders execute the proven expression on GXM.
  Unknown operations affecting the output, predicates, discard, mixed
  samples, unsupported addressing and variable W remain explicit
  reference-path draws; no title shader signatures are embedded.
* Native runs group contiguous compatible draws. Native color is
  authoritative; per-target reference metadata tracks only depth/stencil
  writes and tests, not redundant CPU fragment shading. Handoffs copy
  color only when needed, preserving it through physical EDRAM
  retirement, resolve and alias changes. A native depth surface starts
  from a known uniform depth/stencil seed; nonuniform depth that cannot
  be imported losslessly selects reference rendering. Single-sample
  targets are eligible; multisample targets still retain the established
  representative-sample/physical backing model. Native raster edge and
  depth precision differences versus the reference metadata raster
  require owner emulator validation.
* Trim unused native textures per run. Repeated identity resolves compare
  both decoded pixels and the exact existing guest memory bytes before
  eliding the tiled write: stale/mutated guest buffers cannot be skipped.
* Base-level mip approximation now admits eligible chains with minimum
  LOD zero; nonzero minimum LOD and invalid mip modes remain explicit.
  This is a quality/performance compromise, not full mipmap support.
* `GPU HYBRID` logs cumulative native draws, CPU draws and color handoffs
  alongside M32's existing frame timing windows. More counts do not
  themselves establish GPU frame throughput.

Native shader programs are pinned generic MIT libvita2d shaders
(a8f15ab09d5233f0a4e4ad0e8f6ade0da888cbed); VitaSDK GXM surface,
shader-patcher and depth APIs provide the target-side implementation.
This is not a complete Xenos-to-USSE shader compiler. It does not yet
solve general varying-W 3D geometry, per-pixel alpha discard, complex
multi-sampler ALU or synchronized CPU/GPU resource hazards; CPU fallback
remains necessary. No changes to ISO verification or game assets.

Linux validation: 293/293 runtime, 400/400 loader/graphics, 11 tooling
checks, 124584 ARM math cases and the native backing shim passed.
The independent one-sampler fixture compares original programmable
and lowered color/depth/stencil arrays exactly, tests metadata-only
rendering and physical EDRAM color roundtrip, and rejects varying W.
The synthetic 640x480 constant-shader benchmark (M32 hoist) measured
6.816 ms versus 49.960 ms on this host. This is not a Vita FPS result.
The M33 ARM hard-float VPK archive validates and includes local AOT
mappings privately; the reference PNG displays the synthetic four-color
texture fixture, not a GPU or in-game capture.

## M34 — homogeneous textures, GPU alpha rejection, MSAA and depth ownership

M33 still could not accelerate many otherwise simple guest draws because
stock libvita2d vertex inputs assume W=1, and its texture shader does not
discard fragments. M34 expands the native shader repertoire without
embedding any game shaders or resources.

* Two generic GXP programs are produced by the pinned MIT open-shacccg
  revision 26da8ebc44717147d002c60d4a80cd6604aace7f, using its independently
  checked Machine IR profiles: float4 position + float2 TEXCOORD0
  passthrough, and texture × uniform tint with alpha comparison/kill.
  See `tools/vita/generate-native-shaders.cpp`. The deterministic source
  arrays and license are included; `tools/vita/test-open-shader.sh`
  regenerates and byte-compares them. GXM registration, linking and
  an actual 32×32 offscreen color/alpha/UV sanity check must all pass
  before the new capabilities are enabled. Any rejected optional
  profile stays on the simplified/reference CPU path.
* Preserve homogeneous W for textured geometry and perspective-correct
  UVs. Constant-color or depth-only geometry may safely divide by W
  when clipping is representable. Native clipping preserves W; at a
  point-filter boundary, retriangulation can shift a texel by a
  subpixel (three pixels in the 64×64 synthetic scissor fixture).
* Recognize fixed alpha GE/GT and provable scalar/vector Xenos kill
  predicates whose expression equals the exported alpha. Use the GXM
  alpha profile when available. Unrelated predicates, arbitrary
  discard and unsupported ALU remain on the reference path.
* Remap shader fetch/export channels and constant alpha into bounded
  immutable texture views (4 MiB cache) once per source identity.
  Sampling and tint then occur on GPU. Preserves U8 channels for point
  and bilinear paths rather than baking arbitrary nonlinear shaders.
* Native GXM is no longer prohibited for guest MSAA targets. Retain
  the existing single-sample raster approximation and independently
  track color lane write coverage. Untouched physical samples survive
  alias transitions and sample-specific/averaged resolves. Full sample
  coverage permits a native image capture without sample averaging.
  This is approximate MSAA rasterization, not multisample quality parity.
* Keep native depth/stencil allocation across CPU color-only runs.
  Native/shadow color authority and native depth validity are tracked
  independently. Deferred depth clears seed only when a consumer
  needs them; partial nonuniform depth still requires reference tests.
  Color-only clears use proven bulk fills; pinned native resolve
  generations reuse their snapshot identity; unnecessary extra GXM
  finish calls on target discard are removed.
* If GPU profile/target state prevents native execution, execute the
  proven lowered representation with the simple CPU sampler rather
  than the per-fragment Xenos interpreter. Uniform varying inputs and
  full-plane metadata clears are hoisted. Alpha comparisons now use
  exact comparisons rather than the depth comparison epsilon.
* Logs: `GPU NATIVE PROFILES clip_uv=... alpha_cut=... clip_alpha_cut=...`
  shows the result of the runtime GPU probes. `GPU HYBRID` counts
  native/CPU, CPU-lowered, fast clears, clip, alpha and MSAA draws and
  color handoffs. Existing frame timings remain available.

Still missing: general multi-sampler, nonlinear fragment ALU, general
varying-W vertex color, nonuniform native depth preload, GPU execution
of guest vertex shaders, and async resource ownership/batching.
Native profiles are experimentally validated at runtime, not claimed
working on hardware or Vita3K before the owner's test. 960×544 display
output and original disc verification remain unchanged.

Linux full pass: 293/293 runtime, 414/414 loader/graphics, 11 tooling
checks, 124584 ARM math cases, native backing shim. The 640×480 native
lowering alpha fixture matched reference color exactly and took
18.033 ms lowered versus 70.353 ms interpreted (3.90× host speedup;
not measured Vita performance). The native GXP source regeneration
test also passed.

M34 final package verification: the incremental final loader/graphics retest
passed **418/418**, after the full host regression suite (293 runtime,
414 loader/graphics, 11 tooling, 124584 ARM math). The deterministic GXP
regeneration check passed. The final ARM VPK passed ZIP integrity validation:
5,444,952 bytes, SHA-256
`a34c539854a803d6b399641f7704e7824d4890248d7e61ee7cfcd07daf49654b`.
This is a private, locally linked test package; the AOT and required disc data
are not in the source commit. Native execution remains to be checked in Vita3K.

## M35 — deferred CPU coverage, asynchronous GXM submission and affine profiles

M35 targets CPU work that M34 still performed even after successful native
draws. The original verified-disc installation gate and 960×544 scanout
are unchanged.

* Native draw runs journal reference depth/stencil/MSAA write coverage
  rather than immediately rasterizing it a second time on the CPU. Replay
  is required before a CPU consumer, depth resolve, nonuniform MSAA resolve
  or EDRAM archival. Proven full-depth/stencil replacement discards older
  redundant metadata work; complete color overwrites mark all sample lanes.
  Journals are bounded (2 MiB/32 batches per target). Alpha-tested draws
  retain the required texture, not unrelated texture data. The physical
  sample coverage model and representative-sample MSAA limitation remain.
* At most one native offscreen scene can remain in flight across guest
  execution. The next scene, resource mutation/retirement, readback and
  guest-visible fences drain it when needed. Shared GPU streams are not
  overwritten while in use. This is not multi-frame pipelining.
* Generic open-shacccg float4 clip position/float4 color profiles support
  unquantized interpolated colors, homogeneous W and clipping. Generic
  texture affine fragments recognize bounded sample × scale + bias,
  including negative scale, without arbitrary shader interpretation.
  The proof rejects expressions whose endpoints cannot be represented
  by the normalized native path. Existing simpler U8/tint paths remain.
  New profiles are opt-in only after registration/linking and native
  output probes; GPU rejection retains the exact reference fallback.
* Tiled guest-visible 32-bit resolve writeback uses macro-tile address
  reuse and 16-byte copy/swizzle paths, including ARM NEON. All packing,
  endian modes, partial rectangles and destination padding are preserved.
  Guest-visible memory is still written synchronously, not assumed
  coherent with an uncompleted GPU transfer.
* GPU NATIVE PROFILES adds float_color, affine and clip_affine status.
  GPU HYBRID includes metadata_pending, metadata_replayed and
  metadata_dropped counters. Frame timing is retained.

Validation: full host suite 293/293 runtime, 436/436 loader/graphics,
11 tooling checks, 124584 ARM math cases and native backing shim.
Final scalar and SIMDe NEON loader retests both passed 437/437.
Deterministic generic GXP regeneration passed. In the latest host
640×480 synthetic fixtures, tiled writeback was 1431 us old versus
680 us new; eight redundant metadata passes took 20491 us eager
versus 1712 us deferred. These are isolated host timings, not measured
device FPS. Use VITA_TEST_SIMDE_NEON=1 with test-host.sh where SIMDe
headers are installed to exercise the vector packing paths on Linux.

Remaining work includes native general multi-sampler/nonlinear shader
translation, nonuniform depth preload, GPU-side guest-visible resolves,
multi-scene stream ownership, and actual Vita3K performance/visual
validation. GXM profiles compile/link but their on-device probes and
title rendering have not been verified locally. No title-specific
shader or media data is included in these source changes.

Final M35 ARM hard-float package: 5,453,218 bytes, SHA-256
`e8df9303add080ea9c84f159cbfa6ab0a2a3e8c2d475e9c7b38c3737020db3cb`.
ZIP integrity and linked AOT mappings, new GXP programs, depth-overwrite
helper and ARM NEON swizzle instructions verified. Build log:
out/vita/m35-final-relink.log. Private package includes the 45 supplied
local AOT objects and 17 explicit fail-closed runtime imports.

## M36 — compile the general fragment fallback and expand native texture lowering

* Decode validated straight-line fragment programs into a compact, immutable
  scalar expression graph once per draw. Uniform/swizzle folding and dead ALU
  removal preserve actual texture fetches; the evaluator uses reusable scratch
  instead of resetting the full shader register file per pixel. Multi-sampler
  expressions are supported on this CPU path. Dynamic predicates, address
  writes, unsupported texture operations and kill remain on the exact
  interpreter. The interpreter remains selectable as a regression oracle.
* Proven nonlinear opaque, point-filtered, single-texture expressions whose
  result depends only on the sampled texel and uniforms can instead be baked
  into a small immutable RGBA view. The existing native GXM texture profiles
  can then draw that view; no per-fragment guest microcode interpretation is
  required. Cache identity includes the source texture and complete graph;
  limit 65,536 texels, 16 entries and 2 MiB. Linear filtering, blending,
  alpha-test and depth-texture cases retain their reference paths.
* Large programmable reference draws use two persistent raster workers plus
  the calling thread. Three disjoint row bands retain serial draw order,
  depth/stencil/color and write-mask semantics. Each has independent shader
  scratch; small draws and worker startup failures are serial. A single
  bounded pool avoids proliferating workers across guest dispatch threads.
* Optimize common RGBA point/bilinear sampling, clamp/wrap addressing,
  and reuse row/column offsets. Interpolate only the shader's read inputs.
  Unsupported sampler modes continue through the existing generic path.
* GPU HYBRID adds baked_views and bake_hits. A successful bake does not prove
  that a device's GXM registration/probe or subsequent native draw succeeded;
  compare native_draws, cpu_draws and GPU FRAME timings on Vita3K.

Initial full Linux tests: 291/291 runtime (host FFmpeg not configured),
449/449 loader/graphics, tooling, 124584 ARM math cases and native backing
shim passed. Synthetic nonlinear 640x480 draw: 94,654 us interpreter,
59,046 us compiled, 22,267 us three-worker compiled, 21,287 us baked
reference. Baked timing is still CPU rasterization of the lowered fixture,
not a native GXM measurement. All four paths produced identical fixture pixels;
depth/stencil/write planes were checked. This is not a measured title FPS.
The synthetic image contains no commercial game content.

Remaining: general native nonlinear and multi-sampler shader execution,
linear-filtered nonlinear shaders, GPU-side guest-visible resolves, and
actual emulator/device throughput. Preserve the original ISO validation
and private local AOT packaging; do not publish any generated game code.

Final worker-pool retest: 449/449 graphics; 55,476 us interpreter,
36,417 us compiled, 21,947 us three-worker compiled, 18,162 us baked
reference in the repeat run. Measurements vary with host load.

M36 private ARM hard-float package: 5,469,013 bytes,
SHA-256 2864a966c095557de2b7b3d832d9facf85027444cb20906c48af467e62b9d934.
Linked 45 local AOT objects with 17 explicit fail-closed imports.
Verified ZIP integrity, ELF32 ARM hard-float, AOT mappings, fragment
compiler and texture bake symbols. No emulator run performed.

## M37 — dual-sampler GXM profiles, fewer hybrid readbacks, faster ALU

* Recognize a bounded, validated fragment expression with two independent
  normalized texture samples combined by componentwise multiply, min or max.
  The same sample may be bound twice for nonlinear post-filter squaring.
  Each sampler has its own UV, point/linear filter, address modes and
  swizzled immutable view. Keep homogeneous W in the packed float vertex
  stream and retain clipping, blending, masks and depth/stencil behavior.
  Unproven shader expressions, depth textures, alpha-test and missing
  capability bits retain the previous reference paths.
* Three independently probed GXP variants are generated by open-shacccg.
  `GPU NATIVE PROFILES dual_mask=14` means all three variants passed;
  individual bits 2, 4 and 8 represent multiply, minimum and maximum.
  A rejected profile is not silently enabled. `dual_draws` counts submitted
  native combined draws, not just successfully recognized expressions.
* Avoid native-to-reference color readback when a proven full opaque
  overwrite supersedes it; seed native depth for proven complete
  depth/stencil replacement. Preserve pending native depth metadata across
  depth-independent reference overlays and avoid scanning already-full
  MSAA coverage. Skip cold EDRAM planes even when unrelated tiles exist.
  Large compatible fixed/metadata draws can use the persistent row pool.
* Resolve ALU source pointers, modifiers and swizzles once per instruction,
  and compute only emitted lanes where safe. Throttle checkpoint trace
  publication to actual scheduler polls while preserving the existing quantum.
* `GPU HYBRID` adds unsupported/profile_rejects/depth_rejects/avoided_reads
  and cumulative lower_us/cpu_us/native_us. `GPU FRAME` reports average
  wall-clock time between successful presents, explicit fence-wait time,
  wait count and cumulative submissions. Draw/submit/resolve times overlap;
  do not sum them as exclusive frame time. The first wall interval is zero.

Validation: Linux runtime 291/291 and final graphics/loader 465/465.
The synthetic dual-sampler fixture verifies all three operations, independent
UVs, filtering/address modes, homogeneous W, scissor, and color/write/stencil
planes. Clipped depth differs by at most 6.56e-7 (within the existing 1e-6
fixture tolerance). Missing capabilities, inconsistent coordinates and
bilinear post-filter squaring are covered. In the final 640x480 host tests
the interpreter took 115–124 ms versus 27–30 ms for the lowered CPU reference
(4.2–4.4x). The earlier run had 76–83 ms versus 15–16 ms. These are not
GXM timings or emulator FPS. The independent old/new ALU differential
(`bash tools/vita/test-shader-alu-differential.sh`) passed 32,138 cases;
one repeat measured 331 ms versus 188 ms for 100,000 x 32 ALU operations.
Generated GXP regenerated byte-identically. ARM hard-float link and VPK ZIP
validation passed. No Vita3K/hardware execution was available locally.

The private package requires the same verified local original disc and
existing VRTP00001 installation. Unchanged 45 owner-local AOT objects and
17 explicit fail-closed imports. Do not publish the build or generated
title code. Package 5,476,117 bytes, SHA-256
6d44fb9a3b47f7cc27b985cf3b9b3d1cc12adf2038935857e06cb6dab53c5734.

## M38 — exact reference replay, wider fragment lowering, rectangular metadata

M37 owner-supplied Vita3K evidence (through frame 494) changes the priority:
by frame 480 the hybrid backend recorded 817 unsupported draws, zero
CPU-lowered draws, zero baked views and zero dual native draws. Cumulative
CPU raster time was 633,585,373 us versus 1,770,825 us native submission.
Frames 150–450 had no further texture decodes (188 total) and commonly
one unsupported draw per frame, costing around 1.25–1.39 s; frame 450 wall
time was 1,409,391 us. The subsequent nonuniform screen added roughly
three unsupported draws per frame. Native clip-UV and dual-sampler probes
returned zero; these are not evidence that every rejected draw matches
a dual shader. The remaining draw, resolve, wait and scanout costs also
need attention after the dominant raster bottleneck is removed.

* Exact bounded repeat-draw cache for large programmable passes with small
  geometry. The replay key checks immutable shader and sampler identities,
  relevant uniforms, booleans, finite geometry/interpolators and fixed
  state. Relative addressing conservatively checks the entire uniform bank.
  Blending, depth test and stencil state include the affected input planes
  where needed. On a miss run the full validated reference raster; store
  its output and per-lane write masks. On a hit copy fully overwritten
  planes or apply only the recorded channel/depth/stencil writes. Four
  entries, 8 MiB cached storage; no hashing-based approximation or reuse
  of stale mutable textures. A proved full color replacement can skip
  native color readback; pending depth metadata must still be synchronized
  when necessary. Depth-only passes can replay without a color dependency.
* Compile statically resolved predicate clauses/fetches, guarded dynamic ALU
  writes, scalar and vector discard, and additional scalar operations into
  the CPU fragment DAG. Dynamic fetch/branch control and unresolved relative
  addressing remain on the exact interpreter. Discard terminates evaluation
  before later texture callbacks. A dynamic export is only merged if its
  output mask is already defined on both branches.
* Broaden native affine recognition using the compiled expression graph.
  Uniform immutable non-depth textures with safe addressing can fold into
  constants even when other live samplers remain. Bounded out-of-range
  affine expressions are eligible for opaque output only, with independent
  saturating GPU probes; blending and alpha tests remain conservative.
* Match the homogeneous UV vertex attribute to the reflected four-lane
  GXP layout, and separately probe dual-sampler profiles for common-W and
  perspective-correct interpolation. Flat-only support never authorizes
  varying W. Failed profile probes report actual/expected sample words;
  unsupported GXM profiles keep validated CPU equivalents if possible.
* Prove rectangular raster coverage from two triangles sharing the diagonal,
  including explicit half-pixel viewport/scissor rectangles. Bulk solid
  fills and constant-depth/stencil metadata use this proof instead of
  per-pixel triangle loops. Keep conservative fallbacks for arbitrary
  coverage and depth/stencil/alpha tests. Depth-only fragments without
  discard/test dependencies avoid unnecessary shader and color work.
* Diagnostics: GPU NATIVE PROFILES adds affine_wide, clip_affine_wide and
  dual_flat_mask; GPU PROBE DUAL/PROFILE identifies disagreements. GPU
  HYBRID adds replay_hits, replay_misses and replay_bytes. GPU FALLBACK
  SHAPE and SAMPLER records bounded unique shapes (opaque shader identity,
  counts, opcode masks, state and sampler dimensions/address/filter flags,
  not guest bytecode or title textures). GPU FALLBACK DEPTH identifies
  unsupported depth-only geometry. Compare cumulative deltas over the
  same frame interval; GPU FRAME timings overlap and must not be summed.

M38 still requires real Vita3K testing. No estimated emulator FPS should
be confused with synthetic host timing. Repeated shader or geometry inputs
may change during ordinary gameplay; cache misses then take the normal
render path and the native/compiled fragment work is still necessary.

Final Linux validation: runtime 291/291, loader/graphics 490/490,
11 Python tooling tests, 124,584 ARM math cases plus non-default rounding,
and native memory backing shim passed. Independent pre-M37/new ALU
differential 32,138/32,138 passed; compile the legacy source against its
historical header to avoid mixing fragment-plan ABIs.
M38 640x480 independent oracle / cold replay / exact hit:
54,547 / 24,075 / 651 us in the final recorded run (~84x hit vs oracle);
another run 60,223 / 29,017 / 1,075 us (~56x). The fixture includes both
texture and state invalidation, dynamic predicate and discard, flat dual
profile capability boundaries, and depth-only replay. These are synthetic
host draw timings, not Vita3K or game frame timings.

ARM hard-float package 5,495,056 bytes, SHA-256
9b6e42f6f4e3d0f8b8ce984aebc9628c1afa0186ad6ece121450efa65bf984b0.
VPK integrity and ELF32 header verified; 45 unchanged owner-local AOT
objects, 17 explicit fail-closed imports. No title content is committed.

## M39 — specialized fragments and native three-texture composition

M38 owner test (`probe(3).log`) confirms that a repeat-screen speedup was
not representative of gameplay. At frame 90 wall time was 1,532,161 us;
at frame 480 it was 1,678,821 us, including 1,538,581 us average submit
and 16,649 us explicit wait. During the repeated black transition
(frames 180–450) exact replay did work (one hit/frame), with wall intervals
around 110–129 ms, but a later changing screen caused frequent misses.
At frame 480 cumulative CPU raster was 223,432,437 us vs 2,135,219 us
native submission. Native clip-UV and linear dual profiles still failed
their independent probes. The log identifies 43-op/9-fetch conditional
postprocessing and 12-op/3-fetch composition as high-value targets.

* Compile dynamic predicate clauses and conditional texture fetches into
  guarded DAG operations. A false fetch predicate does not sample a
  resource and preserves its original destination lanes. Specialize
  absent and invariant interpolator lanes plus verified immutable,
  uniform normalized sampler resources with finite coordinate bounds.
  Preserve nonuniform textures, ordinary per-lane interpolation,
  conditional updates and unsupported interpreter fallbacks.
* Recognize bounded opaque quadratic combinations of three independent
  texture fetches. Support per-channel coefficient uniforms and channel
  remaps; reject dependent coordinates, mixed-source channels, discard,
  nonopaque blending, unsupported address modes and unproven intermediates.
  Independently authored generic GXP vertex and fragment programs use
  three UV pairs and three samplers; CPU lowering remains available if a
  hardware probe or nonuniform preserved depth rejects native execution.
* Probe point and linear filtering separately for flat and perspective
  interpolation and expose `combine_point`, `combine_point_flat` and
  `triple_draws` in the existing diagnostics. Mixed filtering requires
  both relevant probe results. Do not bypass failed GXM checks.
* Skip constant 2x2 bilinear footprints and interpolate only the live
  fragment lanes. Preserve exact constant interpolants. The optional
  `VITA_HOT_OPT=3` build/test switch applies to hot renderer translation
  units; release defaults to `2`, without unsafe fast-math. This is not
  an automatic 50x compiler optimization or a change to title AOT.
* Synthetic 640x480 fixtures cover guarded fetches, three-texture output
  parity across color/depth/stencil/write planes, and a nine-tap shader
  that specializes only when the actual texture is uniform. Changing
  nine-tap textures retain every fetch. The generated shader header was
  reproduced byte-for-byte with the recovered independently authored
  generator. No guest shader bytecode or title data is committed.

The preceding 503/503 graphics fixture run with -O2 measured
94,168 us oracle / 22,099 us lowered for a triple composite (~4.3x);
243,466 us oracle / 6,803 us lowered for a uniform nine-tap fixture
(~35.8x). These are isolated Linux CPU draws, not end-to-end frame rates
or a verified GXM speedup. Changing nine-tap effects and complex
unrecognized three-texture expressions may still use compiled CPU
fallback. Native GXM point/mixed/linear eligibility must be checked
in Vita3K. Keep the owner-local AOT and original-disc verification flow
unchanged.

## M40 — fragment graph coverage, SIMD and conservative GXM expansion

The M39 owner logs are not evidence of playable frame rate. In
`probe(5).log`, frames 630–660 average 1.554 s wall, 1.416 s submit,
and approximately 1.412 s CPU raster per frame; native submission is
about 3.1 ms/frame. The 110 ms black transition is not representative.
Three recurring CPU draws per movie frame account for the growth:
one unsupported shader, one native profile rejection, one depth rejection.
No GXM multi-texture linear or varying-W profile passed in that log.

Changes:
* Compile path-local conditional EXEC_END and dynamically predicated
  first exports. Track guaranteed and possible per-lane exports
  separately and retain the actual export mask for the reference renderer.
  Complementary guards and common pure subexpressions are consolidated;
  resource accesses and discards still preserve their order.
* Four-lane opaque reference fragment evaluation uses vector arithmetic
  (NEON on ARMv7, SSE on Linux), preserving guarded fetches and per-lane
  results. Only four contiguous pixels covered by the same triangle and
  without early depth/stencil exclusion or discard are batched. Scalar
  fallback remains available.
* Split the dependency on the previous depth/stencil plane from writes
  to it. Color-independent unconditional writes can use native GXM
  without a nonuniform seed, retaining authoritative deferred shadow
  metadata. Later depth-consuming draws still require valid native depth.
* A failed linear multi-sample profile may use an independently validated
  flat point profile only when projected affine UVs prove a texel-center
  lattice on every linear query. Fractional phases, perspective and
  unknown mappings retain their original filtering/fallback. Existing
  GXM numerical probes are **not** relaxed.
* Fallback diagnostics describe each distinct unsupported, profile and
  depth shape (reason 0/1/2), including selected lowered state. Log
  counters `lattice_draws`, `depth_write_only`, `preview_factor`,
  `preview_draws`, `preview_us` are added.
* Optional **approximate test mode**: create
  `ux0:data/vita-recomp-probe/fast_postfx.txt` containing exactly
  `2`, `4` or `8` (axis divisor); delete the file for full quality.
  Only opaque, all-channel, no-discard, no-depth/stencil-dependency
  programmable texture passes with proven full-target coverage qualify.
  Shade the reduced image on the reference renderer and upscale with
  GXM, retaining full-size target and guest data/state. This is not a
  complete GPU shader translator or normal gameplay setting. The 4 and
  8 divisors reduce qualifying shader pixel counts by 16x and 64x.
  Logs explicitly identify approximate mode; do not treat its FPS as
  equivalent to full-quality gameplay.

Linux real SDK regression: 291/291 runtime, 519/519 loader/graphics,
11 Python tests, 32138 legacy/new ALU differential cases, 124584 ARM math
cases; native backing shim passed. Nonuniform synthetic nine-tap draw:
281037 us scalar oracle, 61418 us four-lane/parallel full quality,
11108 us quarter-axis approximation. These are host-only fixture timings.
The 45 owner-local AOT objects were regenerated from the same pinned
ReXGlue release, and link retained the same 17 explicit runtime traps.
VPK ELF32 ARM EABI hard-float and archive integrity verified; real Vita
and Vita3K speed/visual behavior remain unverified.

### Next architecture milestone: D3D-level GXM

Refer to `docs/PLANO_RENDER_NATIVO.md`, `docs/GUIA_PORT_XBOX360_ANDROID.md`,
`docs/renut/HOOKMAP_BUDOKAI.md`, `patches/0077-renut-sdk-hooks.patch`,
and `tools/renut-shaders.sh`. Android's Renut already provides D3D
interception and owner-local offline shader translation. Its Vulkan
backend cannot simply run on Vita: retain validated D3D device
semantics and adapt them to GXM resource, sampler, state and draw
interfaces. Prefer higher-level native D3D draw/resolve/swap hooks over
recreating the full Vulkan Xenos emulation. Keep the current PM4 path
as an independently tested fallback until native coverage is verified.

ReXGlue v0.10 source audit:
`src/graphics/pipeline/shader/{translator,spirv_translator,spirv_translator_alu,spirv_translator_fetch}.cpp`
and corresponding headers separate decoded ALU/fetch/flow semantics
from backend encoding. Its Vulkan command processor, shared memory,
primitive processor, texture cache, render-target cache and pipeline
cache demonstrate GPU-resident lifetime and state tracking. Do not port
the Vulkan compute/EDRAM assumptions wholesale; use GXM render targets
and resource aliases plus actual guest-visible writebacks as needed.

Open-shacccg at the existing pinned revision accepts SPIR-V and has
bank-aware Machine/Typed IR, GXP serialization, vector ALU, control-flow,
and nondependent query profiles. It does **not** yet supply a general
validated dependent sample emitter (the inspected pseudo-op emits zero
words). Vita3K's public `shader/src/translator/texture.cpp` and
`usse_translator_entry.cpp` decode SMP fields, and `gxp_parser.cpp`
decodes dependent sampler tables. Next implement independently authored
SMP and GXP sampler-table fixtures, verify point/linear + dependent ALU
against the CPU oracle, then lower shader graphs with resource lifetimes,
register allocation and runtime uniform bindings. Cache GXP programs
by stable graph topology/state, not title-specific hardcoded outputs.
General shader translation must also move vertex transforms, skinning,
and interpolators off CPU; static templates that require fetch patches
need the actual bound declaration and stream layout.

Owner-local audit of the supplied executable with synthetic nonzero
uniforms found 34 unique VS microcodes and 72 unique PS microcodes;
72/72 PS graphs compile (max 583 nodes, 13 reads). Twenty use 12–13
reads, and three have dependent coordinates. The exact recurring
nine-fetch graph now compiles (265 nodes after CSE vs 308 before, four
dependent reads; guaranteed RGBA). 36,864 synthetic fragment evaluations
over the 72 static PS graphs matched the scalar interpreter. This
does not establish shader registration coverage for runtime-generated
programs, real draw uniforms, or GXM parity. The audit tool reports
aggregate geometry only; no original shader words or data leave the
owner-local workspace.

## M41 — regression recovery and corpus-driven native backend

M40 field evidence: loading background and movie center regressed to black;
the title/menu reached an explicit unsupported texture descriptor. This
revision fixes a *class* of descriptor/branch problems, restores conservative
depth materialization, and validates per-draw fragment graphs against the
independent interpreter. It does not promise recovered game visuals until
the private build is exercised in Vita3K.

* A non-texture or unbacked fetch in programmable execution follows ReXGlue's
  transparent-null resource behavior; a vertex descriptor must never be
  decoded as texture memory. Known untaken uniform clauses do not require
  textures. Unsupported actual signed/dimensional conversions still fail
  explicitly, with all six descriptor words and slot/format/dimension.
* Decode supported storage-format aliases 9, 14, 50–54 and 62; only discard
  signedness on channels removed by the swizzle. A single stacked slice
  is accepted. This is not general signed/cube/volume texture conversion.
* Sample real draw inputs against the interpreter before using the scalar
  DAG or four-lane graph. On ARM, keep the interpreter for conditional
  shader control until field parity is confirmed; a failed SIMD check
  falls back to scalar. Numerical checks are sampled, not exhaustive.
* Restore depth materialization before depth-writing native draws; count
  only genuinely seeded writes. Fix single-UV GXP vertex layout and probe
  exact mixed-filter masks separately (flat vs perspective). Native
  profiles remain fail-closed on numerical probe failures.
* Register a full-surface RB-swapped resolve with its compensating fetch
  swizzle and exact guest-byte identity; normalize the cache key only for
  inert packed and BC-alpha flags. Do not skip guest-visible writes when
  bytes differ.
* New watchdog telemetry: GPU NULL TEX, per-slot rejection details,
  FRAGMENT scalar/SIMD checks/rejections, mixed native profiles, AUDIO
  ready/submitted/nonzero/mixed/underruns/errors. A black scanout or absent
  audio is not evidence of fast or correct emulation.

### Native renderer coverage contract

The Android source already chose a higher-level D3D-native renderer in
`docs/PLANO_RENDER_NATIVO.md`. Its Renut hook map
(`docs/renut/HOOKMAP_BUDOKAI.md`, `patches/renut/0200*`,
`patches/0077-renut-sdk-hooks.patch`) covers device initialization,
draws, inline vertices, resolves, shaders, destroys, callbacks, fences
and swap. It is the preferred semantic interception boundary, not a
requirement to recreate Android's Vulkan backend. First verify each hook
against the owner-local executable and preserve original calling/side-effect
semantics. Use original PM4 path for uncaptured operations; never issue
the same draw from both paths.

| Layer | Reference | Vita implementation gate |
| --- | --- | --- |
| Guest CPU | ReXGlue PPC lowering + Android runtime | AOT remains; profile hot paths before native replacement; differential-check FP/VMX/endian semantics. |
| Device state | Renut D3D hook/device map | Verified layout, resource lifetime and fence/callback/swap/query tests; no guessed ABI or device addresses. |
| Shader frontend | ReXGlue decoded ALU/fetch/flow plus Renut offline shader cache | Owner-local shader audit; typed IR with source operands, control, masks, special math and resource bindings preserved. |
| GPU shader backend | open-shacccg machine IR/GXP; Vita3K USSE/GXP decoder | Emit native ALU and nondependent texture-query variants first, then independent multi-tap and dependent SMP; compare native output to independent reference, including mixed filter and varying precision. |
| Vertex input | Renut declarations and ReXGlue primitive processor | Convert/endian-swap once at resource update; native vertex programs consume streams; preserve draw topology and index bounds. |
| Resource lifetime | ReXGlue shared-memory/texture/target caches | GXM resident textures and targets, BC when supported; track guest writes, alias views, invalidation and fences. Readback only for actual guest-visible dependency. |
| Presentation | GXM display queue | Retain native surface through final scanout; explicit ordering at swap and true CPU-visible fences, no blanket CPU/GPU sync per draw. |
| Audio | Existing Vita PCM transport and XMA path | Distinguish no source PCM from underruns and sink failures; test independently from graphics. |

The expanded generic `tools/vita/audit-shader-coverage.cpp` reports only
aggregate requirements (never shader code, addresses or game data).
Locally extracted/deduplicated input: 34/34 VS, 72/72 PS decoded;
all 72 PS graphs compiled under four environments (zero/all-one/two
alternating boolean masks, one negative-uniform environment). 15 ALU-only,
30 1–3 independent reads, 24 4+ independent reads, 3 dependent-coordinate
shaders; 20 have 12–13 fetches in baseline graphs, 46 need special-math
operations, max 17 live input lanes, max baseline graph 583 nodes.
No observed guarded fetch, discard, partial export or mixed explicit
filter requirement in these synthetic probes; dynamic sampler state and
real game inputs may still require them. All 34 VS require the offline
vertex patch template path. These counts refer to this extracted dataset,
not proof of complete dynamic shader discovery or GPU compatibility; the
Android documented inventory counts 74 PS.

Do not implement one bespoke native shader at a time. Implement reusable
operation families, create synthetic parity tests for every opcode/control,
attribute and sampler mode, then run the entire owner-local corpus on
each compiler change. Chart native draw/pixel coverage, CPU reference
fallbacks by reason, actual guest-visible readbacks, waits and shader
parity separately. Preserve a working exact-quality baseline and isolate
optional approximations. A high-level hook is not automatically a GPU
implementation: both the generalized native shader emitter and resource
lifetime changes must land before the CPU rasterizer becomes exceptional.

Acceptance targets: restore the M39 visible baseline first; progress into
title/menu and in-game with no unsupported draw abort; measure contiguous
load/movie/menu/gameplay separately. 30 FPS requires 33.3 ms total and
60 FPS 16.7 ms; the current 1–1.9 s user-observed frames would require
roughly 30–57x and 60–114x improvement respectively. Do not infer hardware
performance from host fixtures, emulator display counters, or black frames.

M41 Linux validation: runtime 291/291; loader/graphics 541/541;
11 Python tests; ARM nearest-even 124584 cases; native backing shim pass.
Private 45-object AOT build with VITA_HOT_OPT=3 and the same 17 explicit
traps; ELF32 ARM EABI hard-float and VPK integrity verified. No emulator
or physical Vita execution here. Native shader generator regenerated
deterministically. Private VPK is not committed.

### M42: generalized GXP graphs and explicit memory residency

The M41 owner trace shows a 640x480, six-index, opaque, depth-independent
nine-fetch fragment program. At frame 480, 1,304 ms of a 1,659 ms frame
interval was submission (including CPU fallback), 183 ms preparation,
5 ms resolve, 35 ms scanout. Later title-screen frames 1740–1830 reached
~242–253 ms/frame, but remained black in the center. The later run stopped
with `std::bad_alloc` at the swap transition after 1,834 frames. Guest backing
was 264,482,816 bytes retained, 259,137,536 native, with zero guest VM
failures. This does not prove which host allocation failed.

**Compiler.** The portable FragmentPlan SSA graph now lowers a bounded
family of full-target, opaque, no-depth/no-kill draws to native GXP
vertex passthrough, texture query descriptors and fragment USSE instructions.
The MIT-licensed, pinned open-shacccg writer/encoder sits in
`vita/third_party/open-shacccg` (no title material). Up to nine independent
queries, dynamic uniforms, liveness-based temporary registers, arithmetic,
min/max, comparisons, select, saturation and bounded reciprocal are
supported. Vertex coordinate transfer requires an affine proof across
both triangles, preserving homogeneous W. A draw-uniform texture query
is sampled exactly once using the existent reference sampler; its
dependent ALU is folded with the same scalar semantics. This turns the
observed nine-fetch movie program into four draw-uniform reads plus five
native texture queries under owner-local synthetic inputs, including the
observed varying mask. No guest shader ID is used as a special case.
Nonaffine per-fragment dependences, unsupported special ops, partial
coverage, depth/stencil/blending, invalid coordinates fail closed.

On-device, the shader patcher cache is capped at 12 programs. An
uncertified profile draws to a separate native color generation. The
result is compared at 49 pixel centers against the original interpreter,
with a two-channel-value tolerance; flat images alone never certify a
profile. Recheck after 120 uses. No fallbacks overwrite valid color,
discard other planes, or silently switch to approximate preview mode.
Submit compatible passes in stream order; unsupported passes remain
reference-rendered. Track `GPU GRAPH PATCH`, `GPU GRAPH PARITY` (including
uniform queries), `GPU GRAPH FALLBACK` and `GPU GRAPH attempts/compiled/draws/us`.
Separate `GPU SCANOUT` samples the actual display buffer to distinguish
missing scene content from display path regressions.

**Memory.** Retail physical totals are not app allocations: documented
game CDRAM is 112 MiB of 128 MiB, with 16 MiB reserved for the shell.
Default game USER_RW is 256 MiB; SFO ATTRIBUTE2=12 requests +109 MiB
(365 MiB total) on compatible firmware. The AOT VPK now requests that
mode explicitly; the ordinary probe retains default mode. The 80 MiB
newlib heap and guest allocator ceilings are unchanged. No assumption
that Vita3K honors the same partition limits. At scanout, log mallinfo
and actual sceKernelGetFreeMemorySize user/CDRAM/phycont pools. Above
56 MiB heap usage clear reconstructible bridge texture/shader caches,
reference replay entries and remapped views (preserve all queued shared
snapshots, guest memory and EDRAM). Retain exact semantics on cache
miss; oversized optional texture entries and cache-copy allocation
failures no longer abort valid draws. Retry a failed scanout decode once
after reclamation, before any swap; do not retry partially submitted GPU
work. Log allocation stage and heap/pool state on failure. The crash
requires retest, not a declaration of resolution. Primary references:
VitaSDK SceLsdbGetExtendedMemoryMode, SceKernelFreeMemorySizeInfo,
vitasdk/vita-toolchain README, RetroArch Makefile.vita; Vita developer
wiki PARAM.SFO and HENkaku memory budget reverse-engineering table.

Owner-local corpus audit (`tools/vita/audit-native-graph.cpp`, stdin only,
no private material emitted): 12/72 pixel shaders emit GXP under synthetic
fullscreen bindings; 36 coverage/state/query count, 7 dependent/nonaffine
coordinate, 17 native ALU/range/register rejection. This is a measured
compiler tier, not complete shader or hardware coverage. Next structural
steps are arbitrary geometry and vertex native lowering, per-fragment
dependent SMP, special-math and wider query support, compressed/native
resource residency and high-level D3D interception. Continue to measure
movie, menu and gameplay separately; real speed and visual parity are
unverified until the next emulator/hardware run.

M42 validation: 291/291 real ReXGlue runtime checks, 551/551
loader/graphics checks (including cache reclamation/remap recreation),
512 emitted-USSE ALU differential cases plus uniform query folding and
fail-closed checks, Python 11, ARM math 124584, native backing shim
pass. Private ARM EABI hard-float VPK verified with 45 AOT objects,
17 explicit traps, SFO ATTRIBUTE2=12, title VRTP00001 and archive CRC.
No physical Vita or Vita3K verification in this environment.

## M43 — dependent sampling and native shader family expansion

The owner's M42 frame-750 trace showed 364 graph attempts, zero compiled,
zero draws. The 640x480 opaque nine-fetch pass rejected dynamic/nonaffine
coordinates. Submission averaged 1322816us of a 1845468us wall frame.
M43 replaces the affine-only constraint with a second generic GXP tier:
interpolate original live F32 varying lanes, compile scalar DAG operations
and perform dependent 2D texture fetches on the GPU itself. The independent
query path remains faster where proven affine. This is not a per-title
shader fix or a preview quality reduction.

Native dependent texture-state bindings are deduplicated, up to 16
resource slots/16 guest fetches, no more than nine packed varying pairs,
with secondary attribute budget bounds. Draw-uniform samples and
constant operations are still folded using the reference sampler. Native
USSE SMP uses F32 results, paired-coordinate and state registers, scalar
destination numbering, DRC0 completion wait; sample lane aliases hold the
parent allocation until last use. Container 19 and four per-texture
state relocation entries are emitted by the extended local GXP writer.
The descriptor iterator offset crosses the interface block; corrected
multi-query and raw varying layout and added byte-level metadata tests.
The bounded ALU family expands to fractional/floor, reciprocal square
root, square root, exp2 and log2; positive finite intervals are required
for exceptional-domain operations. No guest NaN/Inf semantics are
silently replaced. The device patcher/parity gate, immutable generations,
and reference fallback remain mandatory. This tier still requires full
coverage, full-color opaque depth-independent geometry, so it is not
arbitrary draw/vertex shader support.

On the same owner-local corpus and identical synthetic bindings:
M42 14/74 emitted; M43 47/74 emitted (32 dependent). With the observed
varying mask=1 and dynamically varying four lanes M43 51/74, including
the sole nine-fetch graph via dependent SMP. Data is aggregate only;
owner-local XEX, decoded PE, shader words and AOT generated sources stay
out of git. Remaining normal-binding rejects: 15 state/query coverage,
12 exceptional/unproven log2 domains. Emission != device parity.

M43 host checks: 291/291 runtime, 551/551 graphics/loader, 512 independent
plus 512 dependent differential tests, GXP iterator/sampler metadata
checks, eleven Python tests, 124584 ARM math tests and native backing
shim. Optional test-native-graph-machine argument emits paired synthetic
host reference / emitted-machine images, not game or Vita3K screenshots.
The device report adds dependent_compiled/dependent_draws and a scanout
scene versus display-wait timing breakdown to identify the next cluster.
See `new chat/VITA_ARCHITECTURE_INDEX.md` for source references, architecture
boundaries, and continued large-pass plan. No FPS or physical GPU parity
claim until owner testing.

## M44 — shader execution ABI, bounded register file, native texture reuse

M43 owner trace through frame 526 proved 114 dependent emissions and zero
successful native graph draws at frame 510; two shader families patched,
then both failed sampled RGBA parity with error 255. Software submission
still consumed 1.3s/frame. M44 fixes a concrete translator ABI violation:
the pinned Vita3K SPIR-V translator allocates only 80 scalar TEMP
registers, whereas M43 reserved TEMP96–103. Four low pairs now stage
sampling/comparison/export; live graph allocation never exceeds 40
pairs, and GXP declares the actual aligned high-water mark. Vertex output
scalar count is explicitly encoded. Host regression asserts vertex
passthrough, fragment TEMP declaration/access bounds, SMP placement and
sampler layout. The original reference and transactional fallback stay
mandatory.

Startup synthetic GXM parity probes exercise independent/dependent
texture paths with point and linear filters, constants, ALU, raw
interpolators, dependent SMP/WDF and export. New log fields provide exact
sampled pixel actual/expected values, lane error maxima, mismatches and
GPU diversity. The native texture cache uses bounded CDRAM residency for
larger mapped copies and safely reuses expired owners' allocations only
after a scene is retired; logical cache limit is unchanged and CDRAM
rounding slack is limited to 2 MiB. USER fallback retained.
See `new chat/VITA_ARCHITECTURE_INDEX.md` for pinned references and next
measured work. No private executable/asset/shader source is committed.

## M50 — D3D SDK boundary and audio batching

M49's owner trace reported native graph execution and nonblack scanout.
Later frame wall time was dominated by synchronization and submission.
M50 observes 12 D3D SDK entry roles and can bypass already-complete
fences on the verified US title without bypassing pending waits or current
issue-tag KickOff. State-only PM4 context/invalidation packets no longer
drain native GPU draws. Full PCM input is read in bulk and converted
with ARM NEON; XMA framing moves from per-bit to byte-wise copying.
GXM staging avoids unnecessary CPU-replay allocation. Owner-installed
exact/Preview4 tests remain required. See
`new chat/M50_D3D_AUDIO_AND_RETIREMENT.md` for tests, design and safe
incremental AOT overlay build. No locally generated objects/game data
belong in the repository.

## M51 — event-driven D3D blocker and exact native pass replay

M50's owner trace reached over 503k SDK blocker calls (frame 982) and
773 repeated direct scanouts (frame 960). M51 uses the verified native
SDK common case and bounded, cooperative ring/completion waits while
retaining original timeout recovery. The exact native pass descriptors
allow two immutable GXM color generations to be reused only when
all relevant inputs match, with no unsafe depth/stencil shortcuts.
New focused host fixture tests timeout and exact replay invalidation.
See `new chat/M51_EVENT_DRIVEN_D3D_AND_NATIVE_REPLAY.md` for details
and next device test gates. No device FPS or visual correctness claim.


### M52 — deferred physical resolve projection

Full compatible RGBA8 resolves can publish immutable images rather than eagerly
pack Xbox-tiled memory. Ordinary checked guest/raw accesses through all three
physical aliases materialize exact data before observation; incompatible or
unsafe mappings fall back. Bounded compact depth-only passes use the existing
metadata journal without a color scene. The GPU capture/readback itself remains;
see [M52 architecture notes](../new%20chat/M52_DEFERRED_PHYSICAL_RESOLVE_PROJECTOR.md)
for contracts, trace interpretation and the next native-resource ownership gate.

### M53 — native generation ownership

Certified full native resolves may export shared GXM color backing instead of
copying pixels into a CPU image; mapped-address validation no longer observes
the frontbuffer during swap construction. Consumers pin native allocations
through scene retirement, and bounded diverse-input parity challenges can
certify the identical flat-input graph pipeline. Fallbacks and real guest
fences remain intact. See [M53 architecture notes](../new%20chat/M53_NATIVE_GENERATION_OWNERSHIP.md)
for the owner trace, constraints and emulator verification gates.

### M54 — immutable physical color archive

Complete eligible native color planes can remain shared EDRAM projections
across logical target rebinds. Exact-layout color recovery preserves the
native texture identity, depth-only updates do not need color readback,
and incompatible or partial physical aliases retain exact tile semantics.
A logical target discarded during an outstanding scene stays alive until
the existing context fence retires it. See
[M54 architecture notes](../new%20chat/M54_PHYSICAL_NATIVE_COLOR_ARCHIVE.md)
for the bounded ownership contract and host differential tests.

### M55 — tile-granular EDRAM ownership and logical events

Retire completely superseded physical tile projections even when target
sample layouts differ. Nonuniform color/depth restoration is observation
driven. Full-tile RGBA8 resolve fetches compose endian and channel swizzles
without writing guest tiled bytes; true byte access remains exact. Address-free
PM4 events may cross immutable draw batches; real memory/timestamp/idle
fences still retire GPU work. The host tests exercise changed-grid projection,
alias clears, alternate views and explicit fence ordering. See
[M55 architecture notes](../new%20chat/M55_TILE_OWNERSHIP_AND_LOGICAL_EVENTS.md).

### M56 native GXM benchmark (no original game data)

Build the asset-free, auto-running benchmark with `VITA_GPU_BENCHMARK=1`,
`VITA_GXM_SHADERS` pointing to the pinned libvita2d checkout, and
`VITASDK` pointing to VitaSDK. Set a separate `VITA_BUILD_OUT`.
The resulting VPK uses title ID VRTB00001. No local AOT or XMA codec
inputs are accepted for this build. Run it on the console or Vita3K;
it saves `ux0:data/vita-recomp-bench/benchmark.csv` and `gxm.log`.
Actual offscreen GXM, warm timing samples at three resolutions,
generated USSE graph and overdraw cases, queue parity and PM4 composite.
No frame pacing inside the timed loops. Emulator timings are host
backend timings, not physical GPU measurements. See the M56 handoff
for methods and known execution-environment limitations.

### M58 native channel views and physical grid restores

Channel-swizzled resolve views can bind their original image and perform
selection/constants in emitted GXP instead of creating a temporary
CPU image. Material cache and parity challenge include the mapping.
Compatible complete physical EDRAM projections expose exact sample-zero
views across 1x/2x/4x grids; native restore quad remaps UV only for
boot-certified point-sampling directions. Nonmatching grids, unknown
coverage or a failed GXM check retain exact fallback behavior.

The asset-free benchmark additionally emits two-scene grid handoff rows
with forced physical tile expansion versus GPU restore, under default and
capped kernel-memory pressure. Collect benchmark.csv,
benchmark-pressure.csv and gxm.log from ux0:data/vita-recomp-bench.
The physical device is the timing authority; no Vita FPS inferred from
Linux reference or emulator timing alone. Detailed trace analysis, scope,
parity and next priorities: [M58 handoff](../new%20chat/M58_NATIVE_CHANNEL_AND_PHYSICAL_GRIDS.md).

M58.1 supports line list/strip/loop via bounded one-pixel screen-space
stroke triangles after programmable vertex evaluation (edge/join coverage
is approximate) and retained type-zero texture fetch constants with fully
mapped backing, per the Android 0201 patch and ReXGlue compatibility
behavior. True null/vertex descriptors remain neutral or strictly rejected.

### M59 native compact ingestion and fused scanout

Guest R8/RG8 planes and compatible BC1/2/3 blocks are normalized in their
original byte representation (Xenos untile, packed base and endian
conversion). Separate exact GXM point/linear format gates admit direct
mapped-pool sampling; any unsupported or failed case keeps the CPU
decoder. Immutable packed bytes are pinned independently across native
scene flights. Component-remapped native materials can reuse the same
packed backing through certified descriptors. CPU-side RGBA decoding
combines endian and channel selection in one traversal.

Fused scanout samples the original channel-view backing without a
second expanded image; cache-only superseded projections are released
promptly, and otherwise-unused texture alignment bytes no longer force
a decode. The asset-free benchmark now exercises streaming texture
ingestion and GXM sampling under normal and pressure runs. See
[M59 architecture and source index](../new%20chat/M59_COMPACT_TEXTURE_INGEST_AND_FUSED_SCANOUT.md)
for the M58.1 trace, shader comparison, gate boundaries and diagnostics.

### M59.1 local performance feedback
See [M59.1 handoff](../new%20chat/M59.1_PROFILED_AOT_AUDIO_AND_GPU_PREVIEW.md)
for the trace-selected GCC optimization overlay and reproducible private
object cache build procedure. The original AOT sources, object cache and
game media remain local. Audio uses a batched native 1,024-sample sink
with unchanged 256-sample guest ABI, native XMA PCM vector conversion
and explicit work counters. Preview4 first tries a separately certified
reduced GXM graph; full-resolution numerical gates are unchanged and
unsupported cases retain reference software rendering. Texture cache
entries increased to 128 within unchanged byte limits. No gameplay
FPS or graphics-correctness claim until tested on Vita/Vita3K.

### M60 whole-AOT ARMv7 optimization

[Compiler and continuation reference](../new%20chat/M60_WHOLE_AOT_ARMV7_OPTIMIZER.md):
all 45 owner-generated units optimized independently of user logs, conservative
PPC word rotation and integer CR-branch normalization, preserved hooks and
symbol inventory. Native call lookup uses a sparse exact bucket directory;
nonblocking imports skip unnecessary lock eligibility checks; validated shader
ALU descriptors are decoded once. All private source/object caches stay local.
Host tests pass; -O2 adds ~4.69 MiB AOT TEXT and hardware performance remains
unverified. For compact builds use VITA_AOT_OPT=s.

### M61 native texture streaming and synthetic workloads

[Design, latest evidence, and tests](../new%20chat/M61_NATIVE_TEXTURE_STREAMING_AND_SYNTHETIC_REGRESSION.md). Exact single-copy linear RGBA8 texture cache, Cortex-A9 NEON row conversion/comparison, mapped compact-format certification, cached vertex/fragment fetch metadata and locality improvements. Scalar and SIMDe synthetic workload checks 1.4M pixels and a 24-image working set without increasing cache budget; optional asset-free GXM benchmark runs the same workload with an independent readback oracle. No device FPS claim.


### M62 AOT RAM windows, GXM fragment completion and shader register packing

[Design, latest log analysis and regression evidence](../new%20chat/M62_AOT_WINDOWS_GXM_COMPLETION_AND_SHADER_PACKING.md). Checked single-page AOT transaction windows with unchanged original fallback; per-flight fragment completion gated by full-image startup oracles and scoped immutable generations; scalar lane packing with legacy allocator fallback, proven arithmetic and exact static uniform dependency keys. All 45 owner-local units compile with unchanged symbol inventories. New synthetic memory, completion and shader machine differentials; asset-free benchmark compares fragment finish vs gated notification. Extended M61 log identifies CPU nonuniform-depth fallback cascade; prioritize exact depth preservation and native masked geometry next. M62 device results remain unverified.


### M63 mesh DMA, scan-resistant textures, ARMv7 and native depth restoration

[Design, owner-log analysis and synthetic regression methodology](../new%20chat/M63_MESH_DMA_CACHE_AND_DEPTH_RESTORATION.md). U16 DMA alignment at all validation layers; extended whole-AOT checked memory transactions; bounded protected cache with admission history, exact validity unchanged; scalar liveness and masked/depth-only native lowering; hardware-gated nonuniform depth/stencil restoration and layered color oracle. No device speed or complete model-rendering claim.

### M81 whole-render-path Turbo16 and live-uniform vertex templates

[Handoff, evidence and verification](../new%20chat/M81_TURBO_COLOR_AND_NATIVE_VERTEX_TEMPLATES.md).
The opt-in `VITA_LOCAL_POSTFX_PREVIEW=16` (or `fast_postfx.txt` override)
omits single-source dependent screen effects and approximates detached
color batches at reduced resolution; representative MSAA color avoids
per-sample coverage replay. Exact mode retains original color semantics.
Exact integer root/channel composition and live-uniform shader templates
apply independently. Original M80 AOT object cache remains compatible.
Device admission and performance remain unverified; the approximation
can change appearance and sample-color observations.
