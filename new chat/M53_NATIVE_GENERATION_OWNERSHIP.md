# M53 — native color generation ownership and graph certification

## What the M52 trace establishes

Owner log through frame 93: frame 90 recorded 180 deferred resolves installed,
88 replaced, 90 materialized, 178 hits, two pending and 221,184,000 bytes
materialized. Exactly one materialization per frame despite successful bypasses.
`GpuRing::swap_commands` was using a four-byte physical read as an address
validation test; that observation forced the whole Xbox tiled projection.
Frame 90 internal wall 507,201 µs, submit 209,809 µs, resolve 90,026 µs,
wait 104,980 µs. The graph path reached 30 native dependent draws, but real
flat inputs prevented diverse parity certification; repeated validation
consumed 5.94 seconds cumulatively. CPU draw count was zero. EDRAM archive
handoffs were 149; replay hits were zero. Newly primed native color slots
rose from 61 at frame 60 to 80 at frame 90. These timings are not emulator
FPS and the owner reports largely below one FPS.

## Changes and invariants

* `guest_memory.cpp` / `gpu_ring.cpp`: validate mapped address ranges without
  observing pixels. The ordered swap validates the full descriptor extent.
  Real CPU reads, writes, partial aliases and fences retain exact behavior.
  GuestMemory layout and local AOT ABI unchanged.
* `render_core.hpp` / `edram.cpp` / `gxm_renderer.cpp`: publish an immutable
  deferred texture with the actual native color backing and sample identity.
  A certified compatible full projection may publish before its producer
  retires; sampling on the ordered native path binds the generation directly.
  CPU reads materialize once, after producer completion, with retry on
  allocation failure. An incompatible backend retains the eager path.
  Optional folding must never force a lazy source to CPU speculatively.
  Unknown (unobserved) pixels cannot be assumed black or compared as equal.
* Native generation storage is pinned by the lazy read callback, alias and
  every consuming scene that binds it. Retirement, not cache eviction,
  releases the scene lease. Three primary slots plus two optional spill slots
  preferentially reuse retired storage; optional growth requires the free
  CDRAM budget to exceed the next allocation plus 16 MiB. Copy-on-write
  fallback preserves live exports. This is not an unlimited CDRAM cache.
* Direct scanout reads the retired strided native backing into the existing
  display destination without an intermediary full CPU image. This still
  has a CPU scaling/blit, not a true native GPU display transfer. Capture
  and real CPU observation retain synchronization.
* `native_graph.cpp`: on successful flat real-oracle comparisons, attempt
  a bounded deterministic diverse-input challenge. At most two attempts per
  program, two unique textures, 4 MiB, no folded texture queries, identical
  compiled GXP/constant/binding/viewport identity. Preserve texture alias
  identity. Require an independent interpreter oracle with diverse output.
  Restore the real production slot regardless of certification result.
  Success permits skipping routine redundant parity scenes; periodic real
  checks every 120 uses and mismatch/backoff remain. Failed synthetic probes
  do not disable a previously valid flat graph path. No title-specific pixel
  assets or shader words in the committed changes.

## Verification and owner log gates

Linux runtime suite 291/291; loader suite 732/732, with graph challenge tests.
Focused deferred projection fixture passes 510/510 checks and includes metadata-only swap construction,
native publish/fetch, one CPU read, exception retry, ownership and slot reuse.
Synthetic fixture is not a device benchmark. Exact and Preview4 ARM builds
reuse the owner-private unchanged generated AOT objects, not public CI inputs.

Collect these lines in the next Vita3K run:
- GPU RESOLVE PROJECTION: materialized/installed ratio should drop if the
  accidental swap observation was the main consumer.
- GPU NATIVE GENERATIONS: exported, pending_exports, cpu_copies, direct_scanout
  and aliases show actual transition from readback to native residency.
- GPU GRAPH CERTIFICATION: challenges, success, fail, and periodic parity.
- GPU SCANOUT DISPLAY: center and odd/even probes from final display data;
  source_observed=0 means source pixels were not read, not a black image.
- GPU FRAME: wall/submit/resolve/wait and remaining handoffs. Compare the same
  load/movie/title interval on exact vs Preview4, not isolated peak FPS.

## Next architecture gate

The pinned VitaSDK GXM API and Vita3K
`modules/SceGxm/SceGxm.cpp` / `renderer/src/sync.cpp` show that a global
finish is still expensive. The next native path needs generation-specific
producer/consumer retirement and safe resource ring reuse rather than global
finish, followed by reducing EDRAM archive handoffs and moving final scaling
to the GPU. Do not bypass actual PM4 waits or sample unretired CPU memory.
M53 does not claim double-digit FPS or a fixed intermittent-black issue.
