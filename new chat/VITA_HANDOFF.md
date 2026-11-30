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
