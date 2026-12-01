# M51 — event-driven SDK blocker, exact native render-pass replay

## Evidence (M50 owner trace)

Frame 982: 503,876 SDK CBlocker calls, 991/1974 completed-fence shortcuts,
2425 begin, 1966 resolve, 2952 kickoff, 11763 inline calls and 509225
kernel imports. No high-level Draw hook calls were observed; the ring
continues to be the authoritative draw boundary. The six known return
sites are counted separately from other sites. Do not bypass an
unverified SDK caller or assume that guest completion follows CPU time.

By frame 960 direct scanout counted 187 fresh presentations and 773
repeats. Later windows (600–960) logged about 263–283 ms/frame wall and
195–218 ms explicit wait (approximately three waits/frame); movie windows
510–570 logged about 616–644 ms wall. Stage timers overlap. These numbers
are not the emulator caption's frame time. Native graph draws reached
576/576 with no reported software/preview draws; 202 decode count
stagnated. Repeated frames and nonblack sampled source are evidence of
activity, not proof of a correctly rendered title/menu or game progress.
Audio underruns exceeded 35k; do not infer decoder slowness from that
counter alone. M50 is not yet a viable playable build.

## Architectural pass

* Verified SDK CBlocker::Block entry (role 10, already intercepted by
  M50's private generated objects) replaces its ordinary tag, owner and
  SDK tick checks with bounded native operations. Disabled device flag,
  tag refresh, matching-owner timestamp refresh and unsigned wrap are
  preserved. Timeout/recovery and faults return to the original AOT
  body. No completion tags or MMIO registers are fabricated.
* After three identical observed states at one of six verified
  callers, a guest thread may cooperatively wait up to 1 ms, waking
  when ring pointers, present count or completion record change.
  Scheduler pumps real device work and other guest threads, with
  guest global lock/raised IRQL guards. Reevaluate the original SDK
  condition after waking; never replace the caller's fence predicate.
* Native pass replay: full graph descriptor (exact shader bytes,
  constants, vertices, viewport, filter/address, immutable texture
  identities) or compact fixed geometry and all render state. Fixed
  pass must have proven full overwrite or a known uniform seed,
  no programmable draw or depth/stencil dependency/write, no CPU seed
  or inline texture. No sampled-frame heuristic grants a cache hit.
  Weak texture ownership avoids keeping input generations alive.
* One graph and one fixed native output maximum, each ≤2 MiB color
  allocation; captured CPU image can be reused too (up to one
  corresponding color snapshot per pass). Store only finished/valid
  generations; GXM slot pin prevents writes to the retained generation.
  A recycled target may prefer the exact cached native allocation if
  its size matches. All other work falls back to the original renderer;
  memory trim clears entries. Graph parity failures clear the graph
  entry, and every 120th program use forces a real parity submission.
  Unverified flat graph output may replay only the identical previously
  accepted packet. CPU-visible resolves, render dependencies, and
  guest memory writes are not elided based on a replay hit.

## Source and verification

- `vita/include/vita_recomp/d3d_blocker.hpp` portable SDK rules,
  `vita/src/local_aot.cpp` hook and scheduler wait.
- `vita/include/vita_recomp/native_replay.hpp` immutable keys,
  `vita/src/gxm_renderer.cpp` target storage lifetime and replay.
- `vita/tests/test_native_replay.cpp`: 35 focused checks, includes
  disabled, completion change, owner refresh, timeout and unsigned
  rollover, malformed pointers, exact graph/fixed keys, texture
  expiry, viewport/constant/address/filter mutations and depth
  rejection. Synthetic reference panels: point, identical cached
  reference, changed linear sampler. This does not execute GXM.
- `tools/vita/test-host.sh` now runs this fixture in the normal suite.
- Source-only branch and private owner inputs are kept separate.
  M51 links the same M50 nine private D3D-hook objects; rebuild only
  changed runtime TUs against pinned M50 ABI. Both exact and Preview4
  retain the prior VitaSDK segment headroom and package metadata.

## Next test and decision gate

Capture `D3D BLOCKER native= waits= wakes= fallback= sites=`, plus
`GPU PASS REPLAY graph= fixed= captures= pinned=`, `GPU STAGES`,
`GPU SCANOUT DIRECT`, audio, and memory. Compare at matching loading,
movie, title windows. If blocker fallbacks spike or time increases
without progress, scope waits by per-site counters. A zero replay hit
count means the apparent repeats are across changing inputs or target
residency: inspect generation identity/actual content and GPU
retirement, not merely display repeated count. If hits climb but
wall stays high, instrument residual resolve/readback/packing and
move immutable GPU→GPU consumers onto the native residency graph,
keeping memory-observed surfaces exact. Audio async should follow
measured decode cost and immutable transport ownership, not speculative
threading or guest-memory access across workers.

The high-level goal is still native GPU resource/vertex shader
translation and reducing synchronization, with verified SDK
semantics. Do not infer hardware performance from host tests or
pretend M51 resolves all black screens or bad_alloc without owner
testing.
