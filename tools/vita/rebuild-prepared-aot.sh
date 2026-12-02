#!/usr/bin/env bash
# Recompile a fully instrumented, already optimized owner-local AOT tree
# after a runtime ABI change. Never mutate source or upload title objects.
set -euo pipefail
cd "$(dirname "$0")/../.."
: "${VITASDK:?Set pinned VitaSDK}"
: "${VITA_REXSDK:?Set pinned ReXGlue SDK}"
: "${1:?Usage: rebuild-prepared-aot.sh PREPARED SOURCE_OBJECTS OUTPUT_OBJECTS}"
: "${2:?Pass exact matching baseline objects}"
: "${3:?Pass a new output directory}"
src=$(realpath "$1"); base=$(realpath "$2"); out=$(realpath -m "$3")
[[ ! -e "$out" && "$out/" != "$src/"* && "$out/" != "$base/"* ]] || { echo "Output must be new and outside inputs" >&2; exit 1; }
jobs=${VITA_AUDIT_JOBS:-4}; opt=${VITA_AOT_OPT:-2}
[[ "$jobs" =~ ^[1-9][0-9]*$ ]] && ((jobs<=16)) || exit 1
[[ "$opt" == 2 || "$opt" == 3 || "$opt" == s ]] || exit 1
shopt -s nullglob
files=("$src"/*_init.cpp "$src"/*_recomp.*.cpp)
existing=("$base"/*_init.cpp.o "$base"/*_recomp.*.cpp.o)
(( ${#files[@]} > 1 && ${#files[@]} == ${#existing[@]} )) || { echo "AOT inventory mismatch" >&2; exit 1; }
for f in "${files[@]}"; do test -f "$base/${f##*/}.o"; done
mkdir -p "$(dirname "$out")"
work=$(mktemp -d "$(dirname "$out")/.rebuild-aot-XXXXXXXX")
trap 'rm -rf "$work"' EXIT
python3 tools/vita/prepare_sdk_headers.py "$VITA_REXSDK" "$work/sdk-headers"
mkdir "$work/objects"
export CXX="$VITASDK/bin/arm-vita-eabi-g++" NM="$VITASDK/bin/arm-vita-eabi-nm" INC="$PWD/vita/include"
export H="$work/sdk-headers" SIMDE="$VITA_REXSDK/thirdparty/simde" OBJ="$work/objects" AUDIT="$PWD/tools/vita/audit-armv7-symbols.py" base opt
printf '%s\0' "${files[@]}" | xargs -0 -P "$jobs" -n1 bash -c '
  set -euo pipefail
  f=$1;n=${f##*/};o="$OBJ/$n.o"
  "$CXX" -std=c++23 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -O"$opt" -ffunction-sections -fdata-sections -ffp-contract=off -fno-strict-aliasing -Wno-psabi -I "$INC" -isystem "$H" -isystem "$SIMDE" -c "$f" -o "$o.part"
  python3 "$AUDIT" "$NM" "$f" "$o.part" --baseline "$base/$n.o"
  mv "$o.part" "$o"
  echo "PASS $n"
' _
mv "$work/objects" "$out"
echo "Verified complete AOT object inventory: $out"
