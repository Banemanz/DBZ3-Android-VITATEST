#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
: "${VITA_REXSDK:?Set VITA_REXSDK to pinned SDK with libmspack initialized}"
: "${1:?Provide your local US XEX path}"
OUT=out/vita
mkdir -p "$OUT"
MSPACK="$VITA_REXSDK/thirdparty/libmspack/cabextract/mspack"
cc -O2 -w -c "$MSPACK/lzxd.c" -I"$MSPACK" -o "$OUT/lzxd-host.o"
c++ -O2 -std=c++20 -w -c app/src/main/cpp/loader/xex_image.cpp \
    -I"$VITA_REXSDK/thirdparty" -I"$MSPACK" -o "$OUT/xex-image-host.o"
c++ -pthread -O2 -std=c++20 -Wall -Wextra -Werror -DVITA_RECOMP_OWNED_IMAGE -I vita/include -I app/src/main/cpp/loader \
    vita/src/disc_io.cpp vita/src/guest_memory.cpp vita/src/kernel_memory.cpp vita/src/gpu_ring.cpp vita/src/guest_scheduler.cpp vita/src/kernel_deferred.cpp vita/src/audio_transport.cpp vita/src/xma_device.cpp vita/src/kernel_hash.cpp vita/src/kernel_abi.cpp vita/src/kernel_objects.cpp vita/src/save_file.cpp vita/src/kernel_pool.cpp vita/src/platform_abi.cpp vita/src/kernel_content.cpp vita/src/kernel_module.cpp vita/src/kernel_rtl.cpp vita/src/kernel_format.cpp vita/src/image_loader.cpp vita/src/xex_layout.cpp vita/src/owned_image.cpp \
    vita/tests/owned_image_main.cpp "$OUT/lzxd-host.o" "$OUT/xex-image-host.o" -o "$OUT/test-owned-image"
"$OUT/test-owned-image" "$1"
