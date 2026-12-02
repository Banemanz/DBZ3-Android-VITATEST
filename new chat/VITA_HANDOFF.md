# Vita continuation — 2026-11-30

Fork: Banemanz/DBZ3-Android-VITATEST, base 4dc03bd9 (Dragon Fury 0.8.0).
Work on the Vita PR, not main. Android sources and existing patch sequences
are deliberately unchanged. See vita/README.md for the implementation,
commands, exact toolchain/SDK pins, limitations and milestones.

## Evidence and priorities

- Actual ReXGlue v0.10 source maps the virtual address space plus a separate
  512 MiB physical view above the 4 GiB boundary. The Vita cannot reproduce
  that mapping. The new opaque-base ABI and checked sparse memory are the
  independent first step.
- The Android fork already uses a high-level graphics translator. Study the
  upstream hook map, cmake/renut.cmake, and tools/renut; do not port Android
  Vulkan/Gradle or the complete Xenia renderer. The hook map is for US HD.
- Source-generated game binaries and data are purposely absent; no playable
  build or real game trace could be tested here.
- The probe tests memory, dispatch, high-product math, FPSCR and (when using
  SDK headers) real SIMDe/context code. CI emits an asset-free VPK.
- Next development: actual SDK codegen-produced synthetic test corpus,
  import census and bounded native kernel/heap/loader implementation. Avoid
  claiming playability until the title entry point and rendered frames run
  and are verified on Vita. Keep testing the Android-independent core.


## M2 continuation

- User confirmed v1 green screen on Vita3K (intentional pass). Emulator is the
  short-term test target; do not demand a modded Vita.
- The user supplied three local XEX files; B3 and B1 exactly match the US
  executable hashes in the Android repo. Only B3 is targeted. Do not upload
  these files or decoded images, and do not require public game assets.
- M2 contains one-time disc extraction to the persistent DBZ3 folder,
  user-facing path and progress, SHA-256 checking, 64-bit native offset
  reads, validated XEX page mapping, and initial stack loading; no linked
  game core yet. Last tested real B3 mapping on Linux: 7,143,424-byte image
  (0x6d0000), 256 KiB initial stack, 64 TLS slots, 372 import records / 192
  distinct exports (160 kernel, 32 XAM; 12 kernel variables).
- Use XEX security descriptors, not PE SizeOfImage: actual PE sections share
  4 KiB pages and the decoded XEX allocation is bigger than PE SizeOfImage.
- Actual original PCH static body tested with a synthetic weak-alias fixture:
  host GCC rejects original attribute placement; overlay corrects it and
  supplies monotonic 50 MHz timebase/global lock/explicit traps.
- Next: compile owner-generated core locally; use actual import census to
  implement VM/physical allocation, thread/TLS, synchronization, filesystem
  and other APIs with real behavior. Avoid silent success stubs. Later GXM.
- Vita3K path and build commands: vita/README.md. VPK upgrades keep data
  under ux0:data/vita-recomp-probe/DBZ3; ISO can be removed after extraction.

## Native codegen audit continuation

- Official Linux x64 v0.10.0 SDK release works locally. Upstream B3 manifest
  and config from novapowers0 master generated the owner's exact US core
  in about 4.5 s, 95 written files, 47 MiB. Generated code is ignored; the
  original project's generated README also instructs not to commit it.
- Full overlay converted 6,921 recognized raw accesses; all 45 static
  init/recomp translation units passed Vita GCC ARMv7 syntax checks.
  Register/DLL integration is intentionally not counted. See the two new
  local audit scripts. Native object compilation audit is separate from
  game linking. No original executable, generated source or object was
  uploaded.
- VirtualArena and TlsSlots model reservation/commit/decommit/release and
  per-thread slot values for future Xbox kernel ABI wrappers. They do not
  yet implement the complete Xbox KTHREAD/PCR/import state. Do not confuse
  internal primitives with a complete kernel.

- Full local ARMv7 object audit completed: **45/45** at -Os; 9,273,339
  pre-link section bytes (8.84 MiB), 236 unresolved cross-object symbols,
  180 of which are the actual imported functions. The earlier XEX census
  identifies 12 additional variable imports. No objects are committed.
  CPU translation/codegen is viable through native object compilation;
  linking, kernel ABI, guest thread startup and graphics are not done.
- Latest tests: host real-context 63/63, loader 24/24, Python 7/7;
  ASan/UBSan synthetic 58/58 plus 24/24 and 7/7 (detect_leaks=0 due to
  local environment); native VPK successfully cross-built. M2 VPK already
  delivered, includes one-time media import and actual image load, not AOT.


## M4 bootstrap and kernel ABI

- Native 960×544 display remains the target, with 60 Hz output cadence (not
  a verified 60 FPS game). Quad Cortex-A9, 512 MiB system RAM / 128 MiB VRAM
  are hardware totals, not a guarantee of application-available RAM.
- XEX TLS metadata now includes raw/template addresses and lengths, and
  import descriptors are decoded from mapped big-endian words. Pair
  ordinals and detect malformed/duplicate records. Guest variable binder
  preflights all supplied mappings and restores read-only page protection;
  actual export objects are not yet implemented.
- KernelAbi creates a single guest bootstrap stack, PCR, KTHREAD and
  static/dynamic TLS. The real context binding sets r1/r13; test fixture
  calls native exports directly and through a synthetic thunk.
- Kernel export definitions are public ABI-only: 22 functions, dispatch
  using r3–r8 and SDK-compatible C linkage. Physical allocations select
  A/C/E address view with a single backing, alignment/range checks, and
  release all aliases. No GPU synchronization yet. Virtual allocation and
  query are a supported subset, not a complete Xbox NT heap.
- Media import now requires an original ISO; fresh staging publishes
  disc-import-v1.txt together with the files. Older extracted installs
  must revalidate every selected file against disc bytes before receipt
  creation. The receipt isn't a cryptographic ownership proof.
- No AOT code, artifacts or copyrighted game files are pushed or packaged.
  Follow PR #1, Android unchanged. Next high-value work: process/handle
  objects, actual variable imports, Rtl critical sections, sync/wait and
  filesystem API, then title-independent GXM render tests. Do not execute
  game entry until required kernel services, exceptions and graphics
  hooks are valid; no fake successful stubs.
- Verification: final real-context Linux 83/83; loader 34/34; ASan/UBSan
  synthetic 78/78 plus loader 34/34; Python 7/7 in both suites. Real
  local US XEX: 192 imports, 19 supported function imports, 12 variable
  imports, 7,417,856 bytes of unique guest backing at bootstrap. The native
  ELF32 ARM build defines the 19 corresponding previously unresolved AOT
  symbols, without linking the AOT objects. VPK archive verified locally.
  This is still a compatibility probe, not a playable port.


## M5 — kernel object/file/module ABI and native GXM

- Same PR #1 branch, no changes to Android and no copyrighted executable,
  recompilation objects, shaders or game data checked in or packaged.
- Real SDK namespace wrappers now use r3–r10 plus the ninth argument at
  r1+0x54 (PPC64 right-justified word). 71 ABI exports in total, including
  66 of the 180 actual function imports (62/148 xboxkrnl, 4/32 XAM).
  These are scoped implementations, not full parity for all inputs.
- Guest handles in Xbox-style high handle space; dispatcher events,
  semaphore counts, duplicate/close, named objects, typed references and
  reference lifetimes, native pointer waits, wait-any/all; finite timeout
  respects duration. No scheduler or alertable APCs; unsignaled infinite
  waits fail explicitly. Pool uses 64 KiB slabs and 16-byte extents,
  reclaims empty slabs. Critical sections are recursive for the bootstrap
  thread only; contended enter needs actual scheduling.
- Explicit verified read-only mount catalog game: => extracted files.
  NtOpenFile/NtCreateFile (read-only), NtReadFile, file position, standard
  and network metadata, full attributes query, EOF and duplicate cursor.
  No writes or arbitrary host paths. File timestamps unspecified.
- KernelModule preserves original XEX header bytes in read-only guest
  memory and creates LDR record, command line, typed object descriptors,
  basic hardware/import ABI version and writable video pointer fields.
  9/12 actual variable imports have storage. Remaining KeTimeStampBundle,
  VdGpuClockInMHz, KeCertMonitorData intentionally unresolved. Variable
  relocator still fails closed on any missing import; no title launch.
- XAM input provider serialization + Vita controller mapping; native video
  mode 960x544/60 Hz. No rumble/l2/r2 emulation. UTF16/UTF8 conversions,
  Gregorian FILETIME and a subset of status-to-error conversions.
- GxmBackend uses real VitaSDK GXM context/render target, shader patcher,
  two CDRAM buffers, GPU vertex/index/texture storage, depth/stencil and
  alpha blending, verified canonical draw packets. Synchronous GPU finish
  and vblank; not a performance claim. Generic MIT libvita2d shader objects
  from pinned commit a8f15ab09d5233f0a4e4ad0e8f6ade0da888cbed, only color
  and texture programs; license copied into VPK. Triangle starts original
  procedural texture/depth/alpha scene, Circle returns to main.
  Linux reference renderer consumes the same frame packet; preview is
  not a GPU capture. D3D/Xenos state and shader translation not yet done.
- Next: true guest thread scheduling, APC/waits, remaining imports and
  exception handling, read/scatter/directory/save layer, audio, and
  D3D-style resource/state translation above GxmBackend. Original disc
  gate still mandatory for actual title data. Do not link/ship game-derived
  objects or claim in-game boot; the native runtime and reference tests
  are independently useful.

### M5 final verification
- Linux final: 114/114 runtime, 60/60 loader/render, 7/7 Python tests.
- Address/undefined-behavior sanitizer pass: 109/109 runtime, 60/60
  loader/render, 7/7 Python tests (leak detection disabled on this host).
- Local owned-image layout: 7,143,424 image bytes / 7,430,144 backing
  bytes, 66/180 function handlers and 9/12 variable storage; code
  read-only checks passed. No game-derived code linked or distributed.
- VitaSDK final ELF32 ARM hard-float build and VPK ZIP integrity passed.
  Archive contains eboot.bin, sce_sys/param.sfo, shader MIT notice.
  Native GXM runtime execution in Vita3K has not been verified.

## M6 — cooperative execution, file services and display repair

- User reports black screen on M5. Attached probe.log shows all 115 native
  runtime checks passed and reached original ISO gate, no GXM scene log.
  So the process ran; display presentation is the likely problem, not
  demonstrated executor failure. No Vita3K available in Linux environment.
- M6 setup now uses GXM textured status packet, aligned 1024-pixel display
  stride for 960x544, real GXM display queue, heartbeat, callback, finish
  and vblank. Restore/drain on teardown; CPU fallback re-submits on each
  vblank (logs changes in error status only). The status_frame host
  reference strips padding and reproduces pixels.
  Native emulator black-screen fix not verified yet.
- New GuestScheduler uses native worker stacks with a single active guest
  execution token; this avoids data races in the sparse page tables.
  ExCreateThread and startup trampoline, NtSuspendThread/NtResumeThread,
  ExTerminateThread and normal return, wait-any/all and finite deadlines,
  yielding, recursive critical-section contention, per-thread PCR/KTHREAD,
  static/dynamic TLS. Guest stack reclaimed on return, thread state and
  dispatcher retained until handles/refs released; up to 56 worker slots.
  Does not preempt CPU-bound loops, emulate system processes, or perform
  real priority scheduling/affinity beyond one virtual CPU. Scheduler
  detects no-progress indefinite waits rather than falsely succeeding.
- User-mode APC queue by thread address; NtQueueApcThread and synchronous
  file completion callbacks. Alertable waits/delay deliver a callback on
  the correct worker stack with a copied PPC context and a fresh bounded
  guest frame, then return STATUS_USER_APC. Kernel APCs/DPCs and exception
  handling remain outstanding. Spinlocks store PCR owner and IRQL; blocking
  at raised IRQL fails explicitly.
- Read-only mount catalog includes directory enumeration, wildcard filtering,
  file/volume info and scatter reads. NtQueryDirectoryFile reads ninth PPC
  arg at stack+0x54. Separate explicitly registered save: mount supports
  flat safe names only, 32 MiB per-file cap, create/open/overwrite, read/
  write/gather, actual flush and metadata; no guest-driven arbitrary host
  path, delete, rename, nested dir or content package mapping. Linux
  openat/O_NOFOLLOW, inode and hard-link checks; Vita native I/O. Native
  UX save directory ux0:data/vita-recomp-probe/save. Original data untouched.
- XAM allocation/free through owned pool records, module execution info,
  actual imported ABI version, default English, opt-in local offline profile
  (signed out by default, no live authentication). 94/180 actual function
  imports now have handlers (some scoped/error paths); 9/12 variable exports
  still available. Real local XEX mapping 7,143,424 bytes / 7,430,144 backing,
  code protection passed. Generic runtime only, no title execution.
- Next blockers: safe scheduling points beyond kernel waits, kernel APC/DPC,
  unwind/exception and dynamic module lifecycle, content/device APIs, native
  audio and XAudio/XMA translation, remaining 86 function imports/3 variables,
  D3D/Xenos state/resource/shader translation. Keep same PR, no game files
  or compiled title content and no claims of gameplay boot. User requested
  no more interim VPK delivery until actual readiness.

### M6 verification
- Final Linux real-context 139/139 runtime, 83/83 loader/render/save,
  7/7 Python tests. ASan/UBSan synthetic 134/134 runtime, 83/83 loader,
  7/7 Python tests (local leak detection disabled).
- Owned-image import census 94/180 function imports and 9/12 variables,
  actual original image still mapped read-only. Native ARM ELF defined
  symbols intersect exactly 94 of the previously inventoried imports.
- VitaSDK ELF32 ARM hard-float build and VPK archive integrity passed.
  Native pthread scheduling, GXM display and save I/O still require
  actual Vita3K/device execution; no gameplay validation or title AOT.

## M7 — generated scheduling, dispatcher timers/DPCs and audio transport

- M6 remains the last visual bring-up baseline. The user asked to continue
  functional work and hold interim VPKs; no title AOT linked or packaged.
- Generated PCH REX_FUNC_PROLOGUE now invokes Execution::checkpoint using
  a 256-function-entry quantum. KernelAbi attaches the callback; scheduler
  yields the guest token only outside raised IRQL and the native recursive
  global lock. The lock tracks per-host-thread nesting; blocking imports
  inside the lock are rejected, not silently allowed to deadlock.
  Call-free loops and asynchronous interrupts are still unhandled.
- KernelDeferred owns up to 256 pending pointer-based KTIMERs and up to
  128 queued XDPCs. Full 64-bit r4 due-time marshaling, relative/absolute
  FILETIME scheduling, periodic missed-tick coalescing, timer cancel/rearm,
  notification vs auto-reset synchronization state, duplicate DPC detection
  and cancellation. GuestScheduler pumps deadlines even when no guest
  thread is runnable; the pump only touches guest RAM with the serialized
  token and never executes guest routines. DPC worker has independent
  PCR/TLS/stack, invokes four-argument callbacks at IRQL 2, then yields.
  The timer-induced DPC system arguments are zero, no in-memory global
  dispatcher queue or kernel APC rundown; do not assume full timer ABI.
- AudioTransport has 8 clients, 8 queued frames per client and monotonically
  assigned 0x4155xxxx handles. Register callback descriptor is two guest
  BE words: function and context. Independent guest worker invokes the
  function with a pool-owned pointer to the wrapped context. It uses
  finite polling when the device needs more frames. Submit reads 6 x 256
  BE F32 samples, FL/FR/FC/LFE/BL/BR, folds center/surround at -3 dB,
  drops LFE, clamps and quantizes stereo S16, copies into a bounded queue.
  Native Vita SceAudioOut 48 kHz stereo thread mixes host-owned frames
  and uses a minimum frame cadence on faster emulator devices. Explicit
  backpressure, bad handles and failed port errors; no fake success.
  Unregister removes queued frames and retires callback storage when the
  worker exits. Host and native synthetic fixtures use manual output to
  verify samples without requiring an actual audio device. No XMA decode,
  full XAudio engine, actual emulator audio, or title runtime validation.
- Modified build scripts compile/link both new components; native build
  links SceAudio_stub. Existing owned-image gate, GXM status/display path
  and separate save mount remain unchanged.
- Next: dynamic module/procedure lookup and guest exception/unwind;
  kernel APC lifecycle, content/device APIs, XMA context and decode;
  remaining graphics initialization/imports, D3D-style resource/state
  translation, programmable shaders and Xenos texture mapping.
  Maintain same private PR, do not upload title-derived objects or data,
  or claim actual gameplay readiness.

### M7 verification
- Linux actual SDK PPCContext/PCH: 165/165 runtime checks, 83/83
  loader/render/save, 7/7 overlay tests. ASan/UBSan synthetic: 160/160
  runtime, 83/83 loader/render/save, 7/7 overlay; leak detection disabled
  locally. No sanitizer errors observed.
- Owned-image metadata and memory validation: 101/180 actual function
  imports covered (7 newly covered: two DPC and five render-driver/audio
  services), 9/12 variable imports mapped. XEX image/backing unchanged
  (7,143,424 / 7,430,144 bytes); code read-only check passed.
- VitaSDK ELF32 ARM EABI5 hard-float executable built successfully.
  Defined native import wrappers intersect exactly 101 audited names.
  VPK archive integrity passed; no title AOT/content included. Retain
  build in ignored local output; no intermediate package sent to user.
- Emulator/device execution of these services and actual title boot have
  not been verified. The native audio output port is not exercised by
  the Linux/manual-sink test. Do not conflate import coverage with
  gameplay progress.

## M8 — linked-module registry, variadic CRT and platform ABI

- No title core linked. Continue on same private PR; no generated title
  artifacts or game data committed, ISO verification unchanged.
- KernelModule now has main-export registration and explicit prelinked image
  registration. KernelAbi validates exports/entry against actual dispatch
  mappings. XexGetModuleHandle finds case-insensitive names; XexLoadImage
  accepts only known prelinked names, zero flags and compatible minimum
  version, tracks 16-bit load count in guest-visible loader record. Main
  and system libraries remain resident; last nonresident reference unmaps
  loader metadata, new activation receives a different handle (bounded
  monotonic metadata pool 0x6c000000–0x6c7fffff). No guest pointer is
  converted to host function address. XexGetProcedureAddress uses ordinal
  or case-sensitive symbol name, requires actual mapped function, zeroes
  output on failure. Code for prelinked libraries remains resident even
  after logical unload, so previously cached callable pointers are not
  invalidated; no external XEX reading/decoding, arbitrary module codegen,
  dependency linking, DllMain or thread attach/detach.
- In real SDK-context builds install_runtime_exports(exec,kernel) adds
  actual implemented wrappers at dedicated 0x6c800000/0x6c801000 guest
  call-token pages. Execution::extend preserves existing mappings and
  rejects duplicate addresses as one table transaction. Setup errors are
  fatal; no partial runtime may launch. The runtime modules report
  imported ABI versions if available, not a claim of complete kernel
  compatibility. Variable and unresolved exports are not invented.
- KernelFormat implements DbgPrint, sprintf, _snprintf, vsprintf,
  _vsnprintf, vswprintf, _vsnwprintf, _vscwprintf. Dispatch with full
  PPCContext mandatory; direct 32-bit KernelArgs cannot represent GPR
  width or stack args. PPC64 register slots r3–r10, then 8-byte stack
  slots starting SP+0x50 (ninth low word +0x54); array va_list uses BE64.
  Format parser validates directives and uses individually typed,
  normalized numeric libc conversions. Guest wchar_t is 16-bit;
  output marshaled explicitly BE. Bounded reads/format/field/output
  and no %n or positional directives. Guest faults remain explicit;
  invalid format returns -1, sign-extended in r3. _snprintf and
  _vsnprintf truncation semantics mirror the pinned SDK implementation.
  Numeric floating-point formatting depends on host libc; exact Xbox
  NLS/code-page/locale and device printf behavior still require testing.
