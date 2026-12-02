#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
: "${VITASDK:?Set VITASDK to the installed VitaSDK directory}"
BIN="$VITASDK/bin"
OUT="${VITA_BUILD_OUT:-out/vita}"
mkdir -p "$OUT"
for tool in arm-vita-eabi-g++ arm-vita-eabi-readelf vita-elf-create vita-make-fself vita-mksfoex vita-pack-vpk; do
    [[ -x "$BIN/$tool" ]] || { echo "Missing $BIN/$tool" >&2; exit 1; }
done
FLAGS=(-std=c++17)
EXTRA_SOURCES=()
EXTRA_LIBS=()
VPK_FILES=()
if [[ -n "${VITA_REXSDK:-}" ]]; then
    python3 tools/vita/prepare_sdk_headers.py "$VITA_REXSDK" "$OUT/sdk-headers"
    test -f "$VITA_REXSDK/thirdparty/simde/simde/x86/sse2.h"
    python3 tools/vita/prepare_test_pch.py "$VITA_REXSDK" "$OUT/fixture_pch.h"
    EXTRA_SOURCES=(vita/tests/real_pch_fixture.cpp vita/src/kernel_exports.cpp)
    FLAGS=(-I "$OUT" -std=c++23 -DVITA_RECOMP_REAL_CONTEXT -isystem "$OUT/sdk-headers" -isystem "$VITA_REXSDK/thirdparty/simde")
    MSPACK="$VITA_REXSDK/thirdparty/libmspack/cabextract/mspack"
    test -f "$MSPACK/lzxd.c"
    # Reuse the original Android decoder, but compile only the small LZX
    # dependency and the decoder, not the Android runtime. No title data.
    "$BIN/arm-vita-eabi-gcc" -O2 -w -c "$MSPACK/lzxd.c" -I"$MSPACK" -o "$OUT/lzxd-vita.o"
    "$BIN/arm-vita-eabi-g++" -O2 -std=c++20 -w -c app/src/main/cpp/loader/xex_image.cpp \
      -I"$VITA_REXSDK/thirdparty" -I"$MSPACK" -o "$OUT/xex-image-vita.o"
    FLAGS+=(-DVITA_RECOMP_OWNED_IMAGE -I app/src/main/cpp/loader)
    EXTRA_SOURCES+=(vita/src/owned_image.cpp "$OUT/lzxd-vita.o" "$OUT/xex-image-vita.o")
fi
if [[ -n "${VITA_GXM_SHADERS:-}" ]]; then
    # Only MIT-licensed generic color/texture programs from pinned libvita2d.
    test "$(git -C "$VITA_GXM_SHADERS" rev-parse HEAD)" = a8f15ab09d5233f0a4e4ad0e8f6ade0da888cbed
    shader_dir="$VITA_GXM_SHADERS/libvita2d/shader/compiled"
    FLAGS+=(-std=c++23 -DVITA_RECOMP_GXM -isystem vita/third_party/open-shacccg)
    EXTRA_SOURCES+=(vita/src/gxm_renderer.cpp vita/src/render_core.cpp vita/src/graphics_device.cpp vita/src/xenos_fetch.cpp vita/src/xenos_shader.cpp vita/src/xenos_program.cpp vita/src/native_lower.cpp vita/src/native_graph.cpp vita/third_party/open-shacccg/usse/usse.cpp vita/third_party/open-shacccg/gxp/gxp_writer.cpp vita/third_party/open-shacccg/gxp/gxp_reader.cpp vita/src/xenos_draw.cpp vita/src/edram.cpp)
    for name in color_v color_f texture_v texture_f texture_tint_f; do
        test -f "$shader_dir/${name}_gxp.o"
        EXTRA_SOURCES+=("$shader_dir/${name}_gxp.o")
    done
    EXTRA_LIBS+=(-lSceGxm_stub)
    VPK_FILES+=(-a "vita/third_party/libvita2d-LICENSE.txt=licenses/libvita2d.txt" -a "vita/third_party/open-shacccg-LICENSE.txt=licenses/open-shacccg.txt")
