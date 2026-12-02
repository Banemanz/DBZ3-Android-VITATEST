#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
: "${VITA_REXSDK:?Path to pinned ReXGlue checkout}"
SRC="$VITA_REXSDK/thirdparty/FFmpeg"
PIN=0604b464c7cb4ebc94940cf1f324a3b26b87717c
[[ "$(git -C "$SRC" rev-parse HEAD)" == "$PIN" ]] || { echo "Wrong FFmpeg revision" >&2; exit 1; }
OUT="$(realpath -m "${VITA_XMA_CODEC_OUT:-out/vita/xma-codec-${1:-vita}}")"
mkdir -p "$OUT/source" "$OUT/build"
git -C "$SRC" archive "$PIN" | tar -x -C "$OUT/source"
# The upstream fork provides a dispatcher config.h for supported hosts.
# Configure a new target instead of accidentally selecting a host config.
rm -f "$OUT/source/config.h"
cd "$OUT/build"
FLAGS=()
ASM_FLAGS=(--disable-asm)
THREAD_FLAGS=(--disable-pthreads)
CFLAGS="-Wno-error=incompatible-pointer-types"
if [[ "${1:-vita}" == vita ]]; then
    : "${VITASDK:?Path to VitaSDK}"
    FLAGS=(--target-os=none --arch=arm --cpu=cortex-a9 --cross-prefix="$VITASDK/bin/arm-vita-eabi-" --enable-cross-compile)
    CFLAGS+=" -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -fno-short-enums"
    # Explicit experimental tier for the pinned decoder. Default remains
    # portable until actual device-side differential tests certify it.
    if [[ "${VITA_XMA_ARM_ASM:-0}" == 1 ]]; then ASM_FLAGS=(--enable-asm --enable-neon); fi
elif [[ "${1:-vita}" != host ]]; then
    echo "usage: $0 [vita|host]" >&2; exit 2
fi
MOVIE_FLAGS=(--disable-avformat)
if [[ "${VITA_NATIVE_MOVIE:-0}" == 1 ]]; then
    MOVIE_FLAGS=(--enable-avformat --enable-demuxer=mpegps,mpegvideo --enable-protocol=file
      --enable-decoder=mpeg1video,mpeg2video,adpcm_adx --enable-parser=mpegvideo,adx)
    # Optional native movie codec profile: actual MPEG slice work on two
    # host cores and ARM NEON DSP/IDCT, not PPC translation. Keep the
    # original portable build selectable for parity and SDK recovery.
    if [[ "${VITA_NATIVE_MOVIE_ACCEL:-0}" == 1 ]]; then
        THREAD_FLAGS=(--enable-pthreads)
        if [[ "${1:-vita}" == vita ]]; then ASM_FLAGS=(--enable-asm --enable-neon); fi
    fi
fi
"$OUT/source/configure" "${FLAGS[@]}" --disable-everything --disable-programs --disable-doc \
    --disable-network --disable-autodetect "${MOVIE_FLAGS[@]}" --disable-avdevice \
    --disable-swscale --disable-swresample --disable-avfilter --enable-decoder=xmaframes \
    "${ASM_FLAGS[@]}" "${THREAD_FLAGS[@]}" --disable-iconv --disable-zlib --disable-debug \
    --extra-cflags="$CFLAGS"
make -j"${VITA_BUILD_JOBS:-4}"
printf 'VITA_XMA_FFMPEG=%s\n' "$OUT/build"
