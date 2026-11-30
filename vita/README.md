# Vita experimental runtime

This target is independent of the Android build. It is a diagnostic app for
porting an existing static recompilation to a 32-bit ARMv7 host, not a playable
game. It contains no game binary, generated game code, shader bytecode or assets.

## Status (M0/M1)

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
- Synthetic host tests and a cross-compiled, asset-free Vita VPK.

## Build and test

Linux with GCC and Python 3:

```sh
bash tools/vita/test-host.sh
SANITIZE=1 bash tools/vita/test-host.sh
```

For the real SDK instruction context, not just a synthetic context:

```sh
git clone --depth 1 --branch v0.10.0 https://github.com/rexglue/rexglue-sdk.git /path/to/rexglue
git -C /path/to/rexglue submodule update --init --depth 1 thirdparty/simde
VITA_REXSDK=/path/to/rexglue bash tools/vita/test-host.sh
VITA_REXSDK=/path/to/rexglue VITASDK=/path/to/vitasdk bash tools/vita/build-probe.sh
```

The VitaSDK toolchain used for the initial cross-build was the hard-float
`sdk-snapshot-20261128.981.1` Linux bootstrap (GCC 15.2). CI pins its archive
checksum. The output is `out/vita/VitaRecompProbe.vpk`; the GitHub Actions
workflow builds and uploads it. No external game binaries or Android SDK are
needed. Omitting VITA_REXSDK builds a smaller stand-alone synthetic probe.
The VPK is intentionally not checked into the repository.

On a homebrew-enabled Vita, start the probe, wait for the green or red
screen, press Cross/Start to exit (or wait ~20 seconds). Amber means the
log could not be saved. Retrieve `ux0:data/vita-recomp-probe/probe.log`.
The log includes pointer size, per-check results, timing of a fixed memory
workload and backing/metadata usage. Screen color just exercises display and
input, **not GXM 3D**. No gameplay, rendering-rate, or hardware stability
claims are made from cross-compilation alone.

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
Vita-specific generated-PCH host-services layer, imports and kernel runtime
before a complete executable can link. Do not build that overlay using the
unchanged Android CMake.

## Runtime contract / known limitations

- `base` in generated functions is an opaque execution token; direct
  `base + guest_address` anywhere in hooks, SDK or Renut must be migrated.
  The current adapter audits generated C++ only, not external SDK/hook files.
  `raw_read/write` pointers become invalid when their final backing is freed.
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

1. Execute synthetic codegen-produced PPC functions with the real SDK
   context and audit an owner-generated US core. Replace remaining PCH
   services and inventory actual imported Xbox kernel/XAM APIs.
2. Implement a bounded image/heap loader, native synchronization, clocks,
   filesystem, audio/input and explicit import dispatch for headless boot.
   Test original code only from the owner's local disc files.
3. Add the native GXM renderer beneath the verified Direct3D hook interface
   from `docs/renut/HOOKMAP_BUDOKAI.md`, with a synthetic render test first.
   Renut Vulkan/Plume is not assumed to run on Vita. Translate only the used
   shaders offline from the owner's local files and validate render-target
   and texture lifetimes; never ship original assets.
4. Profile real hardware at conservative dynamic resolutions, preserve the
   original simulation cadence, and add effects with measured GPU budgets.

For reference, the fork's Renut hook census identifies 27 mapped hooks out of
29 in the source reference, and 108 unique shader containers for B3 (34 VS,
74 PS), of which the earlier frame capture exercised around 33. Use the
existing hook guards and extraction tools as references; do not bypass the
verification or bundle their output.