fi
if [[ -n "${VITA_XMA_FFMPEG:-}" ]]; then
    ff="$VITA_XMA_FFMPEG"
    test -f "$ff/libavcodec/libavcodec.a"
    test -f "$ff/libavutil/libavutil.a"
    "$BIN/arm-vita-eabi-g++" -std=c++17 -O2 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard \
      -fno-short-enums -ffp-contract=off -frounding-math -Wno-deprecated-declarations -I vita/include -isystem "$ff" -isystem "$ff/src" \
      -c vita/src/xma_codec.cpp -o "$OUT/xma-codec.o"
    if [[ "${VITA_NATIVE_MOVIE:-0}" == 1 ]]; then
        test -f "$ff/libavformat/libavformat.a"
        "$BIN/arm-vita-eabi-g++" -std=c++17 -O2 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard \
          -fno-short-enums -Wno-deprecated-declarations -I vita/include -isystem "$ff" -isystem "$ff/src" \
          -c vita/src/movie_codec.cpp -o "$OUT/movie-codec.o"
        FLAGS+=(-DVITA_RECOMP_NATIVE_MOVIE)
        EXTRA_SOURCES+=("$OUT/movie-codec.o" vita/src/movie_probe.cpp)
        if [[ -n "${VITA_GXM_SHADERS:-}" ]]; then
            FLAGS+=(-DVITA_RECOMP_HARDWARE_MOVIE)
            EXTRA_SOURCES+=(vita/src/movie_hardware.cpp vita/src/movie_sfd.cpp)
            EXTRA_LIBS+=(-lSceAvPlayer_stub -lSceSysmodule_stub)
        fi
        EXTRA_LIBS+=("$ff/libavformat/libavformat.a")
    fi
    FLAGS+=(-DVITA_RECOMP_XMA_CODEC)
    EXTRA_SOURCES+=("$OUT/xma-codec.o")
    EXTRA_LIBS+=(-Wl,--no-enum-size-warning "$ff/libavcodec/libavcodec.a" "$ff/libavutil/libavutil.a" -lm)
    VPK_FILES+=(-a "$ff/src/COPYING.LGPLv2.1=licenses/ffmpeg-LGPL-2.1.txt")
