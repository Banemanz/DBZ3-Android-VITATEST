#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT="${VITA_TEST_OUT:-out/vita}"
mkdir -p "$OUT"
CXX="${CXX:-g++}"
FLAGS=(-pthread -Wall -Wextra -Wpedantic -Werror -I vita/include -I vita/tests)
EXTRA_SOURCES=()
if [[ -n "${VITA_REXSDK:-}" ]]; then
    python3 tools/vita/prepare_sdk_headers.py "$VITA_REXSDK" "$OUT/sdk-headers"
    test -f "$VITA_REXSDK/thirdparty/simde/simde/x86/sse2.h"
    python3 tools/vita/prepare_test_pch.py "$VITA_REXSDK" "$OUT/fixture_pch.h"
    EXTRA_SOURCES=(vita/tests/real_pch_fixture.cpp vita/src/kernel_exports.cpp)
    FLAGS+=(-I "$OUT" -std=c++23 -DVITA_RECOMP_REAL_CONTEXT -isystem "$OUT/sdk-headers" -isystem "$VITA_REXSDK/thirdparty/simde")
else
    FLAGS+=(-std=c++17)
fi
if [[ "${SANITIZE:-0}" == 1 ]]; then
    FLAGS+=(-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie)
else
    FLAGS+=(-O2)
fi
"$CXX" "${FLAGS[@]}" vita/src/guest_memory.cpp vita/src/kernel_memory.cpp vita/src/gpu_ring.cpp vita/src/guest_scheduler.cpp vita/src/kernel_deferred.cpp vita/src/audio_transport.cpp vita/src/kernel_abi.cpp vita/src/kernel_objects.cpp vita/src/save_file.cpp vita/src/kernel_pool.cpp vita/src/platform_abi.cpp vita/src/kernel_content.cpp vita/src/kernel_module.cpp vita/src/kernel_rtl.cpp vita/src/kernel_format.cpp vita/src/disc_io.cpp vita/src/image_loader.cpp vita/src/xex_layout.cpp vita/src/data_check.cpp vita/src/media_install.cpp vita/src/screen.cpp vita/src/render_core.cpp vita/src/graphics_device.cpp vita/src/xenos_fetch.cpp vita/src/xenos_shader.cpp vita/src/xenos_draw.cpp vita/src/edram.cpp vita/tests/self_test.cpp "${EXTRA_SOURCES[@]}" vita/tests/host_main.cpp -o "$OUT/host-probe"
"$OUT/host-probe"
"$CXX" "${FLAGS[@]}" vita/src/guest_memory.cpp vita/src/kernel_memory.cpp vita/src/gpu_ring.cpp vita/src/guest_scheduler.cpp vita/src/kernel_deferred.cpp vita/src/audio_transport.cpp vita/src/kernel_abi.cpp vita/src/kernel_objects.cpp vita/src/save_file.cpp vita/src/kernel_pool.cpp vita/src/platform_abi.cpp vita/src/kernel_content.cpp vita/src/kernel_module.cpp vita/src/kernel_rtl.cpp vita/src/kernel_format.cpp vita/src/disc_io.cpp vita/src/image_loader.cpp vita/src/xex_layout.cpp vita/src/data_check.cpp vita/src/media_install.cpp vita/src/screen.cpp vita/src/render_core.cpp vita/src/graphics_device.cpp vita/src/xenos_fetch.cpp vita/src/xenos_shader.cpp vita/src/xenos_draw.cpp vita/src/edram.cpp vita/tests/test_loader.cpp -o "$OUT/host-loader"
"$OUT/host-loader" "$OUT/host-import-screen.ppm"
python3 -m unittest discover -s vita/tests -p 'test_*.py' -v

"$CXX" "${FLAGS[@]}" -Droundevenf=vita_test_roundevenf -c vita/src/armv7_math.cpp -o "$OUT/armv7-math.o"
"$CXX" "${FLAGS[@]}" vita/tests/test_armv7_math.cpp "$OUT/armv7-math.o" -o "$OUT/test-armv7-math"
"$OUT/test-armv7-math"
