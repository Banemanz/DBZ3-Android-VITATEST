#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT="${VITA_TEST_OUT:-out/vita}"
mkdir -p "$OUT"
CXX="${CXX:-g++}"
FLAGS=(-pthread -Wall -Wextra -Wpedantic -Werror -I vita/include -I vita/tests -isystem vita/third_party/open-shacccg)
EXTRA_SOURCES=()
if [[ -n "${VITA_REXSDK:-}" ]]; then
    python3 tools/vita/audit-pm4.py "$VITA_REXSDK"
    python3 tools/vita/prepare_sdk_headers.py "$VITA_REXSDK" "$OUT/sdk-headers"
    test -f "$VITA_REXSDK/thirdparty/simde/simde/x86/sse2.h"
    python3 tools/vita/prepare_test_pch.py "$VITA_REXSDK" "$OUT/fixture_pch.h"
    EXTRA_SOURCES=(vita/tests/real_pch_fixture.cpp vita/src/kernel_exports.cpp)
    FLAGS+=(-I "$OUT" -std=c++23 -DVITA_RECOMP_REAL_CONTEXT -isystem "$OUT/sdk-headers" -isystem "$VITA_REXSDK/thirdparty/simde")
else
    FLAGS+=(-std=c++23)
fi
CODEC_LIBS=()
if [[ -n "${VITA_XMA_FFMPEG:-}" ]]; then
    ff="$VITA_XMA_FFMPEG"
    test -f "$ff/libavcodec/libavcodec.a"
    test -f "$ff/libavutil/libavutil.a"
    "$CXX" -std=c++17 -O2 -ffp-contract=off -frounding-math -Wno-deprecated-declarations -I vita/include -isystem "$ff" -isystem "$ff/src" \
      -c vita/src/xma_codec.cpp -o "$OUT/xma-codec.o"
    FLAGS+=(-DVITA_RECOMP_XMA_CODEC)
    CODEC_LIBS=("$OUT/xma-codec.o" "$ff/libavcodec/libavcodec.a" "$ff/libavutil/libavutil.a" -lm)
fi
if [[ "${SANITIZE:-0}" == 1 ]]; then
    FLAGS+=(-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie)
else
    FLAGS+=(-O2)
