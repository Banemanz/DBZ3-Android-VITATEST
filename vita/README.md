# Vita experimental runtime

This target is independent of the Android build. It is an early native media installer and runtime for existing static
recompilation on a 32-bit ARMv7 host, not a playable game. The VPK
contains no game binary, generated game code, shader bytecode or assets.

## Status (M1–M4)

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
- Synthetic host tests and a cross-compiled, independently installable VPK.

## Build and test

Linux with GCC and Python 3:

```sh
bash tools/vita/test-host.sh
SANITIZE=1 bash tools/vita/test-host.sh
```

For the real SDK instruction context, not just a synthetic context:

```sh
git clone --depth 1 --branch v0.10.0 https://github.com/rexglue/rexglue-sdk.git /path/to/rexglue
git -C /path/to/rexglue submodule update --init --depth 1 thirdparty/simde thirdparty/libmspack
VITA_REXSDK=/path/to/rexglue bash tools/vita/test-host.sh
VITA_REXSDK=/path/to/rexglue VITASDK=/path/to/vitasdk bash tools/vita/build-probe.sh
```

The VitaSDK toolchain used for the initial cross-build was the hard-float
`sdk-snapshot-20261128.981.1` Linux bootstrap (GCC 15.2). CI pins its archive
checksum. The output is `out/vita/VitaRecompProbe.vpk`; the GitHub Actions
workflow builds and uploads it. No external game binaries or Android SDK are
needed. Omitting VITA_REXSDK builds a smaller stand-alone synthetic probe.
The VPK is intentionally not checked into the repository.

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
- KernelAbi is single-threaded. No process object, handles, waits/APCs,
  filesystem kernel calls, exception unwinding, XAM, or graphics yet.
  Memory APIs support the ordinary read-only/read-write cases and subset
  of guest heaps; unimplemented allocation flags fail rather than lying.
  The disc receipt is a local progress/version marker, not cryptographic
  proof of ownership or a DRM system. The exact executable hash is still
  checked at every startup.
- Mapping mutation and function table setup require all guest/render workers
  to be quiescent. The allocator is not yet a concurrent Xbox kernel heap.
  Partial decommit of a backing block does not release the allocation until
  all mappings into it disappear.
- The budget counts unique backing, not process RSS; page tables, alignment,
  native heap, executable, stacks, texture cache and CDRAM all need separate
  budgets. No assumption that the entire 512 MiB Xbox physical address space
  fits in available Vita application RAM.
- Raw atomic forms keep the upstream CAS-style semantics (not a faithful
  PPC reservation monitor). Native synchronization, timebase and thread
  lifecycle still need implementation and differential testing.
- VFP FPSCR mapping and SIMD shifts compile for ARMv7; floating-point edge
  cases and the full instruction corpus need device validation.
- No Xenos GPU emulation, no Vulkan/D3D renderer, and no fake success stubs.
  The graphics work follows successful CPU/runtime bring-up.

## Next milestones

1. Extend first-thread kernel services beyond M4. Implement the remaining
   import functions and all 12 variable objects, process/handle/synchronization
   and filesystem services. The local AOT object audit passes; link remains
   blocked by remaining imports and full runtime initialization.
2. Implement a bounded image/heap loader, native synchronization, clocks,
   filesystem, audio/input and explicit import dispatch for headless boot.
   Test original code only from the owner's local disc files.
3. Add the native GXM renderer beneath the verified Direct3D hook interface
   from `docs/renut/HOOKMAP_BUDOKAI.md`, with a synthetic render test first.
   Renut Vulkan/Plume is not assumed to run on Vita. Translate only the used
   shaders offline from the owner's local files and validate render-target
   and texture lifetimes; never ship original assets.
4. Target Vita native 960×544 at 60 Hz display output; keep simulation cadence
   independent of rendering and profile before promising 60 FPS. Effects
   such as bloom/specular highlights follow measured GPU and RAM budgets.

For reference, the fork's Renut hook census identifies 27 mapped hooks out of
29 in the source reference, and 108 unique shader containers for B3 (34 VS,
74 PS), of which the earlier frame capture exercised around 33. Use the
existing hook guards and extraction tools as references; do not bypass the
verification or bundle their output.
