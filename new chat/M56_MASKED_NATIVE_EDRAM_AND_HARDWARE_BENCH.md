# M56 — masked native EDRAM, GXM flight ownership, and actual Vita benchmark

## M55 evidence (owner-provided Preview4 trace, 2026-12-01)

At guest frame 1680: 5,817 native draws, zero CPU draws; 1,374/1,374
dependent graph submissions ran natively. 5,877 context finishes, 3,066
CPU copies of native generations (2,219,212,800 bytes), 1,444 color
handoffs/seed crossings, 1,680 physical color restores; zero retained
physical EDRAM projections, despite 3,360 deferred guest resolves,
3,357 replacements, 6,717 projection hits and **zero guest byte
materializations**. 1,375 derived channel views. Explicit GPU wait 119,644
us and rolling wall time 389,423 us over the last window; phases overlap.
Vita3K UI was reported much slower (~1400–2000 ms). 64,578 audio underruns,
no audio errors. Scanout log at this window has zero sparse-black even
and odd frames; this is not proof all black-screen regressions are fixed.
Guest RAM 264,482,816 bytes, reported free user 25,833,472 / CDRAM
55,836,672 bytes. A 30 fps budget is 33.33 ms on physical hardware;
neither Vita3K UI nor Linux host timing measures that budget.

## Changes / correctness invariants

- **Masked physical EDRAM projection.** Native representative color
  generations with partial 2x/4x sample/channel writes may retain a
  compact byte mask per logical pixel. The mask describes which RGBA
  lanes were written to all samples by the existing representative
  raster semantics; it does not claim hardware MSAA equivalence. Exact
  color layout can restore the immutable sample-zero source directly
  (full authoritative sample-zero image including preserved old
  pixels), but nonzero and averaged samples fall through to physical
  lane reconstruction when not fully covered. A masked raw read preserves
  the untouched channels of each physical sample, padding, and older
  underlying words. A newer exact-layout mask may replace an older
  one only if it covers all of the old mask, and a full write supersedes
  a partial one. Other partial overlaps materialize old tiles before
  editing ownership. Resident image + mask are charged to the existing
  8 MiB / four generation limit. Tests check lazy replacement, distinct
  per-sample words, alias and partial mutation.
- **Independent graph flight queue.** Up to three submitted native graph
  scenes use separate immutable mapped vertex streams, shared immutable
  texture backing leases and per-color generation fences. Fixed
  geometry remains serial. Patched programs and cache eviction remain
  fenced; same render target or sampling a pending producer drains the
  queue. No assumption about notification early completion. Runtime
  parity gate records two distinct graph inputs/UV streams, compares
  complete outputs with individually fenced baselines, and confirms
  an actual queued scene before enabling. Existing exact-input replay
  on an existing target can skip a pointless finish. New log:
  GPU GRAPH QUEUE enabled/peak/queued/hazard_waits/replay_waits_avoided.
  This is not yet a GPU-side dependent scene scheduler.
- **GPU texture-view swizzles.** Derived RGBA8 resolve/fetch views retain
  immutable weak source provenance beside their exact CPU fallback.
  Three hardware texture formats (R/B exchange, opaque alpha, combined)
  may bind the original native backing rather than convert/copy a
  full image. Each swizzle requires a real GXM nonuniform parity
  probe, otherwise existing CPU fallback. GPU NATIVE VIEW PROBE and
  GPU NATIVE VIEWS counters measure actual incidence.

## Native benchmark executable

