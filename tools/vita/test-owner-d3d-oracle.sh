#!/usr/bin/env bash
# Owner-local only. The temporary C++ source/object never enters the repo.
set -euo pipefail
cd "$(dirname "$0")/../.."
: "${VITA_REXSDK:?Set pinned ReXGlue SDK}"
: "${1:?Pass owner-local optimized generated source directory}"
gen=$(realpath "$1")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
python3 tools/vita/test-owner-d3d-oracle.py "$gen" "$work/oracle.cpp"
python3 tools/vita/prepare_sdk_headers.py "$VITA_REXSDK" "$work/headers"
"${CXX:-g++}" -std=c++23 -O2 -ffp-contract=off -Wno-psabi -pthread \
  -DVITA_D3D_OWNER_ORACLE -I "$gen" -I vita/include -isystem "$work/headers" \
  -isystem "$VITA_REXSDK/thirdparty/simde" vita/tests/test_d3d_native_submit.cpp \
  vita/src/guest_memory.cpp "$work/oracle.cpp" -o "$work/test"
"$work/test"
