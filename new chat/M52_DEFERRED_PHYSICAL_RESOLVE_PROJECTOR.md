# M52 — lazy physical resolve projection and independent depth journal

## Owner evidence (M51 trace, frame 642)

M51's event-driven blocker reduced the call count to 2,533 by frame 642
(664 cooperative waits, 622 wakes, zero fallback, all at caller site 2).
The native graph at 630 is 251/251 with zero CPU/preview fallback. Exact
native pass replay has no hits despite 250 captured generations. Frame
630 reports ~360ms wall, 224ms draw, 90ms submit, 175ms resolve and
187ms wait (90 waits per 30-frame interval). Timers overlap; the owner's
emulator caption is still largely below 1 FPS. Direct scanout logged
101 fresh / 529 repeated frames, not proof of correct display.
Color handoffs 958, target reuse 1021, metadata replays 568, depth-write-only
631. A full 640x480 resolve repeatedly targets macro-tile-aligned physical
buffers, alternating scanout addresses and a postprocessing surface.

## Architecture: physical bytes are an observable representation

ReXGlue's checked sparse memory seam and the A/C/E alias geometry allow a
resolved immutable RGBA image to be the authoritative representation of
a range of Xbox physical memory until a consumer actually needs tiled
bytes. Match only full macro-tiles of RGBA8 with exact width/height,
pitch, endian and compensated channel order. In all other cases use the
existing eager path. A matching texture fetch or scanout obtains the
immutable image without packing, reading or hashing the raw tiled range.
Full replacement of a deferred range discards its superseded image
without packing it. Partial/overlapping writes preserve exact bytes.
Capture still produces CPU pixels; this is **not** yet a zero-readback
native GPU lease or a fix for the remaining three waits/frame.

- guest_memory.cpp stores a bounded side registry keyed by GuestMemory;
  no instance layout or existing inline ABI changes. Null the existing
  accessible page data pointer for each of the three proven aliases,
  keeping the block identity, mapping and protection. Existing AOT
  inline fast-page tests take the normal checked slow path. Checked
  scalar access, raw read/write and mapping changes materialize once
  and restore all three pointers. Require entire physical backing to be
  verified with exactly those three aliases; reject partial overlaps,
  incomplete aliases, protection mismatch and unsupported ranges.
  Mapping presence uses the block, not the trapped data pointer.
  Registry bounded to four ranges/eight MiB; eviction, pressure and
  shutdown flush appropriately. Exact replacement does not count as
  eviction. Never publish a projection overlapping live PM4 ring,
  writeback or active indirect command storage. Scoped raw pointers
  must not survive guest/device work; ordinary generated access goes
  through checked load/store, vector raw operations, or MMIO helpers.
- gpu_ring.hpp/.cpp and xenos_fetch.hpp/.cpp carry exact projection
  eligibility/lookup. xenos_draw.cpp bypasses raw texture lookup only
  on an exact signature. edram.cpp retains existing fallback semantics,
  including transfer layout, color conversion, and CPU-observable
  guest bytes. Exact image canonicalization compares the entire RGBA
  payload, never a sparse hash. Logs GPU RESOLVE PROJECTION
  installed/replaced/materialized/hits/pending/bytes. Hits include
  validation and canonicalization, not only render consumers.
- edram.cpp and gxm_renderer.cpp let a bounded compact, lowered,
  color-disabled, alpha-free, depth-read-independent draw use the
  existing exact metadata journal without entering a native color
  scene. Uniform proofs still take precedence. Color remains valid,
  depth becomes CPU-owned; materialize only on a real depth consumer.
  More complex geometry, alpha and depth-tested draws stay native.
  GPU DEPTH JOURNAL elided reports the actual eligible subset, not the
  historic broad depth-write-only count.

## Verification and private build

Linux: loader 728/728, runtime 291/291, 512 independent and 512 dependent
native graph differential cases, 1024 wide-fallback cases; focused M52
fixture 492 checks. All four endian modes, two compensated R/B orders,
alias read/store, cross-page write, incompatible texture views, new
alias, protection, release, eviction, and color-independent deferred
depth are covered. A 160-resolve 640x480 host stress test avoided packing
159 superseded images (195,379,200 bytes of projection writes); one final
decode matched the reference exactly. This isolates CPU projection
work, not actual scene capture or Vita performance.

Both ARM packages rebuilt changed runtime objects using the unchanged
private AOT object set. Exact and Preview4 ZIP integrity passed. Existing
public source branch and private owner-derived objects/VPKs remain
separate. The Linux reference screenshot is synthetic, not game output.

## Next gate

Collect GPU RESOLVE PROJECTION and GPU DEPTH JOURNAL in matching movie
and title windows, alongside GPU STAGES, native graph, source scanout,
D3D blocker, memory and audio. If materialized almost every time, identify
the consuming CPU or incompatible fetch and its actual need for bytes.
If replacements/compatible hits climb but wall does not improve, make
native GXM resource generations the primary payload with a lazy CPU
view: fence individual producer/consumer dependencies, recycle only
retired slots, and avoid unconditional readback. Refer to the pinned
ReXGlue, VitaSDK and Vita3K sources linked in the architecture index
rather than porting Android's desktop rendering backend wholesale.
No claim yet that black frames, title bad_alloc, or measured FPS are fixed.
