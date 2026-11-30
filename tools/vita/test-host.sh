#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
mkdir -p out/vita
CXX="${CXX:-g++}"
FLAGS=(-Wall -Wextra -Wpedantic -Werror -I vita/include -I vita/tests)
if [[ -n "${VITA_REXSDK:-}" ]]; then
    python3 tools/vita/prepare_sdk_headers.py "$VITA_REXSDK" out/vita/sdk-headers
    test -f "$VITA_REXSDK/thirdparty/simde/simde/x86/sse2.h"
    FLAGS+=(-std=c++23 -DVITA_RECOMP_REAL_CONTEXT -isystem out/vita/sdk-headers -isystem "$VITA_REXSDK/thirdparty/simde")
else
    FLAGS+=(-std=c++17)
fi
if [[ "${SANITIZE:-0}" == 1 ]]; then
    FLAGS+=(-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie)
else
    FLAGS+=(-O2)
fi
"$CXX" "${FLAGS[@]}" vita/src/guest_memory.cpp vita/tests/self_test.cpp vita/tests/host_main.cpp -o out/vita/host-probe
out/vita/host-probe
python3 -m unittest discover -s vita/tests -p 'test_*.py' -v
