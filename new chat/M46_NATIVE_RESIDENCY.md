# M46 — color transport, state ownership, bulk texture preparation

## Latest evidence (owner M45 Preview4 traces)

Compare the same phases, not Vita3K's transient FPS indicator.
- M44 movie frame 120: wall 1697670us, submit 1124943us, scanout 184339us.
- M45 movie frame 120: wall 530558us, submit 225997us, scanout 11023us.
- M45 loading frame 240: wall 129449us, draw 69626us, resolve 47569us,
  scanout 8646us; frame 510: wall 364433us, draw 185692us, submit 28630us,
  resolve 5594us, scanout 34830us and wait 94905us, four new texture
  decodes per frame. Timers overlap; do not add them blindly.
- Extended M45 trace reaches frame 1170. 572 graph attempts, 480 successful
  real native graph draws; failures are repeated CPU sentinel 7f19e3a5
  (49/49 samples; GPU sentinel zero occurrences). Large nine-query
  stress probes passed point and linear (max 0 and 1 respectively).
  This strongly implicates surface synchronization, not universal
  inability of SGX to execute the graph. Later shader may still have
  other correctness errors. User reports intermittent black frames.
- No title allocation failure in these traces; not proof of gameplay
  correctness. Do not assume black sparse scanout samples mean every
  pixel black. At frame 1080 ~26.83MB heap in use, ~25.69MB USER free,
  ~88.87MB CDRAM free, not a license to exceed physical retail budgets.

## M46 architectural changes

1. **Explicit GPU readback and independent generation ownership.**
   Renderer tracks CPU-seeded vs GPU-authored color slots separately.
   Startup graph validation sees the CPU sentinel if a direct load
   is stale; this selects a persistent bounded GXM transfer path via
   sceGxmTransferCopy ABGR linear -> independent mapped staging buffer
   and sceGxmTransferFinish. Once selected, do NOT touch source pages
   before issuing the transfer. Vita3K protect_surface's read callback
   sets need_surface_sync; touching source after EndScene can set the
   flag without queuing a copy. check_for_surface only schedules a
   new GPU copy if the flag is false. Transfer-first is important.
   The first failed direct read may still fail transfer on that scene;
   retry system and oracle remain mandatory; never accept a sentinel.
   No further raw CPU read of GPU color before capture in transfer mode.
   Captures reuse immutable storage generation aliases as before.
   CPU-owned seeds don't issue unnecessary GPU readbacks. Scratch grows
   only to the largest required target, CDRAM preferred, USER fallback,
   releases before terminating GXM. GPU READBACK / GPU TRANSFER RECOVERY.
   The actual emulator test is required; do not assert all black frames
   fixed or transfer is faster on actual hardware. Extra copy costs
   may be justified for correct color ownership.
2. **Uniform plane ownership.** ReferenceTargetRenderer tracks only
   exhaustively proven uniform colors (initial state and full defined
   clears). Partial writes, raster, native metadata writes, adopted and
   archived color invalidate the tag conservatively. Same-color clears
   avoid rewriting color arrays; immutable captures reuse weak identity
   cache across identical clears and retain old snapshots. Native scenes
   seed known color via fixed GPU clear draw, rather than CPU color
   readback/copy -> uploaded texture -> restore quad. Depth remains
   independently valid, and nonuniform data takes the existing copy
   route. GPU HYBRID uniform_seeds counts avoided handoffs. Unchanged
   resolve now skips a second full guest-byte comparison/registration;
   the actual bytes still compared before skipping a guest write.
3. **Fused data preparation.** Xenos R8/RG8 decode uses one tiled address
   per up to eight adjacent texels (within a microtile and 16-byte
   interleave), exact endian XOR, table-driven channel replication and
   descriptor swizzle directly into final immutable RGBA. No intermediate
   linear image or separate full-image channel pass. Checked dimensions,
   endianness, packed offsets, odd tails and all swizzle lanes remain.
   No change to format semantics or unsupported texture policy.
   Host 640x480 tiled, endian 2, swizzle a88, 100 iterations:
     M45 R8 4270.9us -> M46 496.1us (8.6x)
     M45 RG8 4626.2us -> M46 614.5us (7.5x)
   Matching checksums cddcdcab and cf72700b. Host microbench only; M46
   Vita timing unknown. Reproducible fixture vita/tests/bench_texture_planes.cpp:
   after test-host.sh build, link with g++ -std=c++23 -O3 -pthread
   -I vita/include -I vita/tests vita/tests/bench_texture_planes.cpp
   out/vita/host-objects/*.cpp.o -o out/vita/bench-texture-planes
   (adapt VITA_TEST_OUT, include optional codec libs if enabled).
4. **Bulk shader register snapshots.** Existing Xenos constant bank is
   zero initialized, validity only transitions to true on store.
   Copy the requested float constant range and eight Boolean words
   directly as raw bytes instead of calling read_register for every
   component. API restricted to 0x4000–0x47ff and 0x4900–0x4907, preserving
   default bits, bounds and MMIO semantics. Both VS and PS benefit.
   Native vertex translation remains an outstanding separate task.

## Primary implementation references

- Pinned Vita3K renderer/src/vulkan/surface_cache.cpp:
  protect_surface, check_for_surface, perform_surface_sync.
- renderer/src/transfer.cpp handle_transfer_copy; renderer/src/sync.cpp
  finish waits both NOP and pending Vulkan request queue callback.
- modules/SceGxm/SceGxm.cpp sceGxmEndScene, sceGxmFinish,
  sceGxmTransferCopy, sceGxmTransferFinish.
- Pinned VitaSDK psp2/gxm.h transfer format ABGR, linear type and finish.
- ReXGlue existing Xenos tiled layout, Android port's texture paths
  and earlier source references in VITA_ARCHITECTURE_INDEX.md.
- vita/src/gxm_renderer.cpp, edram.cpp, xenos_fetch.cpp, gpu_ring.cpp,
  xenos_program.cpp and test_loader.cpp are the touched implementations.
  No title or Android source changes; private AOT object cache reused.

## Next validation

Test Preview4 first, then exact build if practical (fast_postfx.txt = 0).
Look for GPU READBACK transfer_mode, transfers, time_us, recovered;
GPU GRAPH PARITY mismatches and CPU sentinel counts; native graph draws
vs preview draws; uniform_seeds (expect large reduction in color_handoffs);
compare draw prep in movie vs later menus and resolve interval separately.
If first transfer fails but subsequent transfer-first ABI passes, preserve
that distinction. If all transfers still stale, isolate the emulator
surface-cache path with a fixed-color test and an independent destination;
don't loosen parity. Evaluate physical Vita separately.
Next larger architecture: GPU vertex compiler; persistent native texture
storage with compact raw/BC formats, deferred CPU materialization only
where guest read / oracle requires it; guest-memory dirty tracking and
ordered lazy EDRAM resolves; draw/fence batching without losing guest
event semantics. Keep texture/video reference data and graphics caches private.

## Build and verification checkpoint

- Linux loader regression: 707/707; runtime: 291/291.
- Native graph machine: 512 point + 512 linear differential cases and
  1024 wide fallback cases passed.
- ARMv7 hard-float exact and Preview4 VPKs compiled, linked and passed
  ZIP/CRC verification. Private AOT output not tracked in this repository.
- Vita3K/physical Vita performance and black-frame recovery unverified:
  the host reference tests do not exercise real GXM surface synchronization.