fi
COMMON=(vita/src/guest_memory.cpp vita/src/kernel_memory.cpp vita/src/gpu_ring.cpp vita/src/guest_scheduler.cpp vita/src/kernel_deferred.cpp vita/src/audio_transport.cpp vita/src/xma_device.cpp vita/src/kernel_hash.cpp vita/src/kernel_abi.cpp vita/src/kernel_objects.cpp vita/src/save_file.cpp vita/src/kernel_pool.cpp vita/src/platform_abi.cpp vita/src/kernel_content.cpp vita/src/kernel_module.cpp vita/src/kernel_rtl.cpp vita/src/kernel_format.cpp vita/src/disc_io.cpp vita/src/image_loader.cpp vita/src/xex_layout.cpp vita/src/data_check.cpp vita/src/media_install.cpp vita/src/movie_install.cpp vita/src/screen.cpp vita/src/render_core.cpp vita/src/graphics_device.cpp vita/src/xenos_fetch.cpp vita/src/xenos_shader.cpp vita/src/xenos_program.cpp vita/src/native_lower.cpp vita/src/native_graph.cpp vita/third_party/open-shacccg/usse/usse.cpp vita/third_party/open-shacccg/gxp/gxp_writer.cpp vita/third_party/open-shacccg/gxp/gxp_reader.cpp vita/src/xenos_draw.cpp vita/src/edram.cpp)
JOBS="${VITA_TEST_JOBS:-1}"
[[ "$JOBS" =~ ^[1-9][0-9]*$ ]] && (( JOBS <= 16 )) || { echo "Invalid VITA_TEST_JOBS" >&2; exit 1; }
mkdir -p "$OUT/host-objects"
OBJECTS=()
HOT_OPT="${VITA_HOT_OPT:-2}"
[[ "$HOT_OPT" == 2 || "$HOT_OPT" == 3 ]] || { echo "VITA_HOT_OPT must be 2 or 3" >&2; exit 1; }
PIDS=()
drain() {
    local failed=0 p
    for p in "${PIDS[@]}"; do wait "$p" || failed=1; done
    PIDS=()
    (( failed == 0 )) || { echo "Host object compilation failed" >&2; exit 1; }
}
for src in "${COMMON[@]}"; do
    obj="$OUT/host-objects/$(basename "$src").o"
    OBJECTS+=("$obj")
    HOT_FLAGS=()
    case "$src" in vita/third_party/open-shacccg/*) HOT_FLAGS=(-Wno-misleading-indentation);; esac
    case "$(basename "$src")" in
        render_core.cpp|xenos_program.cpp|native_lower.cpp|native_graph.cpp|edram.cpp|xenos_draw.cpp|xenos_fetch.cpp|graphics_device.cpp|gxm_renderer.cpp)
            HOT_FLAGS=(-O"$HOT_OPT");;
    esac
    # Retain the vendored USSE warning exemption under sanitizers; only remove hot optimization overrides.
    if [[ "${SANITIZE:-0}" == 1 && "$src" != vita/third_party/open-shacccg/* ]]; then HOT_FLAGS=(); fi
    "$CXX" "${FLAGS[@]}" "${HOT_FLAGS[@]}" -c "$src" -o "$obj" &
    PIDS+=("$!")
    if (( ${#PIDS[@]} >= JOBS )); then drain; fi
done
drain
"$CXX" "${FLAGS[@]}" "${OBJECTS[@]}" vita/tests/self_test.cpp "${EXTRA_SOURCES[@]}" vita/tests/host_main.cpp "${CODEC_LIBS[@]}" -o "$OUT/host-probe"
# Flat translation ownership/permission/deferred alias regression.
"$CXX" "${FLAGS[@]}" "$OUT/host-objects/guest_memory.cpp.o" vita/tests/test_flat_memory.cpp -o "$OUT/test-flat-memory"
"$OUT/test-flat-memory"
"$OUT/host-probe"
"$CXX" "${FLAGS[@]}" "${OBJECTS[@]}" vita/tests/test_loader.cpp "${CODEC_LIBS[@]}" -o "$OUT/host-loader"
"$OUT/host-loader" "$OUT/host-import-screen.ppm"
"$CXX" "${FLAGS[@]}" "${OBJECTS[@]}" vita/tests/test_native_graph_machine.cpp "${CODEC_LIBS[@]}" -o "$OUT/test-native-graph-machine"
"$OUT/test-native-graph-machine"
"$CXX" "${FLAGS[@]}" "${OBJECTS[@]}" vita/tests/test_native_replay.cpp "${CODEC_LIBS[@]}" -o "$OUT/test-native-replay"
"$OUT/test-native-replay" "$OUT/native-replay.ppm"
"$CXX" "${FLAGS[@]}" "${OBJECTS[@]}" vita/tests/test_deferred_resolves.cpp "${CODEC_LIBS[@]}" -o "$OUT/test-deferred-resolves"
"$OUT/test-deferred-resolves" "$OUT/projection.ppm"
"$CXX" "${FLAGS[@]}" vita/tests/test_scanout_mailbox.cpp -o "$OUT/test-scanout-mailbox"
"$CXX" "${FLAGS[@]}" "${OBJECTS[@]}" vita/tests/test_compact_compositor.cpp "${CODEC_LIBS[@]}" -o "$OUT/test-compact-compositor"
"$OUT/test-compact-compositor" "$OUT/compact-compositor.ppm"
"$OUT/test-scanout-mailbox"
"$CXX" "${FLAGS[@]}" "${OBJECTS[@]}" vita/tests/test_d3d_ring.cpp "${CODEC_LIBS[@]}" -o "$OUT/test-d3d-ring"
"$OUT/test-d3d-ring"
"$CXX" "${FLAGS[@]}" "${OBJECTS[@]}" vita/tests/test_d3d_native_submit.cpp "${CODEC_LIBS[@]}" -o "$OUT/test-d3d-native-submit"
"$OUT/test-d3d-native-submit"
# Optional exact resolve-fixture replay through the ARM NEON code using
# the pinned ReXGlue SIMDe headers on an ordinary x86 Linux host.
if [[ "${VITA_TEST_SIMDE_NEON:-0}" == 1 ]]; then
    : "${VITA_REXSDK:?SIMDe NEON fixture needs ReXGlue SDK}"
    "$CXX" "${FLAGS[@]}" -DVITA_RECOMP_TEST_NEON -c vita/src/edram.cpp -o "$OUT/edram-neon.o"
    NEON_OBJECTS=()
    for obj in "${OBJECTS[@]}"; do
        if [[ "$obj" == */edram.cpp.o ]]; then NEON_OBJECTS+=("$OUT/edram-neon.o")
        else NEON_OBJECTS+=("$obj"); fi
    done
    "$CXX" "${FLAGS[@]}" "${NEON_OBJECTS[@]}" vita/tests/test_loader.cpp "${CODEC_LIBS[@]}" -o "$OUT/host-loader-neon"
    "$OUT/host-loader-neon" "$OUT/host-neon-screen.ppm"
