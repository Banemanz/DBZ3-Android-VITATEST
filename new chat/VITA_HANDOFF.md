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