- ExGetXConfigSetting supports only defined virtual AV region, UTC bias,
  language, widescreen and stereo, handles size-only and short buffers;
  XGetAVPack returns the virtual VGA profile and XGetGameRegion returns
  NTSC-U only, not unrestricted region flags. Not a region/security
  bypass. ObReferenceObject accepts only known managed pointer records;
  close/dereference retains actual ownership. RtlUpcaseUnicodeChar uses
  a compact 184-range table derived from Python Unicode Data 15.0.0:
  1,163 singleton BMP uppercase mappings; multi-unit expansions
  unchanged, no exact Xbox NLS version promise. Reproduce/verify via
  `python3 tools/vita/generate_unicode_upper.py --check` with Python 3.12.
- Next: kernel APC rundown, guest context/exception unwind (need verified
  PPC context and dispatch semantics; do not pretend host exceptions
  implement guest structured exception handling), content/device and
  notification lifecycle, XMA decode, Xenos resource/state/shader work.
  Native audio/GXM presentation still unverified on Vita3K.

### M8 verification
- Linux real SDK-context: 182/182 runtime, 95/95 loader/render/save,
  7/7 Python overlay tests. ASan/UBSan synthetic run: 177/177 runtime,
  95/95 loader/render/save, 7/7 overlay; local leak detection disabled.
  No sanitizer errors observed. Unicode table regeneration verified.
- Owned-image metadata check: 115/180 function handlers, 9/12 variable
  exports available, original code pages read-only. Image/backing sizes
  unchanged (7,143,424 / 7,430,144 bytes). 14 newly covered actual imports.
- VitaSDK ELF32 ARM EABI5 hard-float link and VPK ZIP integrity passed.
  Defined native wrapper names intersect exactly 115 audited names.
  No title AOT or data linked. No intermediate package delivered.
- M7 PR-triggered CI completed successfully. M8 device/emulator execution
  is unverified; the native printf implementation depends on Vita libc,
  and the generic module resolver is exercised with asset-free fixtures.

## M9 — local content-device services, enumerators and notifications

- Implemented a generic saved-game catalog, separate from original media:
  `KernelContent` records are 0x134 bytes, with canonical bounded ASCII
  filename and BE UTF-16 display metadata. Persistent <xuid>-<name>.hdr
  and <xuid>-<name>.files entries live under the configured private
  content root. Local user slot 0 uses configured offline XUID or anonymous
  zero; common slots 0xFE/0xFF use zero. No network accounts, STFS,
  marketplace content or licensed-data claims. Vita uses the actual
  ux0: device's free/total bytes via sceIoDevctl; Linux uses statvfs.
- XamContentCreateEx handles CREATE_NEW, OPEN_EXISTING, OPEN_ALWAYS and
  CREATE_ALWAYS for nonexistent packages; existing-package destructive
  requests return ERROR_NOT_SUPPORTED. Cache/content-size arguments are
  space hints only, not reserved allocations. Full PPC64 r10 and ninth
  low-word stack argument SP+0x54 are marshaled in dispatch.
  Canonical root aliases point exclusively into the safe writable-save
  layer; duplicate mounts, path traversal, nonregular/symlink headers
  and busy unmounts are rejected. Created headers are flushed before
  mounting; failed writes roll back only newly created entries. A corrupt
  or interrupted preexisting package is not overwritten automatically.
- XamContentClose removes the aliases once all live file handles close.
  XamContentGetCreator consults persisted metadata and profile identity.
  XamContentCreateEnumerator snapshots up to 256 local packages after a
  bounded 4096-entry scan and sorts by canonical key; XamEnumerate returns
  at most 64 requested records per call, preserves cursor on short buffer,
  and reports exhaustion. Duplicated handles share actual cursor.
- KernelObjects supports waitable notification listeners (64-bit category
  mask, max version 10, bounded 128-entry queue); matching retrieval or
  FIFO retrieval removes one item, duplicate handles share the queue.
  Signaled only when nonempty; used by XamNotifyCreateListener /
  XNotifyGetNext. No invented notifications: a serialized host provider
  calls post_notification explicitly. Enum handles are nonwaitable.
- XAM overlapped requests validate event and mapped callback, reserve
  completion capacity, perform local operation synchronously, set pending
  (997), reset retained event, and publish actual result/length/HRESULT,
  event signal and optional user APC after at least a scheduler turn.
  Up to 64 requests; no duplicate in-flight record. Issuer APC lifetime is
  retired on thread exit, preventing transfer to reused KTHREAD slots;
  completion storage in a reclaimed thread stack/state is finalized before
  free. Guest must retain other overlapped/output buffers while pending.
  No native background guest RAM access or true background filesystem I/O.
- Native startup mounts a new separate content folder alongside the
  existing save folder. Original ISO requirement and read-only import
  remain unchanged. No title AOT or title data packaged or committed.

### M9 verification

- Linux real SDK-context: 194/194 runtime, 118/118 loader/render/save,
  7/7 Python overlay checks. Sanitized synthetic: 189/189 runtime,
  118/118 loader/render/save, 7/7 Python; ASan/UBSan passed with leak
  detection disabled locally. Includes worker exit with pending request
  on its stack and in retained memory; reused KTHREAD receives no old APC.
- Local owned-image metadata: 124/180 function imports (nine new),
  9/12 variable imports available; code still read-only, image/backing
  unchanged at 7,143,424 / 7,430,144 bytes. This does not establish
  title entry or gameplay. M8 PR-triggered CI completed successfully.
- Next high-value graphics work: build a generic bounded GPU command
  resource/queue layer and connect validated indexed draws to GXM; then
  handle initialization, interrupt routing, read-pointer writeback and
  swap through an actual backend. Do not mark VdInitializeEngines,
  VdInitializeRingBuffer, VdEnableRingBufferRPtrWriteBack or VdSwap
  as implemented by no-op return values. XMA context/codec, message
  transport, exception/unwind, and three unresolved variables remain.
  Target native 960×544 output, no promised gameplay or frame rate.
- Final VitaSDK native ELF32 ARM EABI5 hard-float link succeeded; defined
  import wrappers intersect exactly 124 audited names, VPK ZIP integrity
  verified. No game code/content linked. No Vita3K/device execution,
  title entry, or game-render verification; no interim VPK delivered.

## M10 — generic graphics resources, GXM state and bounded PM4 transport

- New `GraphicsDevice` is an independent resource/front-end boundary,
  not Xbox D3D ABI: persistent vertex/index buffers, immutable texture
  snapshots, monotonic handles, transactional guest-memory uploads and
  validation. Default 24 MiB live-resource budget, 1024 resources. Input
  uses explicit BE position/UV floats and RGBA/ARGB byte attributes,
  BE U16/U32 indices, signed base-vertex rebasing, and triangle list,
  strip/fan conversion to native U16. Geometry conversion caches exact
  range/revision/layout inside a frame. Linear pitched RGBA/BGRA/ARGB,
  BE RGB565 and little-endian linear BC1/2/3 decode to U8U8U8U8; no
  Xbox GPU fetch/endian/tiling decoder or arbitrary vertex declaration.
- `Frame` contains all per-draw state, bounded at 65,535 vertices,
  196,608 indices, 1,024 draws, 64 textures and 8 MiB padded texture
  storage. Snapshot ownership permits releasing/updating resources
  after recording; callers should promptly retire finished frames.
  Row-vector transforms use D3D clip-depth [0,w]. CPU reference now clips
  in homogeneous space, perspective-correctly interpolates UV/color,
  supports depth comparisons, culling, additive/alpha/opaque blends,
  and point/bilinear clamp/repeat sampling. It is a semantic oracle,
  not a GPU performance benchmark or a Vita3K capture.
- Native GXM uses per-frame texture descriptors and persistent mapped
  texture blocks keyed by shared snapshot identity; 8 MiB cache plus
  64 pages of allocation rounding, expired weak refs/LRU eviction only
  after preceding scene finishes. Legacy inline setup texture remains
  separate (4 MiB). 8-pixel linear texture pitch handles NPOT images.
  Separate additive shader patch alongside opaque/alpha, per-draw
  matrix uniform, cull/depth state, texture filters and address modes.
  Queue drains/scene finish remain synchronous for correctness, no
  measured 60 FPS claim. Native clip/depth/cull parity still requires
  Vita3K or real Vita. Triangle now runs independent resource-device
  fixture with two animated textured planes and guest U32 indices.
  Host suite writes host-import-screen.ppm.graphics-device.ppm (960x544).
- New `GpuRing` owned by KernelAbi handles VdInitializeRingBuffer
  (0x1c3), VdEnableRingBufferRPtrWriteBack (0x1b6), CP_WPTR, CP_RPTR,
  known control registers at MMIO 0x7fc80000..0x7fc8ffff, and guest BE
  read-pointer writeback. Physical A-view mapping spans are verified
  each pump. Ring size 16..262144 dwords, one reserved empty slot;
  register shadow is allocated lazily, validity tracked (no invented
  reset values). Type 0/1/2, type 3 NOP, REG_RMW, REG_TO_MEM, MEM_WRITE,
  WAIT_REG_MEM, INDIRECT_BUFFER(+PFD) supported. Up to 8 nested
  indirect lists of 65,536 dwords each; no cycles/overlapping active
  lists, ring/writeback overlap, or writes into command streams.
  Packet budget and serialized scheduler pump prevent spin, and wait
  compares actual register/memory values. Incomplete packets do not
  mutate state; unsupported/predicated commands leave root cursor at
  first unsupported packet, also retaining the indirect cursor.
  Parent indirect pointer advances only when child completes. No draw,
  event, GPU IRQ, shader upload, EDRAM or swap packet execution; keep
  VdInitializeEngines and VdSwap unresolved rather than no-op.
- References: pinned ReXGlue v0.10.0 command_processor.cpp and xenos.h
  (PM4/public register semantics); pinned MIT libvita2d (row padding and
  four generic shader objects already used); VitaSDK psp2/gxm.h;
  Vita3K SceGxm.cpp verify_texture_mode and Vulkan sync_state.cpp;
  vitaGL README (extra shader-compiler dependency avoided). The new
  code is independent; no title-derived shader or captured draw
  stream, title binary or AOT is present in repository/package.

### M10 verification

- Linux real SDK context: 209/209 runtime checks, 147/147 loader/render/
  storage checks, 7/7 Python overlay. ASan/UBSan synthetic: 204/204
  runtime, 147/147 loader/render/storage, 7/7 overlay; leak detection
  disabled locally. Both fixtures exercise exact read pointer,
  partial packet, wrapped ring, blocked memory wait, indirect command
  budget, endian writes, unsupported draw and stale allocation.
- Owned-image metadata test: 126/180 function exports supported
  (+2 from M9); 9/12 variables mapped; read-only code, unchanged
  7,143,424-byte image and 7,430,144-byte backing. Not execution proof.
- Next: generic PM4 shader load/constant update, vertex/index/texture
  fetch descriptors and actual draw lowering to native resources.
  Implement render-target lifetime/resolve and GPU IRQ/presentation
  contracts before claiming swap or engine init. Xenos tiled fetch
  addressing and programmable shader lowering remain major separate
  work; do not substitute a universal fixed shader and silently
  acknowledge draws. XMA and exception handling remain pending.
  ISO importer/receipt unchanged; no interim VPK provided.
- Final VitaSDK link: ELF32 ARM EABI5 hard-float, archive integrity
  passed; the native defined-wrapper intersection with the 180 audited
  unresolved function names is exactly 126 (includes both new Vd
  handlers). M9 PR-triggered CI completed successfully. Native output
  has not been executed in Vita3K or on hardware. No game-linked VPK.

## M11 — GPU command, fetch and native shader specialization

- Extended independent PM4 transport: typed SET_CONSTANT (ALU 2048
  words, fetch 192, bool 8, loop 32, register 2048), absolute
  SET_CONSTANT2/SET_SHADER_CONSTANTS, physical LOAD_ALU_CONSTANT;
  validates entire bank/range before writes. IM_LOAD and
  IM_LOAD_IMMEDIATE capture complete BE instruction memory into
  immutable VS/PS snapshots, 4096 dword cap, start=0, divisible by 3.
  Identical current upload retains identity. No promise of full
  microcode validity until shader translation.
- DRAW_INDX (zero viz query token) and DRAW_INDX_2 dispatch through
  explicit DrawSink, accepted only after backend validates/enqueues.
  DMA U16/U32 and auto-index sources, four GPU endian permutations,
  24-bit index offset/wrap/clamp. Validates mapped rounded dword extent.
  No tessellation, immediate indices or predicated/query draws. Draw
  initiator/DMA shadow registers update after accepted draw. COND_WRITE
  implements actual register/memory compare and conditional write.
  WAIT_FOR_IDLE and VS_DONE_TS/PS_DONE_TS writeback block with unchanged
  cursor until sink reports real completion; no fabricated counter,
  unsupported event kinds/IRQ remain pending. External caller must
  arrange partial flush/retirement when a fence occurs mid-frame.
- `xenos_fetch` uses explicit shifts instead of host bitfields:
  vertex fetch slot 0..95 physical address, size, endian; supported
  float1/2/3/4 and UNORM8x4, bounds-checked stride+signed offset,
  swizzles including 0/1. `xenos_tiled_offset` handles 2D block
  micro/macrotiles, bank and pipe bits, 2/4/8/16 bytes per block.
  `TextureFetch` handles base-level nonstacked 2D; 256-byte linear
  row alignment, padded tiled block extents, up to 1024x1024, four
  byte-lane swaps, RGBA8/R5G6B5 (low red; W replicates B), BC1/2/3,
  constant/component descriptor swizzles, point/bilinear clamp/repeat.
  No packed mips, cube/3D, array, gamma/signed or anisotropy. Texture
  cache compares exact guest source bytes to avoid stale reuse even
  when guest writes directly to physical memory.
- `xenos_shader` implements a narrow straight-line specialization
  of real Xenos encoding: two packed 48-bit CF instructions/3 words,
  NOP/ALLOC(no memexport)/MARK_VS_FETCH_DONE/EXEC/EXEC_END; validates
  instruction addresses, counts and fetch/ALU selection, caps 128 ops.
  Full VFETCH of r0.x index, no relative/predicated/mini, xyz1 position
  from float3, float2 UV or byte UNORM4 varying. MAX with identical
  operands and explicit exports or DP4 temp/constant for all four
  position components. Pixel shader exactly one varying MAX export or
  single 2D normalized TFETCH plus MAX to color0. Rejects unsupported
  ALU, source mods, scalar coissue, control flow, texture state.
  Matrix uniforms are reconstructed from true float constants; native
  GXM performs transforms/sampling. This is a constrained native
  specialization, not programmable shader translation in general.
- `XenosDrawBridge` maps streams once per draw, decodes only referenced
  vertices, rebases into bounded U16 frame, triangle list/strip/fan,
  full-screen single external target and verified raster subset. Frame
  caps from M10. Decoded textures retain immutable identity; 16-entry
  LRU, 12 MiB source+decoded padded total cache, additional 8 MiB frame
  snapshots held until retired; native GXM cache is separate.
  Shader plan caches current VS/PS pair; multi-pair/disk cache remains
  future work. Geometric capacity growth in both resource front ends
  avoids quadratic allocation behavior. Explicit external begin/finish/
  retire and synchronous GXM submission. No EDRAM target mapping or
  general guest display lifecycle yet. Fixture attached only to
  independent Triangle test, not a title execution context.
- Original `Pm4Fixture` builds both actual shader upload paths, typed
  fetch/float constants, tiled asymmetric RGBA8 and two independent
  vertex streams. Native Triangle submits DMA U16 and auto-index strips;
  animates matrix constants, both use same shader/texture identity.
  Host output `host-import-screen.ppm.pm4-reference.ppm` at 960x544.
  Reference is a CPU semantic image and not a physical Vita capture.
- References: ReXGlue v0.10.0 `command_processor.cpp`,
  `include/rex/graphics/{xenos.h,registers.h,register_table.inc,format/ucode.h}`;
  Xenia docs/gpu.md and texture_address.h (public 2D tiled offset
  semantics); VitaSDK, MIT libvita2d, Vita3K; Daytona arcade recomp
  Vita README (per-core profiling and shader/layout caching ideas).
  Independent implementation, no title-derived code/shader or media.

### M11 verification

- Real SDK Linux: 209/209 runtime, 169/169 loader/render/storage, 7/7
  overlay checks. ASan/UBSan synthetic: 204/204 runtime, 169/169
  loader/render/storage, 7/7 overlay (leak detection disabled locally).
  Tests cover DMA endian exchange, typed bank bounds, source snapshot
  lifetime, conditional writes, blocked/retired shader events, known
  tiled addresses and bijection, partial BC1 blocks, R5G6B5 swizzle,
  real command-driven geometry and texture identity through ring wraps.
- Linux optimized benchmark: 500 warm independent fixture frames
  (1000 translated draw packets plus 500 native clears) prepared in
  1,132 microseconds (~2.3 us/frame), excluding rasterization, actual
  GPU submission, display/vblank, guest CPU and game workload. This
  validates caching/command overhead for a tiny workload only; not a
  claim of Vita FPS. 60Hz requires 16.67ms frame budget on real target.
- Next: general shader operations and pipeline cache, larger geometry
  and state stress fixtures, EDRAM render targets/resolve, partial
  scene flush on fences, IRQ/vblank/swap, XMA and exception handling.
  No title AOT or title media linked, ISO requirement unchanged.
- M11 owned-image metadata unchanged: 126/180 function imports,
  9/12 variables present, 7,143,424-byte image, 7,430,144 backing,
  read-only code pages. No title execution proof. Native VitaSDK
  ELF32 ARM EABI5 hard-float link and VPK archive check passed;
  defined wrapper intersection still 126. M10 PR CI passed.
  Physical Vita/Vita3K execution not verified; no interim VPK provided.


## M12 — reusable shader plans, native tint and portable compiler path

- GpuRing: 32-entry immutable shader cache per stage; identical uploads
  retain identity across A/B/A switches, and externally held snapshots
  survive eviction. XenosDrawBridge: 32-entry LRU shader-pair cache,
  full content equality when identity differs (including unsupported
  plans), unchanged 12 MiB texture budget. Frame data remains immutable.
- Shader specializer now follows exact component provenance through
  masked DP4 temporary writes and MAX aliases into the homogeneous
  position export. New PS texture × constant multiply (direct or
  full-temp alias) uses the fragment constant bank 0x4400 + 4*c.
  Shader cache stores the constant register index, not its contents:
  values are captured per draw. Native GXM shares the plain texture
  vertex program, separately patches the pinned MIT texture_tint_f
  shader for opaque/alpha/additive, binds uTintColor, and releases
  shared resources only once. Host reference multiplies before blend.
  Tint is constrained to finite [0,1]; unsupported ALU/state remains
  fail-closed. Half2/4, UNORM16x2/4, UNORM10/10/10/2 fetch formats
  decode to the existing bounded vertex representation. No full
  shader language interpreter or general native shader translator.
- Independent Pm4Fixture now uploads alternating plain/tinted PS,
  half2 UVs, four masked DP4s into temp r3, then exports r3. It submits
  two draw packets and a native clear per frame using the same texture.
  Linux reference output 960x544; both shader plans and texture stay
  cached over 500 frames and ring wraps.