fi
# Whole-AOT runtime dispatch: compare dense/sparse exact addresses, holes,
# root boundaries, unaligned targets and transactional install/extend.
"$CXX" "${FLAGS[@]}" vita/tests/test_dispatch_index.cpp vita/src/guest_memory.cpp -o "$OUT/test-dispatch-index"
"$OUT/test-dispatch-index"
"$CXX" "${FLAGS[@]}" vita/tests/test_global_lock.cpp -o "$OUT/test-global-lock"
"$OUT/test-global-lock"
# Decode vertex/fragment ALU operands once; compare bitwise against
# dynamic issue decoding for diverse source/relative address encodings.
"$CXX" "${FLAGS[@]}" "${OBJECTS[@]}" vita/tests/test_shader_issues.cpp "${CODEC_LIBS[@]}" -o "$OUT/test-shader-issues"
# The native vector ALU and cinematic integer SIMD paths are compiled
# through SIMDe on Linux so exceptional operands exercise the exact fallback.
if [[ -n "${VITA_REXSDK:-}" ]]; then
    "$CXX" "${FLAGS[@]}" -DVITA_RECOMP_TEST_NEON -ffp-contract=off -c vita/src/xenos_program.cpp -o "$OUT/xenos-program-neon.o"
    SHADER_NEON_OBJECTS=()
    for obj in "${OBJECTS[@]}"; do
        if [[ "$obj" == */xenos_program.cpp.o ]]; then SHADER_NEON_OBJECTS+=("$OUT/xenos-program-neon.o")
        else SHADER_NEON_OBJECTS+=("$obj"); fi
    done
    "$CXX" "${FLAGS[@]}" "${SHADER_NEON_OBJECTS[@]}" vita/tests/test_shader_issues.cpp "${CODEC_LIBS[@]}" -o "$OUT/test-shader-issues-neon"
    "$OUT/test-shader-issues-neon"
    "$CXX" "${FLAGS[@]}" -DVITA_RECOMP_TEST_NEON vita/tests/test_movie_pixels.cpp -o "$OUT/test-movie-pixels"
else
    "$CXX" "${FLAGS[@]}" vita/tests/test_movie_pixels.cpp -o "$OUT/test-movie-pixels"
fi
"$OUT/test-movie-pixels"
"$CXX" "${FLAGS[@]}" vita/tests/test_native_vertex_cache.cpp -o "$OUT/test-native-vertex-cache"
"$OUT/test-native-vertex-cache"
"$OUT/test-shader-issues"
"$CXX" "${FLAGS[@]}" "${OBJECTS[@]}" vita/tests/test_native_vertex_plan.cpp "${CODEC_LIBS[@]}" -o "$OUT/test-native-vertex-plan"
"$OUT/test-native-vertex-plan"
if [[ -n "${VITA_REXSDK:-}" ]]; then
    "$CXX" "${FLAGS[@]}" "${SHADER_NEON_OBJECTS[@]}" vita/tests/test_native_vertex_plan.cpp "${CODEC_LIBS[@]}" -o "$OUT/test-native-vertex-plan-neon"
    "$OUT/test-native-vertex-plan-neon"