fi
if [[ -n "${VITA_LOCAL_AOT_OBJECT_DIR:-}" ]]; then
    : "${VITA_REXSDK:?Local AOT requires ReXGlue SDK}"
    : "${VITA_GXM_SHADERS:?Local AOT requires native GXM backend}"
    shopt -s nullglob
    AOT_OBJECTS=("$VITA_LOCAL_AOT_OBJECT_DIR"/*_init.cpp.o "$VITA_LOCAL_AOT_OBJECT_DIR"/*_recomp.*.cpp.o)
    (( ${#AOT_OBJECTS[@]} > 1 )) || { echo "No local AOT object set" >&2; exit 1; }
    python3 tools/vita/prepare-local-aot-link.py "$BIN/arm-vita-eabi-nm" "$OUT/local-import-traps.cpp" "${AOT_OBJECTS[@]}"
    FLAGS+=(-DVITA_RECOMP_LOCAL_AOT)
    if [[ -n "${VITA_LOCAL_POSTFX_PREVIEW:-}" ]]; then
        [[ "$VITA_LOCAL_POSTFX_PREVIEW" =~ ^(0|2|4|8|16)$ ]] || { echo "Invalid private preview factor" >&2; exit 1; }
        FLAGS+=("-DVITA_LOCAL_POSTFX_PREVIEW=$VITA_LOCAL_POSTFX_PREVIEW")
    fi
    EXTRA_SOURCES+=(vita/src/local_aot.cpp vita/src/armv7_math.cpp "$OUT/local-import-traps.cpp" "${AOT_OBJECTS[@]}")
fi
CXX_FLAGS=("${FLAGS[@]}" -O2 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
  -pthread -ffp-contract=off -Wall -Wextra -Werror -I vita/include -I vita/tests)
SOURCES=(vita/src/guest_memory.cpp vita/src/kernel_memory.cpp vita/src/gpu_ring.cpp vita/src/guest_scheduler.cpp vita/src/kernel_deferred.cpp vita/src/audio_transport.cpp vita/src/xma_device.cpp vita/src/kernel_hash.cpp vita/src/kernel_abi.cpp vita/src/kernel_objects.cpp vita/src/save_file.cpp vita/src/kernel_pool.cpp vita/src/platform_abi.cpp vita/src/kernel_content.cpp vita/src/kernel_module.cpp vita/src/kernel_rtl.cpp vita/src/kernel_format.cpp vita/src/disc_io.cpp vita/src/image_loader.cpp vita/src/xex_layout.cpp vita/src/data_check.cpp vita/src/media_install.cpp vita/src/movie_install.cpp vita/src/screen.cpp vita/tests/self_test.cpp "${EXTRA_SOURCES[@]}" vita/src/vita_main.cpp)
if [[ -n "${VITA_GPU_BENCHMARK:-}" ]]; then
    [[ -n "${VITA_GXM_SHADERS:-}" && -z "${VITA_LOCAL_AOT_OBJECT_DIR:-}" && -z "${VITA_XMA_FFMPEG:-}" ]] ||
        { echo "Benchmark requires GXM and forbids private AOT/codec inputs" >&2; exit 1; }
    SOURCES=("${SOURCES[@]:0:${#SOURCES[@]}-1}" vita/tests/vita_benchmark.cpp)
    EXTRA_LIBS+=(-lScePower_stub)
fi
OBJECTS=()
mkdir -p "$OUT/runtime-objects"
JOBS="${VITA_BUILD_JOBS:-1}"
[[ "$JOBS" =~ ^[1-9][0-9]*$ ]] && (( JOBS <= 16 )) || { echo "Invalid VITA_BUILD_JOBS" >&2; exit 1; }
HOT_OPT="${VITA_HOT_OPT:-2}"
[[ "$HOT_OPT" == 2 || "$HOT_OPT" == 3 ]] || { echo "VITA_HOT_OPT must be 2 or 3" >&2; exit 1; }
PIDS=()
drain() {
    local failed=0 p
    for p in "${PIDS[@]}"; do wait "$p" || failed=1; done
    PIDS=()
    (( failed == 0 )) || { echo "Runtime object compilation failed" >&2; exit 1; }
}
for src in "${SOURCES[@]}"; do
    if [[ "$src" == *.o ]]; then OBJECTS+=("$src"); continue; fi
    obj="$OUT/runtime-objects/$(printf '%03d' "${#OBJECTS[@]}")-$(basename "$src").o"
    OBJECTS+=("$obj")
    HOT_FLAGS=()
    case "$src" in vita/third_party/open-shacccg/*) HOT_FLAGS=(-Wno-misleading-indentation);; esac
    case "$(basename "$src")" in
        render_core.cpp|xenos_program.cpp|native_lower.cpp|native_graph.cpp|edram.cpp|xenos_draw.cpp|xenos_fetch.cpp|graphics_device.cpp|gxm_renderer.cpp)
            HOT_FLAGS=(-O"$HOT_OPT");;
    esac
    "$BIN/arm-vita-eabi-g++" "${CXX_FLAGS[@]}" "${HOT_FLAGS[@]}" -c "$src" -o "$obj" &
    PIDS+=("$!")
    if (( ${#PIDS[@]} >= JOBS )); then drain; fi
done
drain
# The pinned VitaSDK linker reserves additional space before the RW segment
# via __sce_headroom. Keep a full 64 KiB gap for vita-elf-create SCE data
# so a runtime growth crossing a segment alignment never breaks packaging.
"$BIN/arm-vita-eabi-g++" "${CXX_FLAGS[@]}" "${OBJECTS[@]}" \
  -Wl,--defsym=__sce_headroom=0x10000 -Wl,-Map,"$OUT/armv7-probe.map" -o "$OUT/armv7-probe.elf" \
  -lSceAudio_stub -lSceDisplay_stub -lSceCtrl_stub -lSceSysmem_stub -lSceIofilemgr_stub -lSceProcessmgr_stub -lSceKernelThreadMgr_stub "${EXTRA_LIBS[@]}"
"$BIN/arm-vita-eabi-readelf" -h "$OUT/armv7-probe.elf" | tee "$OUT/armv7-probe-elf.txt"
grep -q 'ELF32' "$OUT/armv7-probe-elf.txt"
grep -q 'Machine:.*ARM' "$OUT/armv7-probe-elf.txt"
"$BIN/vita-elf-create" "$OUT/armv7-probe.elf" "$OUT/armv7-probe.velf"
"$BIN/vita-make-fself" -s "$OUT/armv7-probe.velf" "$OUT/eboot.bin"
APP_NAME="Vita Recomp Runtime Probe"
SFO_FLAGS=()
TITLE_ID=VRTP00001
if [[ -n "${VITA_GPU_BENCHMARK:-}" ]]; then APP_NAME="Vita Recomp Native GXM Benchmark"; TITLE_ID=VRTB00001; fi
if [[ -n "${VITA_LOCAL_AOT_OBJECT_DIR:-}" ]]; then
    APP_NAME="Vita Recomp Local AOT Test"
    # Retail Vita's +109 MiB game memory expansion mode; does not
    # change the separate CDRAM budget or the fixed C++ heap.
    SFO_FLAGS=(-d ATTRIBUTE2=12)
fi
"$BIN/vita-mksfoex" -s TITLE_ID="$TITLE_ID" "${SFO_FLAGS[@]}" "$APP_NAME" "$OUT/param.sfo"
"$BIN/vita-pack-vpk" -s "$OUT/param.sfo" -b "$OUT/eboot.bin" "${VPK_FILES[@]}" "$OUT/VitaRecompProbe.vpk"
python3 - "$OUT/VitaRecompProbe.vpk" <<'PY'
import sys, zipfile
with zipfile.ZipFile(sys.argv[1]) as f:
    assert f.testzip() is None
    assert {"eboot.bin","sce_sys/param.sfo"} <= set(f.namelist()), f.namelist()
    print("VPK archive verified:", f.namelist())
PY