- Experimental host compiler: pin open-shacccg
  26da8ebc44717147d002c60d4a80cd6604aace7f (MIT); test via
  VITA_OPENSHACCCG=/path/to/checkout bash tools/vita/test-open-shader.sh.
  Builds portable core with -include array workaround for pinned
  missing header. Generates independent SPIR-V matrix+UV vertex and
  two-color multiplication fragment fixtures, parses emitted GXP,
  verifies deterministic byte equality and rejects bad magic.
  Portable backend does not accept float4 clip-space passthrough at
  this pin; richer profiles require optional SPIRV-Cross adapter.
  No generated GXP is linked; hardware/emulator validation is still
  required before trusting this compiler as a runtime dependency.
  Matrix-UV GXP 352 bytes, SHA256
  19b911aa7dd6f2de8a44c02f9fbf420d0d8197fb94a2d29dd9fc93af52b22d73.
  Color-product GXP 240 bytes, SHA256
  f4d1838b6cecb288eb246bd48d4087954118f98bfcbc426fe2c6771a8fdd4ad5.
- Remaining major GPU work: render target mapping/EDRAM resolve,
  partial scene flush on completion events, larger independent
  state/resource stress tests, VFETCH and texture format/state
  coverage, general shader lowering, guest IRQ/vblank/swap lifecycle.
  Native shader acceptance and performance must be proven in Vita3K
  or hardware; Linux reference is not emulator output or Vita FPS.
  No title AOT or title media linked; mandatory original disc workflow
  remains unchanged. No intermediate VPK delivered.

### M12 verification

- Real SDK Linux 209/209 runtime, 180/180 loader/render/storage and
  7/7 overlay checks. Synthetic ASan/UBSan 204/204 runtime, 180/180
  loader/render/storage and 7/7 overlays, with leak detection disabled.
  Also verified repeated A/B/A upload identity, cache eviction with
  held snapshot, exact half subnormal/-0, UNORM16/packed 10/10/10/2,
  rejection of nonfinite fetch and invalid tint, pixel color and motion.
- Host command preparation for 500 warm frames (1,000 translated draw
  calls plus 500 clears) was 1,470 microseconds, excluding GPU,
  rasterization, display and guest workload. No Vita FPS estimate.
- Pinned open-shacccg smoke built from clean checkout and passed both
  compilation runs, fail-closed malformed SPIR-V and GXP parse checks.
- Native VitaSDK ELF32 ARM hard-float EABI5 build, VELF, FSELF and VPK
  archive integrity passed, only generic probe with MIT libvita2d
  license. No physical or Vita3K execution established. M12 leaves
  installer, original media validation and import inventory unchanged.

## M13 — single-sample EDRAM targets, copy mode and actual scene retirement

- `TargetSpec` describes color/depth tile bases, guest pixel pitch and
  explicit viewport extent. Tile span = ceil(pitch/80)*ceil(height/16)
  for 32bpp 1xAA; require ranges disjoint and within 2048 tiles. At
  most four persistent color/depth mappings. Reject cross-target and
  same-target aliasing, wrapping, format reinterpretation, non-RGBA8,
  non-D24S8, nonzero window offsets, HiZ, MSAA or partial scissors.
  Extents currently <=1024x1024 and must be explicit full viewport.
- `EdramBridge` accepts mode 4 draws using the existing verified shader
  subset, with target dimensions propagated into XenosDrawBridge.
  Switches and explicit waits call backend submit; no acknowledgement
  until it returns retired. GpuRing::DrawSink::synchronize() defaults
  to complete() so old asynchronous sinks still block. EVENT_WRITE
  shader completion and WAIT_FOR_IDLE now support actual mid-frame
  flush. Ring reinitialization also refuses accepted unretired work.
- `TargetRenderer` contract has submit(spec,frame,preserve) and
  snapshot(spec). Host ReferenceTargetRenderer retains pixels and
  depth across scene breaks. GXM native stores and loads the depth
  attachment, uses two GPU color surfaces per target and explicitly
  restores the prior one with a textured quad if necessary; no
  undocumented color load assumption. Initial target color opaque
  black / depth one is a probe convention, not actual reset semantics.
  Full opaque target overwrite proved from clip-space corner coverage
  and shared diagonal skips the restore and reuses the same buffer.
  Native final presentation samples the GPU color directly, no final
  image CPU round trip. Synchronous GXM finish is required for now.
- Mode 6 rectangle-list auto-index (0,1,2) copy path reads three
  independent float2 vertices from VF0, delimits the rectangle, applies
  D3D half-pixel correction, restricts to integral 8-aligned coordinates
  inside full-target screen/window scissors. RT0 sample0, raw or
  identity-convert RGBA8, tiled destination, dword endian modes 0..3,
  optional R/B swap; no shifted base/depth/MSAA/other packing. Full
  resolve may clear both color and depth afterward, restrict D24 to
  1.0 and stencil zero and require replicated color-clear registers.
  Partial or separate depth/color clears refused. Resolve destination
  range validated writable and contiguous before submitting, excludes
  ring, indirect buffers and read pointer writeback. Nonmatching state
  stops at draw packet, backend exceptions fail rather than pretend
  completion. Preserve all destination bytes outside copied rectangle.
- Four-pixel RGBA8 microtile segments are contiguous. Resolve now
  calculates address once per 16 bytes, swaps dwords, copies whole
  segment. Direct RGBA8 decode writes to final uint32_t image, eliminates
  intermediate linear byte buffer and extra decoder copy; tests cover
  odd widths, macro boundaries, all four endian modes and linear/tiled.
  BC1/2/3, RGB565, swizzle behavior retained. No SIMD hand assembly
  required. CPU readback and retiling remain necessary for this explicit
  guest-visible resolve; native GPU-to-GPU aliasing and deferred memory
  visibility are the next optimization.
- Native Triangle probe uses EdramFixture: independent 128x96 offscreen
  textured planes, actual WAIT_FOR_IDLE and shader event, second
  depth-tested plane, resolve to guest tiled texture, full clear, then a
  960x544 composition target and direct GXM display. Both shader plans
  reused, 4 retired scenes/frame. Host test proves exact pixel-for-pixel
  composition, depth across scene retire (near geometry wins), clear
  after resolve, repeated ring wraps, partial rectangle raw copy and R/B
  swap, sentinel preservation, rejection of command ring destination.
  Host output `host-import-screen.ppm.edram-target.ppm` (128x96) and
  `host-import-screen.ppm.edram-composite.ppm` (960x544).
  These are independent CPU rasterizer results, not emulator captures.
- Relevant sources: pinned ReXGlue `registers.h`, `xenos.h` and
  `register_table.inc`, Xenia GPU draw_util.cc/GetResolveInfo (public
  rectangle geometry, half-pixel, EDRAM/resolve register meanings),
  VitaSDK gxm.h, libvita2d render target creation. Independent protocol
  implementation; no title-derived shader, game code, media or AOT.

### M13 verification

- Real SDK Linux 209/209 runtime, 205/205 loader/render/storage checks,
  7/7 Python overlay checks. Synthetic ASan/UBSan 204/204 runtime and
  205/205 loader/render/storage, 7/7 overlays with leak detection
  disabled. No regression in previous M12 test suite.
- CPU-only benchmark `VITA_FETCH_BASELINE=8c666f8 bash
  tools/vita/bench-fetch.sh`: 64 960x544 tiled RGBA8 mode2 decodes per
  run, 3 repeated runs, identical 274359863712 checksum. Median
  7.091 ms baseline and 1.328 ms current (~5.3x) in the reproducible
  script; another run under variable concurrent load was ~6.8x.
  Excludes resolve write, guest work, rasterization, actual GPU,
  display/vblank and Vita hardware. No 60 FPS measurement.
- Next GPU blockers: overlapping/retargeted EDRAM mappings, resolution
  and viewport/scissor changes, copy conversion/clear variants,
  GPU-resident resolve aliases with safe deferred guest RAM writeback,
  wider shader/texture/state coverage, guest GPU IRQ/swap/vblank.
  No title execution proof; mandatory disc installer unchanged.
- Final cross-compile: VitaSDK ARMv7 hard-float EABI5 ELF and synthetic probe VPK archive verified; the latter is kept as an internal build check, not an in-game playable package.


## M14 — immutable native resolve reuse and actual Triangle dispatch

- Continue PR #1 / `vita/armv7-runtime` from M13 `ed64e3a`.
  This is a generic compatibility path using independent synthetic PM4
  streams only, not title execution.
- Full, exact-size tiled RGBA8 resolve with identity channels (any
  supported word endian mode) calls TargetRenderer::capture before
  clear. The capture is an immutable shared CPU Texture. Guest RAM is
  still written synchronously and exactly as M13. XenosDrawBridge caches
  that image keyed by complete fetch descriptor + exact backing bytes;
  subsequent sampling skips untile/decode. Ordinary multi-version
  texture caching is retained; replacing resolve captures releases old
  cache references, while recorded draws retain their snapshots.
- The GXM renderer associates the captured CPU image identity (weak
  reference) with the actual shared native color Block and descriptor.
  prepare_textures prefers these descriptors over creating/uploading a
  texture. Association cache is bounded at 8 MiB and 64 entries; expired
  entries are pruned, capacity evictions transparently fall back to CPU
  image upload. No native ownership escapes the GXM context.
- Render targets retain two color slots and lazily allocate a third
  when needed. choose_color_slot selects reusable current for full
  overwrite, distinct reusable for restore, then vacant; all pinned
  slots use copy-on-write. Native alias storage is never overwritten
  while reachable. Scene submission stays synchronous.
- Exact guest RAM comparison, including padding, deliberately keeps
  CPU visibility correct for raw span access and alternate A/C/E views.
  No claim of fully GPU-only resolve; CPU readback/retiling and memcmp
  are still required. Partial/RB-swapped copies retain fallback.
- Corrected vita_main Triangle selection: the normal initialized GXM
  path now uses EdramFixture rather than the older Pm4Fixture. Fallback
  setup path uses the same function with a fresh backend. Existing
  backend is reused across menu and test. On Circle, probe.log includes
  frames, submits, resolves, cache_hits, native_samples (expected 4
  submits, 1 resolve, 1 cache hit, 1 native sample per fixture frame).
- Native probe M13 VPK supplied for user testing but does not include
  title AOT and will not enter gameplay. M14 replaces the menu dispatch
  with the actual multipass native test. ISO importer and gate unchanged.
- Expanded tests assert slot selection including all-pinned fallback,
  pointer identity reaching the target renderer, 10 consecutive full
  captures followed by unchanged reuse, actual write through C physical
  alias triggering new decode, subsequent cache reuse and partial-copy
  fallback. M13 composition should remain byte-for-byte identical.
- Linux real-SDK host: 209/209 runtime, 215/215 loader/graphics
  and 7/7 overlay tests. The 128x96 source and 960x544 composition
  PPM files exactly match the M13 real-SDK reference.
- ARMv7 native build: ELF32 ARM EABI5 hard-float and VPK ZIP integrity
  verified; ELF contains the M14 slot selector and actual multipass
  scene dispatch. No Vita3K or physical Vita execution performed here.
- AddressSanitizer/UndefinedBehaviorSanitizer (leak detection disabled):
  204/204 runtime, 215/215 loader/graphics, 7/7 overlays; reference
  identical to real-SDK run. Second clean ARM build produced identical
  eboot.bin (SHA-256 a476ad3a1312da1d9e62550aca63f050bb9dd3864eeee791d86fba640765ab9f).

## M15 — viewport/scissor and opt-in local entry launch

- Generic runtime changes: signed 15-bit window offsets and per-draw viewport
  with explicit depth range; half-open screen/window scissor intersection;
  fixed EDRAM extent separate from window scissor. Native GXM executes
  bounded homogeneous geometry clipping for precise pixel scissors instead
  of depending on tile-aligned region clipping. The CPU reference preserves
  original arithmetic for a default viewport. Triangle exercises the new
  path on the existing multipass fixture.
- Optional local AOT build: previously generated local translation units
  are compiled against the current ARMv7 overlay. Build script accepts
  `VITA_LOCAL_AOT_OBJECT_DIR` and `VITA_BUILD_JOBS`. The default public
  probe does not link any title AOT. Missing imported functions generate
  explicit faulting wrappers. The loader validates the linked image extent
  and mapping table, prepares the original mapped XEX and guest kernel,
  attaches GXM/EDRAM and mounts validated extracted media. Square attempts
  the entrypoint only after the original ISO import receipt and exact
  XEX hash have been checked. Unimplemented variable imports are guarded
  by unmapped addresses; normal strict binding remains unchanged. Added
  guest timestamp and virtual guest GPU clock exports.
- This is an entry-attempt milestone, not proof of in-game rendering;
  graphics initialization, presentation, unsupported shader paths and
  remaining kernel imports still require implementation and emulator tests.
  Never commit or publish local game-derived AOT, objects, executables,
  or media. Only generic runtime source and tests belong in the repository.
- Local builds: all 45 AOT translation units ARMv7 compiled (9,253,290
  bytes of text across the unlinked object set); 11,806 unique in-image
  function mappings; 54 unresolved imported functions linked as explicit
  failure traps. Vita newlib lacks C23 roundevenf; added exact IEEE-754
  binary32 round-to-nearest-even support independent of rounding mode.
  Native ELF32 ARM EABI5 hard-float link and VPK archive verified.
- Linux real-SDK host: 209/209 runtime, 224/224 loader/graphics, 7/7
  overlay tests and 124,584 independent math comparisons passed.
  The viewport/scissor reference image is 960x544; actual game execution
  and Vita GXM hardware/emulator behavior are not yet verified.

## M16 — eliminate pre-menu stall; ordered frontbuffer swap and interrupts

- User's M15 Vita3K report: last line `GXM SETUP PRESENTED`, black
  screen at about 1 FPS. No evidence that the AOT entry ran. Removed
  eager GXM setup, native self-tests and XEX image mapping from startup.
  Direct framebuffer always owns the menu; Triangle creates a scoped
  GXM context and displays the actual swap fixture, Select runs optional
  tests, Cross still imports verified ISO media. GXM teardown restores
  the menu framebuffer. Startup log uses line buffering.
- General GPU transport implements ReXGlue/Xenia's `XE_SWAP` (0x64) and
  `PM4_INTERRUPT` (0x54). `VdSwap` receives the BE PPC64 parameter slots
  at SP+0x54 and SP+0x5c and emits exact 64-dword commands with translated
  frontbuffer fetch base; no software-generated game frame replacement.
  Invalid descriptors do not emit commands. Incomplete retirement and
  unsupported scanout do not acknowledge or increment frame count.
- EDRAM bridge decodes actual requested physical frontbuffer, not just
  the current target. Native presents an immutable shared texture through
  the existing GXM alias cache, including exact-byte validation against
  guest writes via A/C/E aliases. Triangle resolves the final 960x544
  composition to real tiled guest bytes, then submits swap; original
  small offscreen pass and scissor path remain in use. Presentation
  currently supports RGBA8 level zero only, linear or tiled, all existing
  endian modes and swizzles. Capture still needs CPU readback/retiling.
- Added fixed virtual display info, gamma, engine init/shutdown,
  ASIC profile, system command buffer tokens, identity scaler,
  fixed RGB display mode, graphics interrupt callback and swap ABI.
  PPC kernel argument capacity extends to 11 (ninth through eleventh
  arguments at right-justified low words with stride eight).
  GPU callbacks run on a dedicated serialized guest worker with IRQL2;
  source 0 = virtual vblank paced at 60 Hz, source 1 = queued PM4 IRQ
  per set CPU-mask bit after draw synchronization. IRQ queue capped at
  64, no native GPU interrupt emulation, no six-core affinity emulation.
  No exact hardware timing or general scaler claim.
- User wants to continue without another AOT package at this early
  stage. Default native probe links no game code. Preserve private local
  AOT and ISO gate unchanged. Host test script builds shared runtime
  objects once and accepts VITA_TEST_JOBS for parallel compilation.
- Primary ABI reference: pinned ReXGlue xboxkrnl_video.cpp and
  graphics command_processor.cpp/graphics_system.cpp; VitaSDK GXM
  display queue and framebuffer samples.
- Final Linux host tests: runtime 209/209, loader/graphics 245/245,
  overlay 7/7, 124,584 math cases. New independent VdSwap ABI test
  checks guest stack argument extraction, virtual address translation,
  exact packet encoding, presentation and writeback, source pixel
  equality, changed C alias bytes, rejected dimension mismatch, and
  real IRQ worker and virtual vblank callback context. Four consecutive
  544p final resolves/swaps match the host composition bit-for-bit
  and reuse both captured surfaces. Blocking/failing swap does not
  advance the command cursor. Native final ELF32 ARM EABI5 hard-float
  and VPK archive verified; no title mapping symbols linked. Native
  Vita3K/hardware execution not available in the build environment.

## M17 — expanded vertex lowerer, packed textures, independent clears, lazy native scanout

- Shader specialization still uses pinned native GXM color/texture/tint pipelines. The vertex decoder now builds a bounded live DAG (fetch, constant, ADD/MUL/MAD), handles component-relative ALU swizzles, direct constant fragment color and swizzled uniform tint; unused interpolator exports are not materialized. Only live attribute fetch streams and constants are resolved, scratch is allocated once per draw, each unique index is evaluated once. Homogeneous position stays in GXM; DP4 source permutations are reconstructed into the uniform matrix. No per-pixel shader emulation. Arbitrary branches, scalar side effects, complex lighting/texture combinations and non-matrix position math remain unsupported; color and texture formats use the existing normalized RGBA8 native path. Unsupported inputs fail closed. Follow-up: inspect actual guest's first rejected shader/state once it executes rather than claiming compatibility from fixtures.
- Additional Xenos sampled formats: R8/R8_A, RG8, R5G5B5A1, RGBA4, R10G10B10A2. Last-channel replication follows pinned ReXGlue Vulkan/D3D12 format tables. Expand packed channels into RGBA8, use the existing original-address GPU endian lane permutation for all linear/tiled units including 1 byte; native mirror address mode plus mirrored CPU oracle. These are base-level, unsigned normalized only (10-bit converted to 8-bit).
- Full-target independent EDRAM color/depth clear bits now work, including nondefault normalized D24 clear values when stencil is zero. Color-only keeps prior depth; depth-only reloads previous color into a different unpinned native surface with depth force-load disabled. Combined default clear keeps prior one-scene fast path. Partial clears, stencil and other formats remain unsupported.
- Lazy GXM construction: AOT image and entry setup no longer initialize native graphics until the first submitted scene or scanout. Since scene retirement is already synchronous, direct display framebuffer handoff waits vblank rather than queueing and immediately draining a display callback. This is intended specifically to avoid the emulator's previous GXM setup/queue stall, not a verified Vita3K fix. Existing CPU menu and exact original ISO receipt/XEX validation remain.
- Native private package was rebuilt from all 45 supplied local AOT objects; ELF32 ARM EABI5 hard-float, PPCFuncMappings/PPCImageConfig/run_local_aot present, VPK CRC verified. 45 unresolved import traps remain, including several Vd services. Artifact and generated title code remain local/private: do not add to Git. Public-source build does not link them by default. No ISO or Vita3K/hardware execution available here, so actual title boot is not established.
- Host runtime 209/209; loader & graphics 257/257; overlay 7/7; ARMv7 math 124,584 cases. New end-to-end PM4 fixture tests swizzled DP4 matrix equivalence, swizzled MAD UV values, swizzled fragment tint; tests all five packed formats across linear/tiled + four endian modes, validates independent clear preservation in reference backend. Host 960x544 shader reference image is synthetic, not title/emulator output.
- Private test VPK uses TITLE_ID VRTP00001 (same install location as earlier). Copy original ISO to ux0:data/vita-recomp-probe/disc.iso, import with Cross once if not already installed, then Square launches AOT. If stuck or stopped, probe.log last meaningful line and error identify the next real blocker.

