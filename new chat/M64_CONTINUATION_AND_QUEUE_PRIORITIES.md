# M64 continuation (2026-12-01)

M63 user reports continued severe slowdown, without a new identified M63 timing capture. Do not attribute the older supplied logs to M63. Latest identified M62 exact trace at frame 2430: wall 806630 us, draw 585325 us, submit 451930 us, resolve 169276 us, wait 95297 us; timing categories overlap. Zero CPU draws, 40 texture decodes/present in the late windows, 8706 notification fallbacks and 546 notification retirements. M63 has addressed cache admission and depth reconstruction; device results not established.

## M64.0 source change

`vita/src/xenos_draw.cpp`: search newest texture generations first; avoid moving the current MRU owning entry out of and back into the vector. Preserve all exact byte/semantic pixel comparisons, promotion, budget and eviction rules. Never use sampled ghost stamps as hit validity. Deterministic 100000-request synthetic cache lookup model (32 resident unique keys, eight hot keys and intermittent broad accesses) yielded 85027 hits with identical LRU order and hit/miss behavior. Candidate visits 2693583 oldest-first vs 1068251 newest-first. This measures model lookup work, not actual runtime or texture decode speed. Full C++/Vita build not run in this environment: direct git transport DNS failed and prior private build tree/toolchain are absent. Source retrieved and updated using GitHub connector.

## Next major architecture priorities

- Fixed GXM path: submit() drains at entry; scene() also drains before touching shared vertex/index streams and possible shader variant eviction. Existing graph queue cannot remove these dependencies. Allocate bounded per-flight vertex/index streams and retain actual bound pipelines/resources; ensure no reuse until certified retirement, including restore quad ranges. Measure real independent queue depth. Do not simply delete the drains.
- Distinguish render-target identity/depth hazards, actual producer-consumer feedback, stream/patch lifetime, texture cache reclamation and CPU observation. Instrument reasons before relaxing any synchronization. Preserve exact fallback on failed device parity gates.
- Start with independent fixed-to-fixed and fixed-to-graph submissions, then real feedback edges; certify distinct nonuniform RGBA, masked writes, depth and stencil, multiple scene sizes, resource recycling and fence behavior. Existing feedback probes failed; do not enable their unsafe paths.
- Compact texture probes in prior captures all fail, with black/alpha and quantization mismatches depending on capture. Keep compact native routes gated. Investigate independently from title layer disappearance; M63 layer oracle needs actual device results.
- Opening movie: separate decode, guest scheduling, texture ingest, PM4/GXM and display costs; no demonstrated codec bottleneck from unchanged XMA counters. Keep private title data and generated AOT out of GitHub.
- Target meaningful same-phase improvements and preserve exact mode as default; no claim of 30/60 FPS until device measurements.

Source-only PR #1, no merge, no private generated code or binary uploads. Hourly continuation is intended to pick up actual branch head and avoid duplicate changes.