Public asset-free VPK ID VRTB00001; no game AOT, disc, XEX, proprietary
texture or codec linked. Builds using existing pinned VitaSDK and
libvita2d:
```sh
VITASDK=/path/to/vitasdk VITA_GXM_SHADERS=/path/to/libvita2d \
 VITA_GPU_BENCHMARK=1 VITA_BUILD_OUT=out/vita/benchmark \
 VITA_BUILD_JOBS=4 VITA_HOT_OPT=3 tools/vita/build-probe.sh
```
Install and execute; writes ux0:data/vita-recomp-bench/benchmark.csv
and gxm.log, then exits. The trace records reported memory and clocks.
Three target resolutions (480x272, 640x480, 960x544), fixed texture
passes with 1/8/32 overdraw, generated independent and nine-query
dependent USSE shader stress, separately fenced vs queued distinct
render targets; final end-to-end PM4 -> Xenos fetch/draw -> EDRAM
resolve -> composite fixture, no display pacing in timed loops.
Seven timed samples after warming, median and maximum (nearest-rank
p95), terminal wait and wait counts. Fixed/graph results compare
output against CPU-authored input or independently fenced baseline;
PM4 checks 64 interior samples against the reference renderer.
Not all operations are isolated: serial recording includes the first
finish; terminal-wait time is not total GPU time. Program setup and
warm-up excluded. A failed parity case is **not** a valid performance
result. Record hardware clocks, model and emulator version/backend
alongside every result; no equivalence of Vita3K times to physical SGX.
Asset-free benchmark is useful for independent regression without the
owner's title; tests are not frame-rate guarantees.

## Reference index, checked source pins
- [Grarak/mh3-wii](https://github.com/Grarak/mh3-wii) 93f167caadb46a7bd83351d65068b43ca0949f6e:
  docs/optimizations/rendering/{scene-feedback,presentation,gpu-skinning,compiled-dispatch-materials,precomputed-draws}.md,
  threading/{render-thread,pipelined-draw}.md, assets/{compressed-textures,hardware-movie-decoding}.md,
  system/native-audio.md. Ownership by GPU producer revision, queue slots
  retained to actual completion, three pending flips, direct native
  material/geometry pipeline, offline assets. This is an architectural
  reference, not borrowed game code.
- [NDRWhun/NFS3VITA](https://github.com/NDRWhun/NFS3VITA) 0395fbbbb5bdc025c4ce9af6d2b37634a7ba23d3:
  src/platform/gxm/gxm_device.cpp, src/platform/perf.cpp. Native
  backend and profiling of high-level code replacement.
- [Grarak/psp2-tooling](https://github.com/Grarak/psp2-tooling)
  3f24c15711930195194b1719953422e28b1a1e1b:
  profile/sampler, profile/psp2prof.py, razor/rzlv.py, razor/recorder.
  Actual hardware counters, GPU jobs, and CPU samples. Retail devkit
  conversion is invasive and has strict firmware requirements; not
  necessary for public benchmark, do not install it automatically.
- [Vita3K](https://github.com/Vita3K/Vita3K)
  ba1e77e529da011638e421e5093e61e10361a08a:
  modules/SceGxm/SceGxm.cpp sceGxmBeginScene/EndScene/Finish,
  renderer/src/vulkan/gxm_to_vulkan.cpp switch translate_swizzle4.
  Explicit source inspection supports resource lifetime and texture
  component mapping; runtime gate is the authority. Current binary
  downloaded but loader requires Qt 6.11 and glibc 2.43 (host Qt 6.8,
  Debian 13). Older release 4052 AppImage extracted; Qt only bundles
  xcb and this isolated host lacks usable X display; Xorg failed to
  establish listening sockets, no Vulkan ICD. No successful emulator
  execution in this environment. Do not invent measured Vita timings.
- [DuskOnVita](https://github.com/NathanKneT/DuskOnVita) public README
  reports native resident geometry and physical device benchmarks.
- No confirmed performant 360-to-Vita ReXGlue/XenonRecomp derivative
  found; Wii/GC and PC static recomp ports are not 360 translations.

## Next steps
First capture a single native benchmark log on the owner's Vita3K (and
physical Vita if voluntarily available), compare regression parity and
timings per stage; then use the M56 trace counters on game. If GPU graph
queue rarely actually queues, prioritize **dependent** GPU resource
barriers, not a larger queue. Audit scene feedback at D3D hook level:
classify repeated resolves/postFX and substitute native, premapped
passes; keep exact original guest effects as oracle. Move CPU skinning,
vertex assembly, texture conversion at load time, and XMA mixer to
natively profiled subsystems, avoiding title-specific shortcuts that
hide bugs. Admission/reuse and frame packet retention before asynchronous
display; no uncontrolled queue growth given memory budget.
