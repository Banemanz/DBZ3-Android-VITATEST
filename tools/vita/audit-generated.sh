#!/usr/bin/env bash
# Compile-only audit of an owner's locally generated ReXGlue core. No link,
# copied game assets, or generated code are published by this script.
set -euo pipefail
cd "$(dirname "$0")/../.."
: "${VITASDK:?Set VitaSDK directory}"
: "${VITA_REXSDK:?Set pinned ReXGlue source directory}"
: "${1:?Pass the local prepared ARMv7-generated directory}"
GEN=$(realpath "$1")
OUT="$(pwd)/out/vita/codegen-audit"
mkdir -p "$OUT"
python3 tools/vita/prepare_sdk_headers.py "$VITA_REXSDK" out/vita/sdk-headers
CXX="$VITASDK/bin/arm-vita-eabi-g++"
export VITA_AUDIT_CXX="$CXX" VITA_AUDIT_HEADERS="$(pwd)/out/vita/sdk-headers" VITA_AUDIT_INC="$(pwd)/vita/include" VITA_AUDIT_SIMDE="$VITA_REXSDK/thirdparty/simde" VITA_AUDIT_LOG="$OUT"
shopt -s nullglob
FILES=("$GEN"/*_init.cpp "$GEN"/*_recomp.*.cpp)
(( ${#FILES[@]} > 1 )) || { echo "Expected upstream standalone generated init/recomp files" >&2; exit 2; }
# The upstream register/DLL module glue depends on a real kernel dispatcher
# and is intentionally not counted as part of this frontend-only audit.
printf '%s\0' "${FILES[@]}" | xargs -0 -P "${VITA_AUDIT_JOBS:-2}" -n1 bash -c '
  file="$1"; name=$(basename "$file")
  if "$VITA_AUDIT_CXX" -std=c++23 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard \
    -fsyntax-only -Wno-psabi -fmax-errors=20 -I "$VITA_AUDIT_INC" \
    -isystem "$VITA_AUDIT_HEADERS" -isystem "$VITA_AUDIT_SIMDE" "$file" \
    > "$VITA_AUDIT_LOG/$name.log" 2>&1; then
      printf "PASS %s\n" "$name"
  else
      printf "FAIL %s\n" "$name"; exit 1
  fi
' _ | tee "$OUT/summary.txt"