fi
"$CXX" "${FLAGS[@]}" vita/tests/test_native_opening.cpp -o "$OUT/test-native-opening"
"$CXX" "${FLAGS[@]}" vita/tests/test_native_movie_lifecycle.cpp -o "$OUT/test-native-movie-lifecycle"
"$OUT/test-native-movie-lifecycle"
"$OUT/test-native-opening"
# Stress the exact texture-cache working set in the bridge, plus the
# independent scalar oracle. Exercise the Cortex-A9 NEON row implementation
# via SIMDe even when the test host has no ARM hardware.
"$CXX" "${FLAGS[@]}" "${OBJECTS[@]}" vita/tests/test_texture_streaming.cpp "${CODEC_LIBS[@]}" -o "$OUT/test-texture-streaming"
"$OUT/test-texture-streaming"
if [[ -n "${VITA_REXSDK:-}" ]]; then
    "$CXX" "${FLAGS[@]}" -DVITA_RECOMP_TEST_NEON -c vita/src/xenos_fetch.cpp -o "$OUT/xenos-fetch-neon.o"
    FETCH_NEON_OBJECTS=()
    for obj in "${OBJECTS[@]}"; do
        if [[ "$obj" == */xenos_fetch.cpp.o ]]; then FETCH_NEON_OBJECTS+=("$OUT/xenos-fetch-neon.o")
        else FETCH_NEON_OBJECTS+=("$obj"); fi
    done
    "$CXX" "${FLAGS[@]}" "${FETCH_NEON_OBJECTS[@]}" vita/tests/test_texture_streaming.cpp "${CODEC_LIBS[@]}" -o "$OUT/test-texture-streaming-neon"
    "$OUT/test-texture-streaming-neon"
fi
# AOT checked single-page windows and the independent completion state machine.
"$CXX" "${FLAGS[@]}" vita/tests/test_aot_windows.cpp vita/src/guest_memory.cpp -o "$OUT/test-aot-windows"
"$OUT/test-aot-windows"
# Whole-AOT native memory loops and immutable movie read-ahead.
"$CXX" "${FLAGS[@]}" vita/tests/test_aot_bulk.cpp vita/src/guest_memory.cpp vita/src/disc_io.cpp -o "$OUT/test-aot-bulk"
"$OUT/test-aot-bulk" "$OUT/synthetic-read-ahead.tmp"
# Bulk PM4 packet/mesh-index ingestion parity, with no title assets.
"$CXX" "${FLAGS[@]}" vita/tests/test_pm4_ingest.cpp -o "$OUT/test-pm4-ingest"
"$OUT/test-pm4-ingest"
# Bounded independent fixed-flight allocation and admission policy.
"$CXX" "${FLAGS[@]}" vita/tests/test_fixed_flight.cpp -o "$OUT/test-fixed-flight"
"$CXX" "${FLAGS[@]}" "${OBJECTS[@]}" vita/tests/test_fixed_preserve.cpp "${CODEC_LIBS[@]}" -o "$OUT/test-fixed-preserve"
"$OUT/test-fixed-preserve"
"$OUT/test-fixed-flight"
python3 -m unittest discover -s vita/tests -p 'test_*.py' -v

"$CXX" "${FLAGS[@]}" -Droundevenf=vita_test_roundevenf -c vita/src/armv7_math.cpp -o "$OUT/armv7-math.o"
"$CXX" "${FLAGS[@]}" vita/tests/test_armv7_math.cpp "$OUT/armv7-math.o" -o "$OUT/test-armv7-math"
"$OUT/test-armv7-math"

# Compile the native memblock branch with a bounded host syscall shim.
# Denying newlib's memalign catches regressions back to small heap chunks.
"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -D__vita__ \
    -I vita/tests/native_memory_fixture -I vita/include \
    vita/src/guest_memory.cpp vita/tests/test_native_backing.cpp \
    -Wl,--wrap=memalign -o "$OUT/test-native-backing"
"$OUT/test-native-backing"

# XMA PCM conversion: scalar + synthetic NEON parity (no private audio).
XMA_PCM_FLAGS=()
if [[ -n "${VITA_REXSDK:-}" ]]; then
    XMA_PCM_FLAGS=(-DVITA_RECOMP_TEST_NEON -isystem "$VITA_REXSDK/thirdparty/simde")
fi
"$CXX" "${FLAGS[@]}" "${XMA_PCM_FLAGS[@]}" -ffp-contract=off -frounding-math vita/tests/test_xma_pcm.cpp -o "$OUT/test-xma-pcm"
"$OUT/test-xma-pcm"
"$CXX" "${FLAGS[@]}" -ffp-contract=off "${OBJECTS[@]}" vita/tests/test_audio_fastpaths.cpp "${CODEC_LIBS[@]}" -o "$OUT/test-audio-fastpaths"
"$OUT/test-audio-fastpaths"