## M18 — verified guest startup to first media access

This is a real startup pass, rather than another synthetic GPU snapshot. Preserve the
original ISO requirement and exact XEX receipt/hash validation. The private ARM
AOT object set and the supplied executable remain local; do not track generated
code, game data, private build artifacts, or the private preflight harness.

- Reproduced the early firmware-return path from actual guest CRT heap creation.
  The guest uses MEM_HEAP | MEM_LARGE_PAGES with reserve and commit in separate
  requests (0x60002000 / 0x60001000). The kernel now distinguishes 4-KiB and
  64-KiB virtual arenas, rounds fixed addresses by their page size, and
  keeps reserved pages separate from committed backing. Query / protect /
  release / decommit use the owning arena. MEM_NOZERO permits zeroed fresh
  backing. Firmware return is explicitly nonreturning and reports its routine.
- Bind the public KeCertMonitorData variable to the local null monitor slot
  consistent with the pinned runtime. Fix Vita printf size-field rendering.
  Retain a bounded 32-import history and PM4 failing-packet preview rather
  than repeatedly writing disk logs on every imported function.
- Implement title-termination callback registration (retention/removal, no
  callback invocation on shutdown yet), system command-buffer GPU identifier,
  graphics notification state, virtual clock/HSIO policy, bounded ME_INIT
  verification/transport, and native fixed-display override semantics.
  EdRAM retraining produces no commands on the virtual GPU. The display
  persistence path remains conditional on actual presentation.
- Handle real D3D startup's CP_PROG_COUNTER, virtual shadow clock-control
  registers with RMW, INVALIDATE_STATE synchronization, and vblank/viewport
  register reads. Vblank status is latched during the serialized 60 Hz guest
  interrupt, not a permanently asserted bit.
- Avoid useless masked warm-up rasterization only when color/depth/stencil
  and visibility-query writes are disabled and straight-line shader
  control flow proves neither shader exports guest memory. Visible draws
  are not skipped. Unknown/malformed PM4 and unsupported shader side
  effects still stop rather than falsely complete.
- Record valid six-logical-CPU guest affinity as scheduler metadata (no
  physical-core affinity claims on Vita). Add the offline WSA startup/
  cleanup contract and minimal XLIVEBASE local service initialization;
  no online account, authentication, sockets or remote access are provided.
- Seed host floating-point exception policy when binding every newly
  created context, including guest worker threads and interrupt callbacks.
  The host AOT originally trapped executing a VMX floating-point operation
  because a freshly zeroed x86 MXCSR shadow could unmask exceptions.
- Local AOT builds explicitly reserve a 192 MiB Vita newlib heap for the
  160 MiB guest backing budget and runtime metadata, with GXM allocations
  using separate memblocks. Probe-only builds retain SDK defaults.

**Actual private preflight:** all 45 generated translation units were compiled
for x86-64 and called through the real kernel/runtime and independent reference
renderer. The supplied, hash-verified XEX initialized the CRT, D3D engines,
GPU ring and readback, startup PM4, GPU worker/interrupts, background threads,
network ABI and local XAM service, then reached its first NtOpenFile. This is
the intentional host stop before accessing any absent original game assets.
The final guest backing was approximately 96 MiB. This is not proof of
native Vita execution, first rendered frame, gameplay, or performance.
No disc or proprietary assets were included in the host tests or repository.

**Next emulator round:** install the new private VPK over VRTP00001.
Retain the existing verified install and original disc at
`ux0:data/vita-recomp-probe/disc.iso`. Press Square to launch. Capture the
tail of `ux0:data/vita-recomp-probe/probe.log` if it stops; the import trace
and failing packet operands will help target the next media/render path.
Native scanout remains 960x544; there is no measured frame rate yet.

## M19 — XMA device runtime, 2026-11-30

**Observed on Vita3K M18:** the original ISO had already passed US XEX
verification and data import. AOT entered at 0x8221ddb0 with 11,806 mappings
and several scheduler workers, including the XAudio worker. Its final import
was RtlEnterCriticalSection at LR 0x822936B0, followed by a guest MMIO fault
at 0x7FEA1804. The pinned ReXGlue audio code identifies this as the XMA
global lock/control register, not an unmapped guest allocation or GPU
shader failure. The guest issues raw BE 0x02000000 / 0x03000000 around
its context sweep.

**Implemented:** `XmaDevice` provides a lazy, physical-backed 320×64-byte
context pool (no 320 decoder allocations at initialization), global lock,
deferred kicks, per-slot disable/clear, index registers, endian conversion,
and validated allocation/release/MmMapIoSpace physical aliases.
`KernelAbi` multiplexes GPU and XMA on the existing GuestMemory callback
layout, preserving compatibility with the existing ARMv7 AOT objects.
The previously exclusive GPU MMIO install is no longer used by KernelAbi.
GPU initialization and shutdown do not disable XMA.

**Actual decoding path:** ReXGlue's pinned FFmpeg submodule
0604b464c7cb4ebc94940cf1f324a3b26b87717c, xmaframes only, LGPL 2.1 or later.
Built separately for x86-64 and Cortex-A9 hard-float ARMv7. A small scalar
C ABI isolates FFmpeg's 32-bit-enum requirement from the VitaSDK short-enum
ABI. The optional decoder validates physical DMA, builds bounded frames
across at most two packets, converts planar float to big-endian PCM,
maintains 192-sample decoder-delay alignment and a bounded output ring.
No fake decoded silence and no guest-side success bypass. Actual game
compressed streams, loop/subframe scheduling, cross-buffer starvation
and final-frame drain remain unverified. Non-looping mono/stereo is the
implemented scope. Other XMA MMIO registers remain unsupported.

**Verification:** host runtime 243/243, loader/graphics 259/259, overlay
7/7, ARMv7 math 124,584 cases. Synthetic fixtures exercise the exact
lock/unlock bytes, alias coherency, release/reuse, cancellation,
independent GPU teardown and malformed compressed input error reporting.
The private host AOT preflight again loaded the supplied verified XEX
(11,806 mappings) and reached first required media access after D3D
initialization, with 100,913,152 bytes guest backing. No original ISO is
available in this Linux workspace, so this is not a proof of progress
through the emulator-only crash or native gameplay.

**Next emulator test:** install the new M19 private local-AOT VPK over
VRTP00001. Keep the imported data and original ISO at
`ux0:data/vita-recomp-probe/disc.iso`; launch with Square. Capture the
last screen and `ux0:data/vita-recomp-probe/probe.log`. The objective is
moving beyond the exact XMA lock fault into subsequent startup/media
and graphical commands. All ISO verification stays intact. No new
rendering claims or performance measurements this pass.

M19 native link/package passed: ELF32 ARM, 45 local AOT objects,
28 remaining fail-closed kernel imports. Verified XMA imports and actual
`ff_xmaframes_decoder` in the linked ELF. VPK CRC passed; 5,213,720 bytes.
SHA-256: `20697e3f3e83968e4d71a32bdca23b2a8bd4c3a75faa18a3f3b00efbbd728cbd`.
Only generic source and build scripts belong in Git.

## M20 — whole-program scheduling and batch ABI audit, 2026-11-30

**M19 emulator feedback:** media verified, AOT entry succeeded, no new fault
and screen remained LAUNCHING LOCAL AOT at a reported 1 FPS. The log had
only the entry line; there was no evidence of a presented game frame.
A static compiler gap was found: only generated function entries had
cooperative checkpoints, so a single-function backward-branch polling
loop could indefinitely starve audio/video/other CPU workers. The
compiler-level fix applies to all such branches, not just an observed
function.

**New pipeline:** `tools/vita/instrument_codegen.py` processes the local
memory-overlay output, rejects unresolved local goto targets, replaces
entry prologues with address-tagged checkpoints and instruments every
backward-target label. 11,626 function bodies and entry sites, 66,714
goto edges, 8,996 backward edges, 7,702 unique loop sites, 32 explicit
MMIO instruction sites. All 45 ARMv7 AOT translation units recompiled.
Checkpoint quantum remains 256; marked sites throttle guest handoffs
to 500 us. While a guest critical region prevents a CPU switch, pending
GPU hardware commands can still retire (no guest interrupt callback
executed under the lock). Existing zero-site prologue ABI remains
supported.

**Batch import prioritization:** `audit_aot_coverage.py` combines actual
compiled undefined symbols, kernel/xam exports and static call counts.
`audit_aot_graph.py` constructs direct-call reachability from entry
0x8221ddb0. There are 180 linked imports: 163 have runtime declarations,
17 retain explicit traps (previously 28). Direct static reachability
covers 1,936 of 11,626 functions and includes 539 indirect call sites.
Only RtlRaiseException (2 direct reachable callers) and
XamShowMessageBoxUIEx (1) of the remaining unresolved imports have a
direct path in that graph. This is a prioritization heuristic, not a
complete proof: indirect sites, callback addresses, conditional paths,
data-dependent GPU streams and actual media reads still require runtime
execution. Remaining trap categories: 9 driver/filesystem, 4 exception
handling, 3 crypto/key service, 1 XAM UI. No key/signature success
fabrication.

**New services:** ObCreateSymbolicLink/ObDeleteSymbolicLink scoped to
already mounted canonical paths (CdRom0 resolves only to the verified
read-only game mount); ObIsTitleObject actual known object membership;
KeLockL2/KeUnlockL2 balanced virtual-cache ownership; XeCryptSha actual
streaming hash; XMsgStartIORequest reuses local XAM dispatch plus
overlapped event/APC completion; XamShowDeviceSelectorUI verifies
capacity in actual local save storage; XamShowSigninUI closes headless
UI preserving signed-out state and reports cancellation if no profile;
XamUserCreateAchievementEnumerator reports offline/no-data status rather
than fabricated achievements; XamLoaderTerminateTitle unwinds to
local launcher. No native OS account sign-in or full exception unwind.

**Hang visibility:** local AOT watchdog samples only atomic progress
values from the guest execution token, logging every ~2s:
sequence, stalled seconds, phase, guest task, last sampled guest PC,
last import/LR and count, last MMIO address, GPU ring cursors, frames,
scheduler yields. No forced termination or dummy rendering. Phase
1 guest, 2 import, 3 scheduler/GPU pump, 4 MMIO. It reports last sampled
phase rather than definitive blocked-thread attribution.

**Tests:** 255/255 runtime; 265/265 loader/graphics; 11/11 codegen/audit;
124,584 arithmetic cases from the full M20 host suite. Includes actual
polling loop without further function calls, GPU WAIT progress under
a guest global lock, namespace alias traversal rejection, actual SHA-1
vectors, offline XAM status. Native ELF32 ARM, all 45 recompiled AOT
objects, 17 unresolved traps; VPK CRC verified. No original ISO locally,
no Vita3K result yet. No additional native graphics feature claims.

**Private M20 VPK:** 5,343,217 bytes, SHA-256
`55697ab2a76a388f794ba316256979463b6666fb488f05b4929b6384a1d45791`.
Install over VRTP00001. Preserve existing verified import and disc at
`ux0:data/vita-recomp-probe/disc.iso`. Launch Square; if no visible
progress after 10–15s, copy recent AOT HEARTBEAT lines and any final
AOT STOPPED message from `ux0:data/vita-recomp-probe/probe.log`.
The next pass should prioritize the actual blocked phase/PC over
remaining unreachable-by-direct-graph APIs.

## M21 — startup drive namespace, VM reclamation and native scheduler

User's M20 Vita3K trace: verified disc and entry; 1,162,717 checkpoints,
513,823 import calls, 19,089 yields, GPU ring 25/25, zero presented
frames. Main guest repeatedly sampled at NtAllocateVirtualMemory return
site 0x82220c8c, then progress stopped following a sampled
KeDelayExecutionThread. This is a startup failure, not a game FPS result.

**Concrete blocker found:** the real private Linux AOT preflight stops on
the first media-dependent request, an NtOpenFile for `D:\us\`, with
access 0x00100001/options 3. The mounted tree was only exposed as game:,
while the original ReXGlue runtime and the upstream game frontend expose
both game: and d:. M21 registers D: on mounting the verified game tree.
It supports file open relative to existing catalog-directory handles,
with traversal, absolute names, alternate drives, writes, and unregistered
files still rejected. Regression fixture exactly reproduces those
directory access/options and reads an actual registered synthetic file.

**Memory:** large-page CRT flag combinations 0x60001000/0x60801000 are
valid. Correct fixed commit into free VM, independent base/size rounding,
and non-devkit debug hint handling according to pinned ReXGlue reference.
Recommit applies protection without re-zeroing committed bytes; preflight
missing-page budget and roll back on failure. VM runs divided into at
most 64 KiB backing chunks so a large-page decommit releases actual RAM.
All validation-only ABI callers switched from contiguous raw pointers to
checked scatter-page validation; actual physical/device pointers and
aligned codegen raw spans retain the original contiguous contract.
Aligned allocation removes manual over-allocation; for >=1 MiB native
Vita user-RAM blocks may be used when reported headroom permits.
Bounded adaptive guest budget 160–224 MiB, 32 MiB free-native reserve;
no claim that hardware can always provide the upper bound.

**Scheduler:** targeted counted native semaphores with finite wait
fallback on Vita, not a native broadcast per switch. All-blocked timed
waits re-poll deadlines/services after <=2 ms native sleep. Real guest
token semantics unchanged; host timed waits tested. VM heartbeat adds
last allocation args/status, total/failure counts, backing/peak/metadata
and idle scheduler counts. These fields are sampled, not a consistent
per-thread trace. Preserve import trace on fault.

**Validation:** host runtime 267/267, final loader/graphics 274/274,
codegen/audit 11/11, 124,584 arithmetic cases. Real private Linux AOT
preflight (previous host object set, latest VM/scheduler runtime) reached
first media request with 100,913,152 bytes actual committed; 4 VM calls,
0 failed, final request 0x00800030 bytes with flags 0x60801000. No
original ISO in local environment so actual media-dependent title boot
and the Vita-specific semaphore path await user Vita3K test. No rendered
gameplay or 60 FPS claim. All 45 M20 ARMv7 objects remain linked, with
unchanged generated memory-page/Execution layout and no direct Block
destructor symbols; source-only generic runtime changes belong in PR,
private AOT stays out of repository.

**Private M21 VPK:** 5,348,093 bytes, SHA-256
`90afe89f3452ccddd2d2503fdbb0f4034fd74527844d444b0ff56bb2864a8643`. ARM ELF32/VPK ZIP CRC verified; install over VRTP00001,
keep verified installed media unchanged, launch as before.

## M22 — bulk native-backed virtual memory

M21 user log definitively identifies the startup blockage: 27,390
NtAllocateVirtualMemory failures (STATUS_NO_MEMORY, c0000017), flags
60801000, LR 82220c8c. Backing stayed 104,337,408 bytes (~99.5 MiB),
GPU ring 25/25, zero frames. The request size decreases precisely
1024 bytes per failure. Reconstructing the first request from the
counter and 07c6bc30 sample yields approximately 09600430 (~150 MiB).
M21's 224 MiB guest cap cannot fit the initial ~249.56 MiB total.
After it enters the budget, every 64 KiB backing slice still uses
newlib memalign because the native threshold was 1 MiB, causing
expensive repeated allocation/rollback under heap pressure.

M22 keeps Page and GuestMemory/Execution object layouts unchanged.
VirtualArena commits contiguous runs via GuestMemory::commit_chunked,
which carves logical 64 KiB blocks from up to 8 MiB backing segments.
RAII backing ownership and slot occupancy track aliases, slot reuse and
actual retained storage. Real native memblocks are preferred for
segments >=256 KiB; smaller native attempts before heap fallback.
All pending storage acquired transactionally before zeroing/publishing
pages. A fully free segment releases native/heap backing; partial
decommit yields reusable capacity rather than pretending the entire
segment has been freed. Committed/live and retained bytes distinguished.
Physical/GPU buffers still require a single contiguous backing block.

Newlib heap 80 MiB rather than 192; measured native free and runtime
headroom govern adaptive guest ceiling 160–288 MiB (256 MiB minimum
ceiling when >=192 MiB native RAM reported available). When reported
free is unavailable, 256 MiB default. Allocations remain real and
fail-closed. 24 MiB native reserve; no assumption the hardware can
provide the maximum. A repeated backing failure at identical rounded
size/flags/protection and unchanged guest backing/mapping counts can
be reused for 200 ms only. No guest code patched to fake a success.
New VM telemetry distinguishes cap, address-space, backing and cached
failure, plus actual native/retained/reusable bytes and segment counts.

Validation: host 281/281 runtime, 274/274 loader/graphics, 11/11 tooling,
124,584 arithmetic cases; synthetic exact-size CRT replay succeeded
first attempt in 84 ms on Linux, 157,351,936 bytes returned, 23 backing
segments including bootstrap. Native API branch shim (280 MiB finite
capacity, heap disabled) passed all 14 checks: 150 MiB fulfilled with
20 total native segments including prior backing, partial reuse,
fragmentation reducing to 4 MiB native blocks, true OOM rollback and
recovery. ASan/UBSan shim passed with leak scanner disabled because
LSan is unavailable under sandbox; shim itself checks all memblocks
released. 45 existing ARMv7 AOT objects linked, verified ELF/VPK.
No original ISO supplied locally; hardware/real Vita3K still untested.
No change to original-disc verification, assets, or graphics path.

**Private M22 VPK:** 5,352,928 bytes, SHA-256
`96627d453ebe80f38bb7b7e5a3239df727c04565ba103a10ebe274f4bbd3ce1b`. Install over VRTP00001.

## M23 — next observed GPU blocker and CDRAM policy

M22 owner log shows no allocation failures in the heartbeat (4 VM calls,
87,011,328 bytes committed, 86,491,136 native). Free user RAM at launch
298,844,160 bytes; guest budget 301,989,888 bytes. Startup continues past
the previous heap stall into a new unsupported PM4 packet after
XNotifyGetNext on the main guest thread.
Exact failing words:
`c0006000 ffffffff c0006200 ffffffff c0006100 00000000 c0006300 00000000 00022080`.
The first eight words are Xenos split bin mask/select writes and the
final header begins a type-0 register packet (three consecutive writes).
Reference: pinned ReXGlue command_processor.cpp / xenos.h. All six
bin opcodes 0x50/51/60/61/62/63 now supported, combined words high then
low; partial writes preserve other half. Type-3 predicate checks the
64-bit intersection; false suppresses full packet side effects,
including nested streams. Predicated XE_SWAP follows reference skip.
Both masks start at 0x00000000ffffffff. Zero context update (0x5e)
and address-free EVENT_WRITE (0x46; events 0,1,5,6,9,15,22)
synchronize ordered backend work before acknowledgment. No synthetic
occlusion or screen-extent responses. Remaining unsupported reference
commands: 0x23 visibility, 0x5a extent, 0x5b depth sample events;
0x58 only supports explicit shader-done data, not counter mode.
These need actual query/counter contracts rather than stub successes.

Regression fixture includes exact initial headers, bit-63 predicate,
combined register order, nested command stream, budget continuation,
predicated swap, bounds and pending cache flush retirement. Large GXM
color/depth/stencil allocations prefer CDRAM where free size permits
256 KiB rounding plus 8 MiB reserve, fallback to uncached user RAM on
allocation failure. Existing display buffers remain CDRAM, no change
to texture upload budgets or to AOT context/memory layouts. Initial
log also records native free CDRAM. VitaSDK native GXM APIs compiled;
real Vita3K/hardware not yet verified. 544p native output and 60 Hz
remain targets, not measured throughput; full shader specialization,
CPU resolve/retile cost, guest scheduling and native GPU retirement
still merit optimization after first real frame. Source-only PR; keep
the 45 existing private ARMv7 AOT objects out of Git. Original ISO
verification and media install unchanged.

Validation: Linux runtime 281/281, loader/graphics 287/287, tooling
11/11, ARMv7 math 124,584 cases plus nondefault rounding, native
backing shim all checks. Full native Cortex-A9 hard-float build
completed with 45 local AOT objects, 17 fail-closed unresolved
runtime import traps (unchanged coverage), ELF32 ARM and ZIP CRC
verified. No actual game ISO available here; test on Vita3K is
required to confirm the next boot stage.

**Private M23 VPK:** 5,361,498 bytes, SHA-256
`4f21a3c12df6737dd3d0931003fb66f047dc4a3104aa7f6338d8f062d4262e20`.
Install over VRTP00001 preserving the verified installed media.

## M24 — draw/resolve contract audit

M23 owner's latest log passes the initial memory allocation stage
with 298,844,160 free native user RAM and 114,294,784 free CDRAM;
4 VM calls, 0 failures, about 87 MB guest backing at heartbeat.
Next blocker: `c0003601 00030088 00022080 00000000 00000000 01e00280 80000000 80000000 80000000`.
Predicated type-3 DRAW_INDX_2 with auto-indexed RECTANGLE_LIST,
three vertices. The words after the draw are not draw register values.
Offline inspection of locally provided user executable found analogous
EDRAM convert and null-copy rectangle templates; this is evidence of
driver patterns, not confirmation of the live state at error. Private
generated data, original executable and AOT objects remain excluded
from Git. No disc check change.

Cross-platform audit (pinned ReXGlue graphics/util/draw.cpp,
graphics/registers.h, graphics/xenos.h, pipeline shader translator;
VitaSDK GXM header, libvita2d):
- Scissor reset of 8192 is not a surface extent. Distinguish screen,
  window and actual target bounds; preserve finite existing RT heights
  when scissor changes. HiZ pitch is not MSAA or color pitch.
- Resolve uses signed rectangle coordinates, offsets/scissors, alignment
  to 8px, tiled destination pitch aligned up, and single-sample selection.
  First-use, non-aliased EDRAM source is modeled as initial opaque black;
  a real full clear creates a persistent target. Null copy accepted
  only for the observed no-destination/no-clear form with correct
  rectangle packet and ordered retirement; no synthetic frame.
- Native blend factors/ops for supported independent RGB and alpha,
  ABGR channel masks and bounded GXM fragment variants (48/pipeline).
  Host oracle checks destination-alpha blend and independent masks.
- Depth-only mode uses vertex-only specialization masked off from
  color; rectangle/quad lowering is constrained to verified geometry
  rules, not a general geometry-shader approximation.
- GPU rejection now carries active register values and bridge reason;
  future logs can distinguish state rejection from unknown PM4.
- Limits remain: MSAA, EDRAM overlap/alias, multiple RTs, depth copy,
  stencil/alpha-test, complex shaders, textures and query semantics.
  See README M24 for compatibility matrix. Android title documentation
  maps D3D functions and notes 1280x720 -> 320x184 -> 160x96 -> 80x48
  render chain. Remaining 1024 individual extent cap must be addressed
  before full guest-resolution intermediates; prefer bounded pixel/
  byte sizes and native RT reuse, then evaluate higher-level D3D
  interception, shader inventory and GPU-local resolve/post-processing.
  This is complementary to PM4 correctness and should reduce repeated
  packet-specific work. 544p output/60 Hz is a target, not measured FPS.

Validation: 281/281 host runtime, 298/298 host loader/graphics, 11/11
tooling, 124,584 ARMv7 math cases and non-default rounding, all native
backing shim checks. Fixtures cover predicated null rectangle, 8192
reset scissor, first use clear and copy, signed partial resolve and
8px alignment, depth-only rectangle, later occluded/near draws and
channel mask, unsupported copy diagnostics. Native ELF32 ARM hard-float
and ZIP checked, 45 unchanged local AOT objects linked with 17
fail-closed unresolved imports. No ISO locally; no claim of game
frames or validated native GXM runtime behavior.

**Private M24 VPK:** 5,368,812 bytes, SHA256
`5809bb15ea09bfa71cdb955ec65dd6094bd5e1ac74ce0efcb8131de7e02a844a`.
Install over VRTP00001 preserving verified original media.

## M25 — observed 4x surface and screen-space rectangle

M24 tester's GPU STATE confirms draw mode 4, not copy:
`2000=05020140 2001=00000000 2002=00000710 200e=00000000 200f=20002000
2080=00000000 2081=00000000 2082=20002000 2104=0000ffff
210f=43a00000 2110=43a00000 2111=c3700000 2112=43700000
2200=00008777 2201=00010001 2202=00000000 2205=00010000
2206=00000300 2208=00000004 2293=00000000 2302=00000004
4800=1fe000cb 4801=10000056 vs=27 ps=9`.
The original exception was unsupported EDRAM MSAA/pitch. The
allocation heartbeat continues to report zero VM failures, backing
87,011,328 and free CDRAM 114,294,784 bytes. No new memory failure
observed. Source fixes, no generated code patches.

Reference contracts: pinned ReXGlue registers.h, xenos.h,
draw.cpp, draw_extent_estimator.cpp, shader interpreter/ucode.h,
and VitaSDK gxm.h. Guest 4x pitch 320 is 8 tiles/sample row,
depth base 1808 leaves 240 tiles, thus max 240 pixel rows.
Native single-sample mode preserves guest tile accounting and uses
one representative pixel for sample resolves. It intentionally trades
MSAA accuracy for Vita VRAM/fill bandwidth. No true per-sample
storage or EDRAM wrapping/alias support. Screen space VTE 0x300
uses actual target dimensions, not stale 640x480 viewport; half-pixel
center and signed window offset accounted for; unit W required.
Stencil compare/ref/read/write masks, update ops including replace,
persistent depth/stencil and nonzero clear gained native GXM mappings
plus CPU reference. No fake draw/present. Vfetch reserved bit28
ignored per upstream descriptor; full/mini fetch, keep swizzle,
float flags, constant export lanes, arithmetic vertex position fallback,
MIN/MAX and proven unused scalar arithmetic supported. Original matrix
fast path retained. Preserve strict rejection for unsupported scalar
results/kill/address/predication/complex shader flow. Some small
failing shader words emitted only in local test rejection log.

2048 axis cap with aligned <=1 Mi-pixel/4 MiB decoded budget, for
720p guest intermediates independently of 544p output. GXM storage
policy and guest allocator unchanged. Next focus: EDRAM alias/rebind
lifetime, true shader coverage, alpha/stencil corner cases, fast
GPU-local resolve/D3D-level path. Actual draw state is proven by
user's log, but actual shader words were not available. Offline scan
did not identify reliable matching shader pair. Regression shaders
and data are original synthetic 27/9-word programs, not title data.

Validation: Linux 281/281 runtime, 307/307 graphics/loader (nine new),
11/11 tooling, 124,584 nearest-even cases plus rounding mode, native
backing shim all checks. Native ARM EABI hard-float build, ZIP tested;
45 existing private AOT objects, 17 fail-closed unresolved import
traps. Real Vita3K/hardware game boot unverified because ISO is not
local. Original ISO verification unchanged; source-only PR, no private
AOT or title data in Git.

**Private M25 VPK:** 5,373,273 bytes, SHA256
`b2858c583e12b929f7030468f5cff53684042fd0c7320af858219ce1ea9510ad`.
Install over VRTP00001 preserving verified media.

## M26 — live clear pair, hardware contract audit and target ownership

User M25 run reaches RB_MODECONTROL=4, rectangle, no VM allocation
failure, but reports shader specialization. Actual 27-dword VS and
9-dword PS logs privately reproduce two decoder defects: shader mini
vfetch is allowed to write r0 after the full vfetch has computed
vertex address; zero-write arithmetic + scalar RETAIN_PREV can be
scheduled without an observable result. The decoder tracks r0.x
liveness and rejects later full fetch if vertex ID overwritten;
no-op only for safe unwritten operations. The public test uses a
different authored shader with the same instruction patterns, rather
than copying the owner's captured pair. Actual pair privately replayed
with synthetic stream values under the owner's draw state.

Cross-platform differences and changes are in vita/README.md M26.
Full conversion coverage for the 15 enumerated vertex formats
(including signed normalized, packed normals, integer 32-bit and
exponent bias) per pinned ReXGlue ucode.h/xenos.h and translators.
Batched PM4 draws retire native scenes on geometry/draw/texture capacity
pressure, retry without guest packet progress until accepted; no
unbounded scene growth. EDRAM mapping lifetime is now tracked with a
2048-bit history, safe full-plane overwrite proof, retirement + discard
of aliased native objects, and immutable resolved textures. Previously
used but unrepresented bytes must not be read as undefined initial black.
For the D3D 4x clear followed by a wider/taller 1x binding, carry a
proven uniform color, depth and stencil (including depth-only uniform
updates) if the physical sample grid and both bases are identical.
Partial/nonuniform writes invalidate that proof; arbitrary transfers
remain fail-closed.

Android ESTADO.md 0041 identifies the XDK clear shader, 0042 documents
the direct 1x workaround; 0045-0047 identify full-size color/depth
restores, 512x512 intermediate targets, and multi-tap post effects.
D3D_MAP.md has confirmed draw, clear, resolve, swap/resource
entrypoints and D3D device register shadow locations. This is valuable
for a planned shader-inventory/native GXM path. Merely mapping every
PM4 opcode cannot translate Xenos programmable shaders or aliasing.
Remaining work: general alias/format/depth resolve transfers, alpha
test, actual complex vertex/pixel shader compilation and multiple
samplers/varyings, GPU-local resolves, scene and resource budget tuning.
Do not disable the original-disc gate or discard meaningful draws.
Target 544p native presentation, not a promise of 60 FPS.

Validation: 281/281 runtime checks, 324/324 public loader/graphics
checks (+17), separate 324/324 private actual-shader replay using
synthetic vertices. Tooling 11/11, ARMv7 124,584 cases plus rounding
mode, native backing shim all checks. Native ELF32 ARM hard-float and
ZIP passed; 45 local AOT objects and 17 unresolved fail-closed imports
unchanged. No game ISO available in this workspace; no in-game
presentation or native runtime speed measured. Source branch contains
only runtime, original fixtures and documentation.

**Private M26 VPK:** 5,378,687 bytes, SHA256
`9efe6ce48f77e0271def58b37f3b2784b946f0fc878fedef6f9dd185a844b685`.
Install over VRTP00001; preserve verified disc data.

## M27 — batch programmable shader compatibility and inventory coverage

User's M26 report moved beyond the initial clear and rejected a
DRAW_INDX with VS 60 dwords and PS 33 dwords, two interpolators,
full/mini packed vertex fetch on slot 95 and predicate-controlled
fragment color arithmetic. Do not add another hardcoded shader
signature. New source: `vita/{include/vita_recomp,src}/xenos_program.*`,
integrated into `xenos_draw`, `render_core`, EDRAM bridge and GXM.
It is a bounded CPU implementation of common Xenos ALU/EXEC/fetch
instruction families and a real programmable reference raster path.
Opt-in AOT mode mirrors native target contents to CPU before first
generic draw, switches game target rendering to the reference
renderer, then presents via native GXM output at 960x544. Native
specialized renderer still works for existing native probe/fixtures.
Do not infer real hardware speed from CPU fallback.

Owner-local decoded PE batch audit `tools/vita/audit-shader-coverage.{cpp,py}`:
108 distinct embedded shader containers, 74/74 PS and 34/34 VS
structural decode, all 34 VS require runtime vertex fetch patching
(no offline execution). Maximum 148 VS and 85 PS scheduled operations;
59 PS sample textures and maximum 4 distinct texture slots. Actual
runtime-constructed shaders may be absent from those containers.
Private captured pair passed analytic predicate arithmetic, full/mini
fetch and the exact reported state in a PM4 replay with synthetic
vertex backing (640x480 EDRAM retired). No raw shader assets from
the binary or owner-local logs are committed. Do not interpret
these coverage results as validation of every runtime shader,
descriptor, blend, or EDRAM transition.

Detailed cross-platform contract and outstanding native compiler
work are in vita/README.md M27. In particular CPU per-pixel execution
is a temporary compatibility backend, not a 30/60fps expectation.
Continue with native GXP compilation, sampler/format coverage,
general EDRAM transfers and the high-level D3D interception plan.
Preserve original owned-ISO verification.

Final verification: host 281/281, loader/graphics 339/339, tooling
11/11, 124,584 nearest-even arithmetic cases and native backing
fixture passed. ARMv7 ELF hard-float and VPK archive validated,
linked PPCFuncMappings and new shader runtime symbols confirmed.
Private package VitaRecomp-M27-Local-AOT.vpk 5,402,067 bytes,
SHA256 0cc63193b67f65508d101f1dcd8161f4d6f44fcb17fa5284c1ea5136a54e12b7.
Build with VITA_LOCAL_AOT_OBJECT_DIR=out/vita/m20-private-objects
and the existing pinned SDK/libvita2d/FFmpeg dependencies.
Exact outputs: out/vita/m27-final-host, out/vita/m27-final-release;
private audit/replay under out/vita/m27-private. User tests Vita3K
with original import receipt; no owner ISO was available in this
workspace and no in-game frame is claimed.

## M28 — fix the raw-W clip-disabled viewport family

User M27 log: GPU 34/34, frames=0, CPU programmable fallback active,
backing=261689344 (about 250 MiB); failed at DRAW_INDX c0012201,
VS=27 and PS=147 dwords. The relevant registers were
2204=00090000 2206=00000400 2205=00018006 2302=00000004.
This is ordinary clipping-disabled screenshot/post-process geometry, not
an unknown PM4 opcode. Prior state() rejected every VTE value except
0x300/0x700/0x3f/0x43f. See Vita README M28 for the contract.

New XenosViewport lowering handles all six per-component VTE enables,
eight XY/Z/W formats, D3D/GL clipping and clip-disabled target-space
mapping. Depth clamps after interpolation, not before; signed window and
half-pixel offsets are included. During exhaustive testing we identified
the unsigned-height negation bug also present in GXM's initial viewport
and fixture geometry; all four instances corrected. This is a substantive
native scanout/geometry fix independent of the title-specific trace.
Sampler changes accept base-map/unused LOD descriptor fields, all eight
address modes, mirror-once native clamp, and mixed filters in the bounded
CPU fallback (bilinear approximation). Mips and derivative filtering still
need a proper implementation; do not confuse relaxed inert-field checking
with complete support. Early tests skip occluded shader execution if no
kill/alpha test is possible.

Private candidate test: two embedded PS containers with 147 dwords
(no sampler and slot 0); both 43 decoded ops, both rendered generated
varyings/texture data at 640x480. Their size is not sufficient to identify
the exact live program. Paths out/vita/m28-private/replay.cpp and
out/vita/m28-private/ps-*.txt are local only; never include them in git.
Public tests check register state family, actual independent PM4 draw,
sampler decode and sampling, and clipping behavior. No ISO held here,
cannot claim game boot or actual FPS. Keep strict original-media gate.

Final validation: host runtime 281/281, loader/graphics 350/350 (11
additional checks, covering 2,048 viewport combinations and all 64
address pairs), tooling 11/11, ARMv7 math 124,584 cases plus rounding
mode and native allocation shim passed. ARM hard-float ELF and VPK ZIP
verified, same linked 45 local AOT objects / 17 fail-closed import traps.
Final outputs out/vita/m28-verified-host and out/vita/m28-final-release.
Private package VitaRecomp-M28-Local-AOT.vpk: 5403130 bytes,
SHA256 0b55fa8a6cde7e4430db3f5996987134c789c2b5386dd0e6e34d9d1c8e041311. Install over VRTP00001 and preserve verified media.

## M29 — physical EDRAM storage / target ownership

User M28 test reached programmable CPU fallback and stopped at
`c0012201 00000000 00060084`, draw reject “EDRAM alias requires
preserved planes”, registers 2000=0a000280 2001=00000000
2002=00000710 2082=01e00280, VS/PS lengths 60/33. This is a
physical EDRAM ownership issue rather than an unsupported CP opcode.

New shared lazy archive preserves 2048 physical 80x16 32-bit sample
tiles, Xenos depth half-tile swap, lane/bit masks and sample-grid
interpretation. Old mappings retire before alias or LRU eviction,
and restore on demand. Maximum four resident logical targets.
Independent partial clear, stale alias resolve, sample selection,
color averaging and raw D24S8 resolve/texture fetch included.
See Vita README M29 for precise scope, references and remaining gaps.
Synthetic replay tests exact target state family with nonuniform
depth and verifies pixel results, plus different pitch and sample
grids, read-only aliasing and LRU scenarios. Not an actual live title
shader replay or gameplay test. Single representative sample raster
remains an approximation; uniform written bits replicate into samples.

Reference direction: ReXGlue/Xenia GPU register/resolve and EDRAM
contracts, XenosRecomp shader lowering, VitaSDK GXM / vitaGL,
open-shacccg / psp2spvc for eventual native GXP, not a mature
all-in-one 360->Vita recomp runtime. Retain strict ISO gate.

Final validation: runtime 281/281, loader 367/367, initial M29
tooling 11/11 plus ARM math/native allocation tests. Final host output
out/vita/m29-final-host; loader log out/vita/m29-loader-retest.log;
release out/vita/m29-release (45 local AOT objects, 17 fail-closed
imports). Private VPK VitaRecomp-M29-Local-AOT.vpk, 5409809 bytes,
SHA256 ae674c50b5f1d5ccc96f1384ab8b21c18da7e4fc70b65ee69e92cf45f91887f7.
Install over VRTP00001 and keep verified media. Source-only Git changes;
do not include local AOT binaries, title assets or private guest dumps.

## M30 — GPU completion / virtual display scaler

M29 trace no longer rejects the aliased EDRAM draw. It progresses through
VdInitializeScalerCommandBuffer; parent ring read/write dword pointers
34/67 indefinitely, zero presentation, live guest checkpoint/import
activity and stable 261689344 bytes backed. The exact blocked packet
was not logged (RPTR may point to a nested indirect list). Do not treat
34/67 as draw count or prove a specific wait without new evidence.

M30 implements GPU scratch UMSK/ADDR/register side effects, validates
all packet writes before mutation and retires backend before publishing
enabled writeback, COHER_STATUS_HOST busy/ordered completion, real
vblank counter timestamp EVENT_WRITE_SHD, and active CP pumping during
vblank. IRQ mask CPU identities are preserved with KTHREAD/PCR updates
and KeSetAffinityThread consistency. The VdInitializeScalerCommandBuffer
ABI emits a signature-checked local 0x65 SCAL packet plus NOP padding;
valid nonidentity crop/scale no longer returns zero. Ordered VdSwap
presents via a transformed native GXM textured quad on 960x544, with
black outside, linear filtering, not Xbox custom filter kernels.
Heartbeat reports exact CP wait operands without touching live RAM from
the watchdog thread. No fake completion or media bypass.

See vita/README.md M30 for the source-reference comparison and limits.
Validation host runtime 292/292, loader 374/374, tooling 11/11,
ARM math 124584 cases and native backing shim. Host screenshot
out/vita/m30-host/host-import-screen.ppm.m30-scaler.ppm shows real
independent guest pixel crop/scale, not gameplay. Private local startup
attempt (out/vita/m30-private/boot.log) has only a synthetic directory
fixture, no ISO assets; stops at an unmapped indirect function before
the emulator stall. Do not commit local owner code, binaries, dumps.

Final regression also uses the exact 34/67 parent pointer shape with
independently authored nested commands: read pointer stays 34 through
blocked scratch then vblank, publishes correct counter and retires to
67 once. Host loader retest out/vita/m30-loader-retest.log.
Final ARMv7 hard-float build out/vita/m30-release: 45 local AOT objects,
17 fail-closed imports, VPK archive verified. M30 private build
VitaRecomp-M30-Local-AOT.vpk, 5421231 bytes, SHA256
b60aad803ec7d0f527076da7c2554e931927474db02ec597eff79b7903acc5fd.
Install over VRTP00001 and preserve the existing verified media.

## M31 — display RMW / predictive PM4 conformance

M30 runtime advances to unsupported `c0022100 00001841 fffff8ff
00000000`, followed by display register writes 0x1930 / 0x1844 /
0x1838. ReXGlue's CP has a zero-initialized register bank, whereas Vita
previously required a written bitmap before any read. M31 splits the
CP/MMIO reset reads from strict renderer reads, fixes zero PM4 header
padding, broadens ordered timestamp completion events, and synchronizes
memory fence publication. AOT virtual display clock advances at 60 Hz
independently of callback delivery; blocked scheduler pump is re-polled
on a bounded deadline. No game data, title patches or ISO gate changes.

`tools/vita/audit-pm4.py ../rex-sdk` checks the dispatcher against pinned
ReXGlue xenos.h and command_processor.cpp. 30/33 reference opcode handlers
present; remaining VIZ_QUERY, EVENT_WRITE_EXT and EVENT_WRITE_ZPD require
real raster feedback. Do not confuse handler coverage with every
operand/format or shader being implemented. Query results still fail
closed, graphics remains programmable CPU fallback plus GXM scanout.

The independent M31 host fixtures cover 40,825 RMW cases across all
ordinary 13-bit destination registers/four source modes, 96
conditional/endian combinations, the display-control packet prefix,
zero padding, reset reads, timestamp events, memory fences and injected
display clock progression while guest IRQ is absent. The final build
includes the already supplied local AOT objects; no disc assets in VPK
or repository. See vita/README.md M31 for details and references.

Final Linux tests: 293/293 runtime, 387/387 loader and graphics,
11 tooling, 124584 rounding cases, native backing shim, dispatcher
inventory. `out/vita/m31-final-host.log` is the complete host result.
Synthetic 544p scanout screenshot `../VitaRecomp-M31-Reference.png`
is not gameplay. No original game disc or Vita3K present in the host
test environment, so emulator boot remains to be verified by the owner.
Final ARMv7 hard-float AOT VPK (45 owner-local objects, 17 explicit
fail-closed imports): `../VitaRecomp-M31-Local-AOT.vpk`, 5411507 bytes,
SHA256 82853fc1d972f2e128d19f54c4c474aa0880c7ea87166da2df0fc80fdbc97cb2.
Build log `out/vita/m31-final-release.log`. Verified archive and linked
PPCFuncMappings, CP reset and new clock symbols. Install over the
existing VRTP00001 with the verified ISO extraction preserved.

## M32 — 60 owner-emulator frames, texture-tail and renderer hot path

Owner's M31 trace confirms forward guest execution through 60 swaps
before a texture descriptor rejection on DRAW_INDX; GPU state
4800=01004802 / 4801=1f0f6053 indicates a linear BC2/DXT3 texture,
128-texel pitch. Full texture descriptor was not logged, thus the exact
bit responsible for the combined integer/exponent/border/packed-mip
error is unknown. Stable 261689344 guest bytes, 11 allocations, no
failures. The prior tan image was uniform; no evidence the opening
movie was opened or decoded, and no evidence that the GPU displayed
a nonuniform frontbuffer incorrectly. Approximately 0.1–0.2 FPS in
Vita3K while the GXM scanout used a programmable CPU rasterizer.

M32 implements general packed level-zero texture offset/stride handling,
BC alpha override and missing-mip-page behavior using ReXGlue
GetPackedMipOffset / GetGuestTextureLayout / GetSubresourcesFromFetchConstant.
The pixel shader decoder records a conservative input-read mask;
input-independent shader evaluation is hoisted per draw. Full-screen
solid color clears are bulk-filled. Resolve sample-zero/full-word fast
paths preserve all prior EDRAM samples and masked writes. Byte-identical
resolves reuse immutable texture identity; no stale images are accepted.
Sparse center/color samples plus nested draw/submit/resolve/scanout
timings appear as GPU FRAME lines, with full type-2 GPU TEX descriptors
on a rejected draw. Native programmable shader lowering remains
necessary for good Vita performance; this pass optimizes the existing
reference path rather than pretending it achieves 60 FPS.

Read vita/README.md M32. Keep the verified ISO install and AOT private.
Synthetic tests use independently authored shaders and blocks; no
owner game assets in fixtures or source changes. AOT VPK must be built
from the private supplied objects and tested by owner in Vita3K.

Host tests `out/vita/m32-host.log`: runtime 293/293, loader 391/391,
11 tooling, 124584 ARM math cases, native backing shim. The 640x480
synthetic constant fragment workload was 6652 us vs 53461 us (8.0x)
with identical color, depth, stencil and write masks. No device FPS
claim from the host timing.

Final loader-only retest `out/vita/m32-loader-retest.log`: 393/393,
including actual four-color packed BC2 decoding and host reference
render. Screenshot `../VitaRecomp-M32-Texture-Reference.png` is a
synthetic test, not gameplay. Second timing 10914 vs 64977 us (~6x).
Final ARMv7 hard-float VPK (45 private AOT objects, 17 fail-closed
imports), `../VitaRecomp-M32-Local-AOT.vpk`, 5413881 bytes,
SHA256 3cdb124c9c6e54b8c5eee4560e91eb028e09eb635ad07b4a1d54c548d85e55c4.
Build log `out/vita/m32-release.log`; archive and linked AOT map
verified. Install over VRTP00001 while preserving verified media.

## M33 — hybrid native rendering

Owner M32 screenshot confirms a visible loading-screen sprite in Vita3K;
frame time remains multiple seconds. No gameplay or physical Vita
performance claim. Keep target 960x544 and the original ISO verification.

M33 adds `vita/src/native_lower.cpp` / `native_lower.hpp`: conservative
affine symbolic pixel lowering to stock GXM shaders. GXM backend
transition is now per contiguous native draw run and target rather than
permanent global CPU fallback. CPU shadow tracks only depth/stencil
metadata for native draws; actual color is copied across CPU/native
handoffs and raw EDRAM retirement. Depth is seeded only when uniform.
Unsupported shaders and MSAA targets use the reference path. Identity
resolve retiling is skipped only on exact image and destination-byte
match; eligible mip chains use base level. `GPU HYBRID` counters tell us
whether actual title draws enter the hardware path. See vita/README.md
for limits and sources. Continue with generic shader-to-GXP lowering,
GPU resource lifetime/batching and actual frame-level texture/ALU
coverage; don't mask failures or assume this is already real-time.
Never place private AOT or disc data in GitHub.

M33 Linux tests: 293/293 runtime, 400/400 loader/graphics, 11 tooling
checks, ARM math and backing shim all passed. Owner-only test package
`../VitaRecomp-M33-Local-AOT.vpk` (5429478 bytes; SHA-256
5843ab2fee3b3db7a7c96904f535371980ccf27a0bdfcdc45d1e0124e77010c0).
Synthetic reference `../VitaRecomp-M33-Native-Lowering-Reference.png`.
Native GXM runs compile and link but Vita3K must verify actual execution;
report the existing GPU FRAME timing and new GPU HYBRID counters.

## M34 — expand GPU coverage, keep native depth alive

M33 remained too slow for viable owner Vita3K testing. M34 generates
generic clip-space float4+UV and texture-tint-alpha-discard GXP profiles
with pinned open-shacccg Machine IR (not title shaders); both have
runtime patcher checks and 32×32 native GXM probe before use. Exact
shader channel remaps use bounded cached immutable texture views.
Recognized sample-alpha predicates, variable-W textures and MSAA
representative-sample draws can now enter GXM. CPU-lowered runs also
avoid the full interpreter when GPU profiles or depth state reject.
Preserve native depth when CPU draws only color; defer depth clears.
Full-plane clears use bulk writes and native capture reuses pinned
generation identities. Still no generic multi-sampler/nonlinear
shader compiler, nonuniform depth import or async GPU batching.
Refer to vita/README.md M34 for details and limitations.

Full Linux tests 293 runtime, 414 loader/graphics, 11 tooling, ARM math
and backing shim passed. Generic shader generation byte-for-byte
reproducible. Alpha fixture 640×480 70.353 ms interpreted versus
18.033 ms lowered on host (~3.9×), not a Vita FPS benchmark.
Keep ISO gate and privately linked user AOT unchanged.

M34 final package verification: the incremental final loader/graphics retest
passed **418/418**, after the full host regression suite (293 runtime,
414 loader/graphics, 11 tooling, 124584 ARM math). The deterministic GXP
regeneration check passed. The final ARM VPK passed ZIP integrity validation:
5,444,952 bytes, SHA-256
`a34c539854a803d6b399641f7704e7824d4890248d7e61ee7cfcd07daf49654b`.
This is a private, locally linked test package; the AOT and required disc data
are not in the source commit. Native execution remains to be checked in Vita3K.

## M35 — accelerate native-only sequences instead of duplicating work

Follow vita/README.md M35 and the current branch. Deferred bounded
reference metadata journals avoid a CPU raster pass after native GXM
draws except when exact reference metadata is consumed. Exact full-depth
replacement can discard work; full color overwrite proves all lanes.
One offscreen scene may remain in flight until shared stream reuse,
resource hazards, readback or an explicit guest fence. The new generic
homogeneous float color and texture affine scale+bias GXP profiles are
runtime-probed, with conservative fallback. Tiled writeback has a
macro-address and 16-byte NEON path with bit-exact scalar parity.
No general multi-sampler or nonlinear translator yet. Device timings
remain unknown; preserve the verified disc ISO requirement and private
AOT handling.

Full regression: runtime 293/293, loader 436/436, tooling 11,
ARM math 124584, native backing shim and GXP regeneration passed.
Final scalar and SIMDe loader retests 437/437 each. Logs:
out/vita/m35-final-host.log, m35-latest-host.log, m35-latest-neon.log,
m35-final-shader.log. Host microbenchmarks (not emulator FPS):
1431→680 us tiled 640×480 writeback; 20491→1712 us eight redundant
depth-metadata batches. Synthetic reference screenshot shows an
independently authored float-color gradient, not gameplay.

Build using the same private environment as M34:
VITASDK=../sdk-download/vitasdk, VITA_REXSDK=../rex-sdk,
VITA_GXM_SHADERS=../libvita2d, VITA_XMA_FFMPEG=out/vita/m19-ffmpeg-arm,
VITA_LOCAL_AOT_OBJECT_DIR=out/vita/m20-private-objects (absolute paths
recommended), bash tools/vita/build-probe.sh. Do not commit AOT,
game media or generated private executable. Install over VRTP00001,
preserving the verified existing data.

Final package: ../VitaRecomp-M35-Local-AOT.vpk, 5,453,218 bytes,
SHA-256 e8df9303add080ea9c84f159cbfa6ab0a2a3e8c2d475e9c7b38c3737020db3cb.
Reference image: ../VitaRecomp-M35-Reference.png.
Build log out/vita/m35-final-relink.log. ARM ELF linked all local AOT
mappings, new GXP profiles, depth replacement helper and NEON code.
ZIP integrity validated. No local Vita3K/hardware execution available;
owner should compare GPU NATIVE PROFILES, GPU HYBRID and GPU FRAME logs.

## M36 — compiled CPU fragments, point-texture baking, bounded workers

See vita/README.md M36. The latest reported Vita3K rate was about 0.01 FPS,
so prioritize eliminating interpreter work rather than additional tiny
packet fixes. The new per-draw fragment DAG handles general supported
straight-line ALU and multi-sampler fetches. Dynamic control/address/kill
remain on the exact interpreter. Safe opaque single point-sampled nonlinear
expressions can use a cached baked texture with the existing GXM profiles.
Large fallback draws use one persistent three-way row-band raster pool
(2 workers + caller), preserving the framebuffer and metadata planes.
Neither the bake nor the host benchmark establishes real Vita3K FPS.

The restored workspace used pinned VitaSDK, ReXGlue v0.10.0, libvita2d,
open-shacccg and FFmpeg as in prior milestones. Keep all original title
inputs/generated code outside source control. Regenerate privately from the
user's supplied executable and the upstream configuration/manifest if a
scratch reset occurs; instrument with tools/vita/instrument_codegen.py.
M36 local object set: out/vita/m36-private-objects (45 objects).
ARM codec: out/vita/m36-xma-arm/build (src symlink points to pinned FFmpeg
source). Build command from repository root:
VITASDK=../sdk-download/vitasdk VITA_REXSDK=../rex-sdk
VITA_GXM_SHADERS=../libvita2d VITA_XMA_FFMPEG=out/vita/m36-xma-arm/build
VITA_LOCAL_AOT_OBJECT_DIR=out/vita/m36-private-objects
VITA_BUILD_OUT=out/vita/m36-release VITA_BUILD_JOBS=4
bash tools/vita/build-probe.sh (use absolute paths for environment vars).

Full initial Linux runtime 291/291 (without host FFmpeg), graphics 449/449;
ARM math 124584 and native backing passed. Host synthetic timings:
94.7 ms interpreter / 59.0 ms compiled / 22.3 ms three-band compiled /
21.3 ms lowered reference texture. GPU HYBRID adds baked_views/bake_hits.
Need actual GPU FRAME and GPU HYBRID logs before claiming end-to-end speed.
The verified disc gate and title ID VRTP00001 remain unchanged.

Final worker-pool retest: 449/449; repeat synthetic draw 55.5 ms oracle,
36.4 ms compiled, 21.9 ms parallel, 18.2 ms lowered reference.

M36 package: ../VitaRecomp-M36-Local-AOT.vpk (5,469,013 bytes).
SHA-256 2864a966c095557de2b7b3d832d9facf85027444cb20906c48af467e62b9d934.
Synthetic reference: ../VitaRecomp-M36-Reference.png.
ARM link and ZIP verification passed; 45 local AOT objects and 17
fail-closed imports. Source-only branch; no game assets or AOT committed.

## M37 — dual native samplers and hybrid pipeline cost reduction

The user reports Vita3K still running at approximately 0.01 FPS. The M37
build attacks more expensive paths rather than changing compatibility gates:
two-source native GXM MUL/MIN/MAX for proven dataflow, including nonlinear
bilinear sample square; avoid redundant color readbacks, depth metadata
replay, cold tiled EDRAM reads, MSAA full mask scans and redundant GPU
synchronization; parallelize larger fixed/metadata reference draws; reduce
ALU interpreter and hot-loop trace costs. See vita/README.md for details.

The three GXP blend variants are generated from independent shader source
in tools/vita/generate-native-shaders.cpp. Regenerating the new header
with the pinned open-shacccg toolchain produced a byte-identical result.
Runtime probes determine eligibility (dual_mask=14 is all three). No real
Vita3K or Vita execution is available here; do not claim a device FPS.
Test the updated VPK over VRTP00001, preserving original verified media.
The first useful diagnostics are GPU NATIVE PROFILES, GPU HYBRID and
GPU FRAME, especially dual_mask/dual_draws, cpu_draws, profile_rejects,
depth_rejects, avoided_reads, CPU/native/lowering timings, wall/wait/waits.
The first wall interval is zero; later wall intervals include guest work.

Final Linux runtime 291/291, graphics 465/465; independent legacy/new
ALU 32138/32138. The final synthetic dual draw was 115–124 ms oracle and
27–30 ms lowered CPU reference (4.2–4.4x); no native GXM timing is claimed.
Scissor color/write/stencil match exactly; max depth error 6.56e-7 within
the existing 1e-6 tolerance. Old/new interpreter repeat: 330787/187825 us
(100k x 32 ALU). Host regression logs: out/vita/m37-final-host.log
(runtime), out/vita/m37-final2-loader.log (final 465 graphics checks),
out/vita/m37-alu.log. Earlier intermediate loader logs contain a resolved
scissor rounding fixture failure. Use final logs for acceptance.

Reproduce using the same pinned SDK, ReXGlue, vita2d, codec and 45
private local AOT objects from M36. In this session the private build
dependencies were in the previous workspace:
  P=/workspace/scratch/3200331b4cc8
  VITASDK=$P/sdk-download/vitasdk VITA_REXSDK=$P/rex-sdk
  VITA_GXM_SHADERS=$P/libvita2d VITA_XMA_FFMPEG=$P/repo/out/vita/m36-xma-arm/build
  VITA_LOCAL_AOT_OBJECT_DIR=$P/repo/out/vita/m36-private-objects
  VITA_BUILD_OUT=out/vita/m37-final-release VITA_BUILD_JOBS=4
  bash tools/vita/build-probe.sh
Set the variables in one environment or export them before running.
If a workspace reset occurs, restore the owner's supplied inputs privately.
No original media, AOT objects or private programs are committed.

Package ../VitaRecomp-M37-Local-AOT.vpk, 5,476,117 bytes,
SHA-256 6d44fb9a3b47f7cc27b985cf3b9b3d1cc12adf2038935857e06cb6dab53c5734.
ARM build log out/vita/m37-final-release.log. ELF32 ARM hard-float and
ZIP verified. Synthetic independent host test image:
../VitaRecomp-M37-Reference.png (not gameplay).

Next milestone should use the actual M37 GPU FRAME/HYBRID data, not assume
that dual shaders alone resolve the title's extreme slowdown. If wall time
greatly exceeds rendering and explicit waits, focus on guest AOT execution,
scheduler progress and GPU spinning instead; if unsupported CPU draws
dominate, identify the most frequent guest shader shapes and lower those
with verified semantic proofs. Keep the original disc verification intact.

## M38 — attack dominant CPU fallback and native eligibility together

User authorized continuing the private development PR #1, branch
vita/armv7-runtime, without changing main. Latest Vita3K log through frame
494: frame 480 cumulative CPU 633,585,373 us, native 1,770,825 us,
unsupported=817, cpu_lowered=0, baked_views=0, dual_draws=0. Clip UV and
dual probes failed. Between frames 150–450 texture decodes plateau at
188 and one unsupported draw costs ~1.25–1.39 s each frame. Frame 450
wall 1.409 s, submit 1.307 s, draw 55.3 ms, resolve 38.5 ms, scanout 9.7 ms,
explicit wait 20.4 ms; timings overlap. Later title image changes and
three unsupported draws per frame. Need ~40x just for useful testing and
~100x for playable rate; do not imply that these gains are already achieved.

See vita/README.md M38 for implementation and proof boundaries. Exact
reference draw replay (8 MiB, max 4 entries), relevant uniform/geometry/
sampler/fixed-state/plane key, misses use normal renderer and hits preserve
all affected lanes; full-color replay skips stale native color readback.
Broaden compiler for statically resolved clauses, guarded dynamic ALU and
discard; fold uniform immutable sampler textures; support bounded saturating
opaque affine with separate device probe; correct reflected homogeneous UV
attribute; independently probe flat vs perspective dual profiles; proven
rectangular bulk clear/metadata and depth-only optimizations. All are
generic, not guesses about title shaders.

Next run: install M38 private VPK over VRTP00001 (retain verified original
ISO and configuration). Capture GPU NATIVE PROFILES, any GPU PROBE lines,
GPU FALLBACK SHAPE/SAMPLER/DEPTH, and GPU HYBRID/FRAME through the repeat
screen and moving gameplay. Compare per-frame deltas of CPU/native time,
unsupported, replay_hits/misses, avoided_reads, and decode counters.
If replay misses dominate, use the bounded fallback shapes to recognize
the actual live shaders and expand verified GPU lowering. If hits dominate
but frame time remains high, measure pending metadata, CPU-to-GPU handoff,
resolve, scanout and guest AOT time separately. Do not trade semantic
correctness for a black frame or skip title validation.

Private build dependencies unchanged (see M37). In this workspace,
P=/workspace/scratch/3200331b4cc8, VITASDK=$P/sdk-download/vitasdk,
VITA_REXSDK=$P/rex-sdk, VITA_GXM_SHADERS=$P/libvita2d,
VITA_XMA_FFMPEG=$P/repo/out/vita/m36-xma-arm/build,
VITA_LOCAL_AOT_OBJECT_DIR=$P/repo/out/vita/m36-private-objects.
Use VITA_BUILD_OUT=out/vita/m38-final-release and
VITA_TEST_OUT=out/vita/m38-final-host. Recreate owned title inputs privately
if the workspace disappears. No game content or local AOT objects in Git.

Final host: 291/291 runtime, 490/490 loader, 11 tooling tests,
124584 ARM math, memory backend shim, 32138 legacy ALU differential.
Full host log out/vita/m38-final-host.log (488 loader checks); latest
loader-only retest out/vita/m38-final-loader.log (490 checks), with
dynamic predication and textured-output screenshot. Final synthetic
oracle/cold/hit = 54,547/24,075/651 us (~84x exact replay; another run
~56x), not measured emulator performance. ALU log out/vita/m38-alu.log.

Private ARM package ../VitaRecomp-M38-Local-AOT.vpk, 5,495,056 bytes,
SHA-256 9b6e42f6f4e3d0f8b8ce984aebc9628c1afa0186ad6ece121450efa65bf984b0.
ARM build out/vita/m38-final-release.log, ELF32 hard-float and VPK ZIP
verified, unchanged 45 owner-local objects and 17 explicit fail-closed
imports. Synthetic host screenshots ../VitaRecomp-M38-Reference.png
and ../VitaRecomp-M38-Metadata.png (not gameplay).

## M39 — restored interrupted milestone

The conversation hit its limit after the previous working tree had
implemented and built M39 but before delivery. Recovered all 13 changed
source files and existing build/test logs from the previous workspace.
The server PR #1 branch `vita/armv7-runtime` had already received a
squashed M37–M38 source commit (4ece8c1); verified its tree equals local
M38 (4d7712e) before aligning the M39 source changes. Do not force-push,
modify main, commit owner-local AOT or title data.

Authoritative M38 test `probe(3).log`: frame 90 wall 1.532 s, frame
480 wall 1.679 s and submit 1.539 s. The short 110–129 ms repeat-screen
interval does not describe live imagery. 50x needs about 28–40 ms and
100x about 14–20 ms given the owner's 1.4–2.0 s measurement.

See vita/README.md M39 for design/test proof boundaries: guarded dynamic
fetches and invariant-lane/uniform-resource specialization, opaque
bounded three-sampler polynomial GXP and CPU equivalent, separate point
and linear profile probes. Generic shader header reproduced byte-for-byte.
The earlier Linux O2 loader suite passed 503/503; host timings 94.2→22.1 ms
triple composite and 243.5→6.8 ms uniform nine-tap. No Vita3K throughput
has been proven by these host fixtures. Changing nine-tap effects remain
a priority; generic dynamic GXP lowering and hybrid resolve/metadata
remain follow-up targets. Check `GPU NATIVE PROFILES`, `GPU PROBE COMBINE`,
`GPU FALLBACK SHAPE`, `GPU HYBRID` (especially triple_draws, cpu_lowered,
profile_rejects, replay hits/misses) and `GPU FRAME` in the next tester log.

Private dependencies remain exactly as M38. Build locally for owner only
with the previous SDK/45 object set, `VITA_HOT_OPT=2`,
`VITA_BUILD_OUT=out/vita/m39-recovered-release`; Linux regression output
`out/vita/m39-recovered-host`. Install over VRTP00001 without deleting
the verified data directory. Never distribute title-derived content on
the public source PR.

M39 final recovery verification: new Linux O2 full suite passed 291/291
runtime, 503/503 loader/graphics, 11 Python tooling tests, 124584 ARM math,
and native backing shim. The new synthetic measurements were
106618→20804 us triple composite and 269813→6838 us uniform nine-tap.
The ARM rebuild linked 45 unchanged private AOT objects and 17 explicit
fail-closed imports and verified ELF32 ARM hard-float plus VPK ZIP integrity.
Private package `VitaRecomp-M39-Local-AOT.vpk`, 5,508,415 bytes, SHA-256
`044af5d9f03d2c27cedb0dbdabdbd60997a8dbd0125dfe6b40dffcaac238af5d`.
Synthetic reference `VitaRecomp-M39-Reference.png`, not gameplay.
M39 source-only PR update: ba004d34f6f5d6328c835dc08d7329a3dfc05071.

## M40 — GPU architecture and opening-movie bottleneck

M39 log `probe(5).log` extends through frame 687, still opening movie.
At frame 660: wall 1553808 us, submit 1415691 us; three recurring CPU
draws/frame (unsupported/profile/depth), CPU delta frames 630–660
42346823 us / 30 ≈ 1.412 s/frame. Point/flat multi-sample profile mask
30, linear and perspective masks 0. Native submit delta ≈ 3.1 ms/frame.
If all submit work vanished, ~138 ms wall cost would remain; 50x needs
about 31 ms total, 100x about 16 ms. Do not infer playable FPS from the
black transition.

M40 changes and proof boundaries are in vita/README.md. The exact
private nine-fetch shader is now compiled to a graph with 265 nodes,
4 dependent reads. Private audit 72/72 static pixel graphs compiled
with synthetic uniforms, 36864 synthetic fragment comparisons passed.
New general graph conditional-end/first-export semantics, CSE, 4-lane
opaque SIMD, depth-write-only native eligibility, aligned point profile
substitution, reason-specific logs. New explicit testing option:
`ux0:data/vita-recomp-probe/fast_postfx.txt` contents 2/4/8; delete for
normal quality. Only proven full-screen opaque independent color
passes qualify. This uses smaller CPU shader execution + GPU upscale,
not a completed GPU translation. No depth tests/writes or shader kills
are bypassed. Check preview_draws, preview_us, lattice_draws,
depth_write_only and each fallback reason in the next Vita3K log.

Recommended next large pass: use Android Renut's D3D hook map and
offline XenosRecomp approach, compare ReXGlue's parsed shader
translator/ALU/fetch stages, emit GXP using open-shacccg and implement
independently validated USSE SMP plus sampler tables. See vita/README
M40 architecture section. Source dependencies used in this recovery:
ReXGlue v0.10 f5337cdc947ff6d4c4196737e2c807a48f2a1fc2,
upstream B3 1dad0c628153ec9b68659a8cf26f6f28ee88e60f,
Vita3K source inspection ba1e77e529da011638e421e5093e61e10361a08a,
libvita2d a8f15ab09d5233f0a4e4ad0e8f6ade0da888cbed,
open-shacccg 26da8ebc44717147d002c60d4a80cd6604aace7f.
The pinned ReXGlue and VitaSDK release archives were restored, verified
SHA256 0388edb3f8fb1444f1b0ad5d440cb02d9690ac20a76b04fd6b7dcc19f59328a6
and 42f47e9905efb26a8bea1cc62aba7dbd33aa300ccd63906b2b3db1bce2534647
respectively. Rebuilt codegen via ReXGlue release, prepare_codegen,
instrument_codegen, compile-generated-audit (45 objects, 17 traps at
link). Private build at out/vita/m40-release; tests out/vita/m40-final-host.
Do not publish generated code, game inputs, shader binaries, private
object cache, or VPK. Public PR stays source/docs/tests only.

Private M40 VPK: VitaRecomp-M40-Local-AOT.vpk, 5525486 bytes,
SHA256 a5ab0dafac986aed840c895b81cf40702dfc92d6f61e384691c44b67db41e0a0.
Runtime 291/291, graphics 519/519, Python 11, legacy ALU 32138,
ARM math 124584 and native backing shim passed. ARM ELF32 hard-float,
archive verified. Linux synthetic 9-tap 281037→61418 us exact,
11108 us 4x-axis preview. These are not measured emulator FPS.

## M41 — recovery build and native coverage contract

M40 emulator regression: green loading background gone, movie/title center
black, explicit unsupported texture descriptor after ~1890 swaps. User
requests native port architecture, fixed-target GXM optimization, and
systematic reference-based implementation instead of repeated single-draw
fixes. M41 recovery fixes descriptor nulls/active fetches/storage aliases,
sampled scalar+SIMD oracle checks, conservative depth materialization,
single-UV GXP vertex input, exact mixed sampler profiles, swapped resolve
cache and audio telemetry. ARM conditional shaders retain interpreter
until parity is proven. No claims of visual restoration or FPS improvement
without Vita3K testing.

Read `vita/README.md` M41 coverage contract: verified Android Renut XDK
D3D hook map, owner-local shader extraction, ReXGlue frontend/resource
semantics, open-shacccg GXP/USSE and Vita3K translator for parity.
Next structural work is native D3D interception + GPU-resident resource
lifetime + generalized shader backend, preserving PM4 fallback, not
another collection of bespoke shader exceptions. The new audit
`tools/vita/audit-shader-coverage.cpp` identifies corpus operation
families across four uniform/BOOL environments; 34/34 VS, 72/72 PS,
15 ALU-only, 30 1–3 independent reads, 24 4+ independent reads, 3
dependent-coordinate, 46 special math, 20 with 12–13 baseline fetches.
This is synthetic frontend coverage, not GPU parity or complete runtime
shader discovery. Current extraction count differs from Renut's 74 PS
inventory; reconcile owner-local extraction before claiming coverage.

Private M41 build: out/vita/m41-release/VitaRecompProbe.vpk;
VitaRecomp-M41-Local-AOT.vpk, 5582512 bytes,
SHA256 3006e471d4a63df70f725f29b805258b8c16f9fe0c3602f121ae2c47a380e2b7.
Runtime 291/291, loader/graphics 541/541, Python 11, ARM math 124584,
native backing all passed. Host fixtures out/vita/m41-host; exact owner
AOT objects reused from M40 (45 objects, 17 explicit traps). Preserve
original disc verification and all private-input exclusions. Source-only
PR; no game input, extracted shader corpus, generated AOT objects,
private logs or VPK published. Field log to request: GPU NULL TEX / GPU
DRAW REJECT raw descriptor, GPU FRAME center/resolve_hits, FRAGMENT
validation counts, mixed GPU profiles, AUDIO nonzero/underrun/error counters.

## M42 native graph and title-transition allocation revision

Read M42 README architecture section, then `native_graph.hpp/.cpp`,
`gxm_renderer.cpp`, `render_core.cpp`, `edram.cpp`, and the two host tests.
M41 movie is visible but 1.4–1.9s/frame; green loading background still
missing. Owner's extended M41 session reached title transition with black
center and gold borders, then stopped with std::bad_alloc at frame 1834.
Guest retained backing 264482816, native 259137536, VM failures 0.
Title-region rolling wall ~242–253ms vs movie 1659ms. Don't confuse black
frames or transition timing with gameplay performance.

M42 implements generic GXP/USSE native fragment graph emission (9 queries,
affine vertex coordinate proof, exact uniform texture reads and constant
folding). Actual owner-local movie shader emits with four uniform reads
and five GPU reads under synthetic bindings, including real varying mask;
no shader hardcodes. 12/72 corpus emitted, 36 state/query, 7 nonaffine,
17 native ALU/range/register rejects. Device parity sampled at 49 centers;
only diverse result within 2/255 certifies, periodic retest. Native target
generation transactional; preserves exact CPU fallback. Use GPU GRAPH
PATCH/PARITY/FALLBACK/attempts/compiled/draws/us, GPU FRAME and GPU SCANOUT
to confirm graphics correctness and bottleneck. Do not claim performance
without real test.

AOT param.sfo now requests ATTRIBUTE2=12 (+109 MiB, 365 MiB nominal retail
game pool, not 512 MiB). Heap remains 80 MiB. GPU HEAP adds allocator
usage, free/contiguous top bytes, guest bridge cache and SDK user/CDRAM/
phycont pool availability. Clear optional caches under pressure and retry
only pre-swap decode, never duplicate a partially executed GPU command.
No confirmed resolution of the allocation failure until next field run.

Preserve source-only PR, owner-local objects and private VPK only. Build
using existing M40 owner AOT objects (45, 17 explicit traps), VitaSDK,
libvita2d GXM fixture shaders, pinned ReXGlue and XMA codec.

M42 validated build: out/vita/m42-final-release/VitaRecompProbe.vpk
(VitaRecomp-M42-Local-AOT.vpk), 5628716 bytes,
SHA256 09c46398f49b15be9534610d67fbb47d91f984fa783600e2b0da68f0bb160e98.
SFO ATTRIBUTE2=12 and VRTP00001 checked inside VPK; ELF32 ARM EABI
hard-float, archive CRC verified. Linux runtime 291/291, loader 551/551,
512 emitted-USSE arithmetic differential cases plus uniform query folding
and fail-closed dependent/unsupported cases, 11 Python tests, 124584
ARM math cases, native memblock backing shim all passed. Reference
fixtures out/vita/m42-final-host (not emulator captures).

### External reference audit supplied by the owner

https://github.com/Syscallh00k/PS-Vita-Ai-knowledge-Skills/tree/main
Reviewed the README and retrieved its indexed 52 technical documents and
28 task playbooks. This is a DeepSeek-assisted secondary collection, not
a vendor SDK or verified source implementation. CREDITS.md and LICENSE
were not retrievable through the repository connector; no material
copied or installed into this source tree. Verify each proposed mechanism
against the actual source project, pinned VitaSDK headers and Vita3K.

Priority reading/source leads for the next architecture changes:

* docs/30-static-recompilation.md, 31-api-emulation-hal.md, and
  33-reference-projects.md: fixed-title precompiled shader bank, API-level
  interception and a state-keyed pipeline cache. Melee Vita GX-to-GXM,
  ACGC-Vita-Port's GX boundary, Play! GSH_GXM and DaedalusX64-Vita's
  circular buffer/zero-copy producer are useful primary-code leads.
  ReXGlue/D3D interception already being planned is the equivalent seam;
  don't transplant GX/GS assumptions into Xenos.
* docs/04-gxm-rendering.md, 42-direct-gxm-sample.md: cache reflected
  attributes and blend-keyed pipelines, target and queue lifetime; verify
  actual SDK signatures. Avoid synchronous finishes except where an
  observable fence, readback, alias or parity check requires one.
* docs/07-memory-blocks-and-rwx.md, 24-asset-conversion.md,
  39-tooling-scripts.md: pool-specific allocation, one-time conversion
  of owner data, compressed native residency, large allocations out of
  the fixed heap; bigalloc ideas in VitaKotor2. Prioritize lossless
  preservation rather than indiscriminate asset quality reductions.
* docs/48-pthread-and-libstdcpp-traps.md: explicitly checked M42 ELF
  with arm-vita-eabi-nm -C. pthread_cancel and pthread_create are both
  defined text symbols, and build uses -pthread. Known missing weak
  pthread probe does not appear to apply; do not attribute bad_alloc to
  it without additional evidence. Keep this a future link audit.
* docs/25-testing-with-vita3k.md and 35-static-fault-analysis.md:
  preserve the matching private ELF/map, use emulator CPU/swap parity
  and failure-address resolution, distinguish hardware measurements.

Important examples of inaccurate guidance: doc 01 conflates 512 MiB main
RAM and separate 128 MiB CDRAM, and oversimplifies GPU addresses (SDK
sceGxmTextureInitLinear explicitly accepts a mapped CPU pointer).
Doc 04's sample sceGxmBeginScene signature does not match the installed
eight-argument VitaSDK header. Doc 12 calls ATTRIBUTE2=12 an unsafe flag,
but VitaSDK's extended-memory mode API and actual SFO bit definitions
associate it with +109 MiB. Use primary sources, not those examples.
Never assume emulator defects are always application bugs. No need to
switch to vitaGL or require proprietary libshacccg merely because the
reference collection recommends them. Our native GXP emitter and
owner-local precompile/cache route remain the preferred architecture.

## M43 — architecture pass: true dependent GPU sampling

Start with `VITA_ARCHITECTURE_INDEX.md`; it consolidates external and local
source paths, pins, verified ISA/GXP evidence, boundaries, and next cluster
priorities. M42 owner's opening movie trace through frame750: 364 native
graph attempts, zero emissions/draws, rejection dependent/nonaffine
coordinates. 1845ms wall, 1323ms submit, 183ms draw prep, 205ms scanout,
115ms explicit wait. No title reached; allocation issue remains unverified.

M43 implements general raw-varying + fragment USSE SMP/WDF pipeline,
16 fetch limit, sampler-state deduplication, liveness-based sample aliases,
uniform folds, corrected multi-input GXP metadata, bounded special math
(VFRC/floor, VCOMP rsqrt/log2/exp2, derived sqrt). Verified GXP layout
against public homebrew shader structures, Vita3K parser/translator and
SGX research, not copied shaders. Independent fast tier retained. Native
path remains fully transactional and parity gated. Actual nine-fetch
graph with dynamic mask=1 inputs now emits through dependent tier in
owner-local synthetic corpus. Identical input corpus M42 14/74 -> M43
47/74 (32 dependent). Dynamic mask=1 scenario 51/74 (10 dependent;
nine-fetch 1/1 dependent). This is emission coverage, not device parity.
Remaining normal corpus 15 unsupported state/coverage and 12 unproven
log2 domains. Don't extrapolate corpus pass % to in-game FPS.

Host validation: runtime 291/291, graphics/loader 551/551, 1024
emitted-machine arithmetic/texture differential cases, GXP metadata
iterator and sampler relocation checks, 11 Python, 124584 ARM nearest-even
cases, native memblock backing shim. Synthetic reference screenshot
optional test-native-graph-machine output. New diagnostics:
GPU GRAPH PATCH (reads, dependent, varying_pairs), cumulative dependent
compiled/draws, GPU SCANOUT PHASE scene vs display wait. Preserve old log
counters for comparison. Next test should verify GPU GRAPH PARITY,
dependent_draws advancing, wall time and title heap/cdram.

Final private build: 5640432 bytes, SHA256 007f286340da06473b865b0951bfe8c51821e915b61a65b87a90a965f5d8d6d0.
45 private AOT objects; 17 explicit fail-closed imports; ARM EABI hard-float,
SFO ATTRIBUTE2=12 and VRTP00001, archive CRC passed. No title data or
AOT artifact included in source PR.

## M44 — native shader ABI and resource lifetime correction

M43 owner log confirmed real emitted dependent shaders but zero native
graph draws: frame 510 attempts/compiled/dependent_compiled=114,
dependent_draws=0, CPU draws=114 and cumulative CPU raster time
117201101us. The two GXP patch successes each failed parity (255/255).
At frame 510 wall=1829360us, submit=1307841us, draw=181805us,
scanout=202840us, wait=115526us. Frame 480 free USER 19668992 bytes and
CDRAM 100139008 bytes. No verified new title allocation failure.

Root-cause investigation against Vita3K ba1e77e529da011638e421e5093e61e10361a08a:
`vita3k/shader/src/spirv_recompiler.cpp` defines REG_TEMP_COUNT=20*4 and
creates a 20-element vec4 TEMP array. M43 allocated scratch pairs 48–51
(scalar 96–103) despite ordinary live graph counts being much lower.
Host Machine incorrectly used TEMP[128] and did not enforce declared
size. M44 allocates scratch pairs 0–3, graph values 4–39, emits actual
rounded high-water size, and checks both the actual 80-scalar translator
bound and GXP declared register size, including SMP destinations.
The vertex interface output count byte matches public SDK-compiled
position+TEXCOORD fixtures (four position scalars + two per varying).
Host machine tests execute emitted vertex passthrough instructions and
inspect metadata, not just fragment scalar SSA.

GXM init now tests independent and dependent shader families separately
under both point and linear sampling, synthetic 32x32 target, asymmetric
RGBA/UV values, two dynamic input pairs and dependent fetch/predicate.
Real title oracle remains unchanged; parity failures emit first four
actual/expected RGBA values, max per-lane errors, diversity and mismatch
count. Probes release their temporary graph pipelines/targets.

Native upload cache prefers CDRAM for >=256 KiB mapped textures while
retaining USER fallback and bounded cache charges; up to 2 MiB padding
slack lives only in CDRAM. Expired weak owners with the same rounded
logical size are recycled only after preceding scene retirement.
`GPU NATIVE CACHE` reports physical USER/CDRAM, expiration and reuse.
CPU-visible assets/guest storage and EDRAM semantics remain untouched.

Next owner test: look for four GPU GRAPH ABI PROBE lines; point success
with linear failure indicates filtering/interpolation mismatch rather
than register ABI. If dependent probes pass but the title fails parity,
inspect actual/expected channels and emitted control/ALU profile (do not
disable correctness checking). If dependent_draws tracks attempts, move
next to the remaining scanout scene, color handoff and guest D3D work.
No emulator FPS is claimed from Linux host tests.

Linux validation against restored pinned ReXGlue toolchain: 291/291
runtime, 551/551 loader/graphics, 512 independent + 512 dependent
machine differential cases including vertex and TEMP bounds, 11 Python
codegen, 124584 ARM math, native memblock fixture all pass. Rebuilt
45 owner-private AOT objects and linked with 17 fail-closed unimplemented
imports. Device GXM execution remains to be verified by owner.

M44 packaging initially exposed a real segment-gap failure in VitaSDK:
RX LOAD ended at 0x81a7ff14 and RW LOAD started at 0x81a80000,
only 236 bytes apart, while vita-elf-create needed 2264 bytes for SCE
metadata. Pinned linker script supports __sce_headroom; build-probe now
sets --defsym=__sce_headroom=0x10000. The same 97 linked objects relinked
with RW at 0x81a90000, successful vita-elf-create/FSELF and VPK integrity.
Private VPK: 5637725 bytes, SHA256
6bb2adde4e9e9bf13c4d3cd8dd48343c1b000df763c8b34048df441a3a5748f4.
ARM EABI hard-float, TITLE_ID VRTP00001, ATTRIBUTE2=12, archive CRC passed.
An owner-private checksummed object cache now exists separately; when
the pinned executable, CLI/SDK, TOMLs, AOT transformation/compile and
ABI fingerprints match, reuse the 45 object files in a fresh local build
rather than regenerating. Never add this cache to git.


## M48 native readback and EDRAM plane architecture

See [M48_READBACK_AND_EDRAM_PLANES.md](M48_READBACK_AND_EDRAM_PLANES.md) for trace interpretation, device gate, exact uniform-plane metadata and resolve policy, pinned reference paths, and next emulator checks. Private exact and Preview4 AOT packages remain outside the repository.


## M49 resident targets and compressed EDRAM

See [M49_RESIDENT_TARGETS_AND_COMPRESSED_EDRAM.md](M49_RESIDENT_TARGETS_AND_COMPRESSED_EDRAM.md) for M48 device telemetry, retained GXM target lifetime, compressed EDRAM/mask semantics, zero-color depth elision, immutable seed textures, real-size slot certification and next log gates. Exact and Preview4 packages remain private.

## M50 D3D/audio cluster

See [M50_D3D_AUDIO_AND_RETIREMENT.md](M50_D3D_AUDIO_AND_RETIREMENT.md) for
M49 stage timings, prioritized work, verified D3D interception, safe fence
shortcuts, batched PCM/XMA assembly, state-only GPU barriers, exact
fallbacks, incremental rebuild commands and next owner log checks.

## M51 event-driven SDK blocker and exact native replay

See [M51_EVENT_DRIVEN_D3D_AND_NATIVE_REPLAY.md](M51_EVENT_DRIVEN_D3D_AND_NATIVE_REPLAY.md) for the M50 trace, guards, immutable cache rules, validation, rebuild and next emulator gates. No private AOT or assets in git.


## M52 continuation

M51 polling was successfully reduced but exact replay had no hits; the remaining
resolve and wait cost motivates an immutable physical projection boundary. Read
[M52_DEFERRED_PHYSICAL_RESOLVE_PROJECTOR.md](M52_DEFERRED_PHYSICAL_RESOLVE_PROJECTOR.md)
for scope, invariants, logs, fixture, and the next native resource dependency
step. Exact/Preview4 owner packages retain existing private AOT ABI.

## M53 continuation

The M52 trace confirms one accidental projection materialization per frame,
repeated graph parity despite successful flat comparisons, and newly primed
native color allocations. See
[M53_NATIVE_GENERATION_OWNERSHIP.md](M53_NATIVE_GENERATION_OWNERSHIP.md)
for native generation leases, validation, diagnostic counters and remaining
fences. Existing private AOT objects are reused; source-only PR.

## M54 continuation

M53's immutable GPU image ownership now extends into the physical EDRAM
backing and exact-layout rebind. The archive avoids otherwise eager CPU
color handoffs and defers native driver target destruction until the actual
in-flight scene retires. Read
[M54_PHYSICAL_NATIVE_COLOR_ARCHIVE.md](M54_PHYSICAL_NATIVE_COLOR_ARCHIVE.md)
for exact sample and padding contracts, Linux benchmarks, synchronization
references, remaining gates and new diagnostics. Owner testing paused;
continue architectural work without assuming a measured Vita speedup.

## M55 continuation

M54 Preview4 owner trace through frame 990: all dependent graph draws native,
zero CPU draws, internal 377 ms wall average, 203 ms explicit wait, 1726
physical projection materializations and 1733 native image CPU copies.
Tile-granular ownership, lazy plane restore, composed resolve fetch views and
address-free PM4 ordering now replace avoidable work while keeping real fences.
See [M55_TILE_OWNERSHIP_AND_LOGICAL_EVENTS.md](M55_TILE_OWNERSHIP_AND_LOGICAL_EVENTS.md)
for source index, host test figures, exactness contracts and next priority.

## M56 continuation
Read M56_MASKED_NATIVE_EDRAM_AND_HARDWARE_BENCH.md first. M55 title
trace through 1680 frames identifies 2.22 GB of CPU generation copies
and no retained physical projections despite no guest resolve byte
observers. M56 adds masked per-sample physical ownership, GXM graph
queue gated by distinct-output parity, hardware swizzle views with
separate gates and an auto-running asset-free device benchmark.
No actual emulator timing available in this environment. Preserve
private exact and Preview4 VPKs; source-only PR.

## M57 continuation

See [M57_COMPILED_MATERIALS_AND_FEEDBACK_GRAPH.md](M57_COMPILED_MATERIALS_AND_FEEDBACK_GRAPH.md).
Three high-level architectural clusters: compiled graph-material templates
with live generation rebinding, native ordinary D3D inline/ring
allocation and a real-GXM-gated fixed/graph producer-to-graph consumer
feedback queue. M55 remains the last supplied title trace. Host regression
passes and private ARM packages verified; no measured title speedup.

## M58 continuation — 2026-12-01
Read [M58_NATIVE_CHANNEL_AND_PHYSICAL_GRIDS.md](M58_NATIVE_CHANNEL_AND_PHYSICAL_GRIDS.md)
and [VITA_ARCHITECTURE_INDEX.md](VITA_ARCHITECTURE_INDEX.md).
Owner M57 trace shows all native rendering but sustained CPU copies and EDRAM
tile expansion despite effective material and D3D caches. M58 moves
channel permutations into emitted shaders and compatible physical grid
restores into shader sampling, with exact CPU/reference fallbacks and device
parity. Standalone benchmark includes actual 640x480 physical regrid with
forced expansion baseline and constrained memory run. PSP MIPS work is real
but current 64 MiB CDRAM cost exceeds observed title free CDRAM. Do not add
license bypass, game assets, AOT generated source or object binaries to PR.
Exact and Preview4 build ID VRTP00001; benchmark VRTB00001. See M58 decision
log for next measurements and failure investigation.

M58.1 supersedes initial M58 packages: late New Game trace exposes five-vertex
LINE_STRIP packet 0x00050083 and invalid-type retained textures. Both
handled with original synthetic PM4/texture regression fixtures; line
stroke raster edge rules approximate, background and crash still to be
verified in actual title. Use M58.1 exact by default; see M58 decision log.


## M59 — compact texture ingestion, byte leases and fused scanout

Read [M59_COMPACT_TEXTURE_INGEST_AND_FUSED_SCANOUT.md](M59_COMPACT_TEXTURE_INGEST_AND_FUSED_SCANOUT.md) first.
M58.1 trace confirmed 5466 EDRAM grid hits, 0 tile expansions and 0 actual
color restores, but failed all native grid/channel/feedback gates.
5300 generation copies / 4.08 GB, 2640 derived resolve views, native direct
scanout 0. Texture decodes increased 177 -> 667 in 30 frames, draw time
273.6ms in last window; owner still sees <1 FPS and loading flicker.
The movie CPU decoder remains unprofiled and opener codec unverified.

M59 native compact plane/BC payloads with exact per-format gates, GXM
mapped-pool binding, independent bytes flight retention and lazy component
views; stable RGBA fallback. Fused direct display resize and channel map,
superseded-cache-only projection cleanup, semantic live-byte equality,
RGBA decode fusion, sparse cadence hash and exact coarse/fine grid
diagnostics. Asset-free benchmark adds 640x480 source ingest/GXM draw
comparison. Source/test/docs only to PR; private AOT and game data remain
outside GitHub. Do not treat host timing as Vita FPS, or claim an actual
flicker/crash fix before owner test.

## M59.1 continuation — batched audio, trace-directed native compilation
See [M59.1_PROFILED_AOT_AUDIO_AND_GPU_PREVIEW.md](M59.1_PROFILED_AOT_AUDIO_AND_GPU_PREVIEW.md).
M59 pending changes found locally were committed first; the next changes
are M59.1. Latest owner log to 4,393 frames demonstrates major late
fallback/texture thrashing signal, not proven codec causality. Run exact
and Preview4 privately, preserve original-disc gate. Use the profile
compiler script to recompile only matched hot functions from new logs.


## M60 whole-AOT continuation

Read [M60_WHOLE_AOT_ARMV7_OPTIMIZER.md](M60_WHOLE_AOT_ARMV7_OPTIMIZER.md) first. All 45 owner-local AOT units compiled with preserved guest symbol inventories. No profile needed; new sparse dispatch and predecoded shader issue paths passed independent differentials. AOT TEXT grew ~4.69 MiB at -O2; test compact tier if memory/cache regresses. Latest M59.1 texture decode figures are cumulative, XMA decode was idle, and GPU waits still dominate a substantial fraction of wall. No console FPS or in-game model correctness claim.


## M61 texture streaming continuation

Read [M61_NATIVE_TEXTURE_STREAMING_AND_SYNTHETIC_REGRESSION.md](M61_NATIVE_TEXTURE_STREAMING_AND_SYNTHETIC_REGRESSION.md) first. Latest owner trace has 634 decodes/30 presents and 12 retained textures, usually linear RGBA8. Single-copy canonical cache uses exact transformed pixel equality; 720 synthetic requests now need just 24 decodes vs 720 old, at identical byte budget. Native NEON row ingest, full/mini shader fetch predecode, floating vertex specialization, vertex-major varying analysis, and mapped storage fix for 19 compact probes. Expanded scalar/NEON tests and asset-free GXM benchmark; no actual title FPS or new native shader gate claim.


## M62 continuation (2026-12-01)

Read [M62_AOT_WINDOWS_GXM_COMPLETION_AND_SHADER_PACKING.md](M62_AOT_WINDOWS_GXM_COMPLETION_AND_SHADER_PACKING.md) first. Whole-corpus checked RAM windows, three-slot fragment completion with hardware gate, native shader temporary packing and precise dependency cache. Latest M61 trace reaches 3750 presents; unsupported masked/blended geometry triggers CPU depth ownership and 2803 downstream depth rejects. Prioritize exact nonuniform depth seed/hybrid preservation, native geometry and scan-resistant cache. No M62 device FPS claim. Private binaries never committed.


## M63 continuation (2026-12-01)

Read [M63_MESH_DMA_CACHE_AND_DEPTH_RESTORATION.md](M63_MESH_DMA_CACHE_AND_DEPTH_RESTORATION.md) first. Corrected logged model DMA rejection at U16 halfword alignment; broadened whole-AOT memory windows; protected exact texture cache and bounded eviction history; native depth-only shader lowering, masked blends and gated sparse rectangle depth restoration; synthetic destination-layer probe. M62's later phase is native, not CPU raster: 40 decodes/present and repeated full GXM waits. No M63 device FPS or actual model/UI claim. Private binaries never committed.


## M67 continuation (2026-12-02)

Read [M67_FIXED_FLIGHTS_AND_PRIVATE_RECOVERY.md](M67_FIXED_FLIGHTS_AND_PRIVATE_RECOVERY.md). Source-only CI recovery restored pinned dependencies; private owner-local AOT rebuild uses the same generated inventory and M63 whole-corpus optimizations. Independent bounded fixed-to-fixed GXM flight streams and separate attachment-preservation startup gate. Host policy fixture and ARM compile check pass; no actual title FPS claim. Keep private AOT/SDK caches out of git.

## M75 continuation (2026-12-02)

Read [M75_HOT_AOT_VERTEX_WITNESS_AND_MOVIE_PLANES.md](M75_HOT_AOT_VERTEX_WITNESS_AND_MOVIE_PLANES.md). M74 owner trace confirms 1640/1641 native KickOff, but 860 scene waits, zero vertex cache hits and ~231 ms changing-frame renderer wall. M75 rebuilds the complete AOT ABI (hot countdown, exact indirect dispatch, atomic recursive critical section), caches actual vertex fetch witnesses, removes repeated shader code allocations and implements native NEON R8/RG8 row transport plus independent point/linear GXM gates. Full host suite and exact final renderer translation-unit regressions passed. The guest SFD decoder and player-model crash remain unresolved; no extra user asset preprocessing and no claim of title FPS improvement.

## M76 continuation (2026-12-02)

Read [M76_PARALLEL_VERTEX_PLANE_REUSE_AND_DRAW_RUNS.md](M76_PARALLEL_VERTEX_PLANE_REUSE_AND_DRAW_RUNS.md). Continues M75 with exact compact/expanded plane identity (no raw duplicate), whole-register definite-definition analysis, three-worker exact vertex witnesses, and bounded same-state ordered GXM draws behind a separate pixel parity gate. Host scalar and SIMDe regressions, real decoded 384-vertex replay, 24 changing cinematic-sized frame cache and overlapping reference draw-run fixture passed. The M75 AOT ABI is unchanged. Actual guest movie decode, GXM feedback waits and player-model failure still require dedicated native work. No actual title FPS claim. Keep private AOT and title content outside the source-only PR.


## M77 continuation (2026-12-02)

Read [M77_NATIVE_VERTEX_AND_CINEMATIC_HANDOFF.md](M77_NATIVE_VERTEX_AND_CINEMATIC_HANDOFF.md) first. The owner explicitly emphasizes major native subsystem replacement, not more cache-only increments; actual title pace is intolerable, and the previous crash was player model loading/rendering (e.g. Goku). Latest provided M76 trace stops at 589 frames before that crash: zero vertex replay hits, zero draw-run savings, 896 GPU scene waits, ~225 ms changing-frame renderer wall, 1772/1773 native KickOff. Native typed vertex plan handles dynamic bone palettes, predicates, control flow, full/mini fetch and paired shader writes; optional R+Square preplays the verified native cinematic and requests one normal Start on the observed guest opening read, subject to actual title acceptance; ordinary Square unchanged. ARM accelerated movie build adds real NEON/pthread FFmpeg tier, portable exact remains. True in-game movie lifecycle replacement and player-model crash remain unresolved. Avoid requiring another long user test. Keep private build cache outside Git and preserve exact/Preview4 modes.

## M78 continuation (2026-12-02)

Read [M78_NATIVE_D3D_SUBMISSION.md](M78_NATIVE_D3D_SUBMISSION.md). Six native SDK paths replace ordinary dirty state, masked register/float/fetch/special uploads, BeginVertices and DrawIndexedVertices packet construction. Owner-local differential compares complete original SDK device/command bytes across 6,144 executions; 809/809 full Linux renderer fixture including actual indexed DMA palette mesh, four AOT units rebuilt/audited, both private ARM packages verified. No latest title FPS or crash fix proof. The private M78 build checkpoint is compatible with the M78 runtime. Use source-only PR #1, follow the user priority of large native subsystem replacements; GXM feedback/scene fusion, hardware vertex/skin lowering and real SFD lifecycle replacement are still open.

## M79 continuation (2026-12-02)

Read [M79_NATIVE_CONTINUATIONS_AND_COLOR_PLANES.md](M79_NATIVE_CONTINUATIONS_AND_COLOR_PLANES.md) first. M78 trace shows four native state uploads 100% admitted, but whole Begin 0/1062; changing-frame renderer wall remains 171.7 ms (explicit waits only 3.4 ms). M79 uses original state/allocator prelude and native late draw packet continuation, lazy GXM planes, exact composition of grid/point views, and Preview4-only reduced cinematic fixed color producer. Keep all existing feedback certification gates and exact model/depth paths. No new title test or proven crash fix. Next: measure actual M79 admissions, investigate native GPU dependency chaining/scene fusion and direct hardware programmable vertex/palette execution; actual in-game SFD lifecycle remains unproven. Do not require lengthy owner tests for synthetic checks. Owner-private compatible 45-object cache separate from source-only PR.

## M80 continuation (2026-12-02)

Read [M80_FLAT_MEMORY_AND_SPEED8.md](M80_FLAT_MEMORY_AND_SPEED8.md) first.
The newer M79 log is the 10:43 file, 1,368 frames (not the 630-frame M78
10:20 file), native late Begin 3,283/3,283; compact fixed zero, 253 ms
changing-frame renderer wall. Flat tagged memory and all 45 rebuilt AOT
objects, Speed8 direct immutable neighborhood-source forwarding and
MSAA-aware 4x compact cinematic producer; explicit L+Square quick-skip /
R+Square native intro with bounded input and original guest ownership.
Native codec lifecycle and actual model crash still unproved; don't demand
another extended test. See fresh Wii-port research, concrete differential
receipts and rebuild directions in M80. Only source/tests/docs on PR #1;
private checkpoint has the new memory ABI.
