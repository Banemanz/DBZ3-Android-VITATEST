#!/usr/bin/env bash
# Incremental owner-local AOT D3D hook pass. No guest image/source/object
# leaves the owner's build environment. Original object/source trees unchanged.
set -euo pipefail
cd "$(dirname "$0")/../.."
: "${VITASDK:?Set pinned VitaSDK directory}"
: "${VITA_REXSDK:?Set pinned ReXGlue source directory}"
: "${1:?Pass scheduler-instrumented owner-local generated directory}"
: "${2:?Pass corresponding original ARMv7 AOT objects}"
: "${3:?Pass a new private object output directory}"
GEN=$(realpath "$1"); OLD=$(realpath "$2"); OUT=$(realpath -m "$3")
[[ ! -e "$OUT" && "$OUT/" != "$GEN/"* && "$OUT/" != "$OLD/"* ]] || { echo "Choose a new output outside the originals" >&2; exit 2; }
mkdir -p "$(dirname "$OUT")"
TMP=$(mktemp -d "$(dirname "$OUT")/.d3d-compile-XXXXXX")
trap 'rm -rf "$TMP"' EXIT
python3 tools/vita/instrument_d3d.py "$GEN" "$TMP/overlay"
python3 tools/vita/prepare_sdk_headers.py "$VITA_REXSDK" "$TMP/headers"
mkdir "$TMP/objects"
shopt -s nullglob
FILES=("$GEN"/*_init.cpp "$GEN"/*_recomp.*.cpp)
(( ${#FILES[@]} > 1 )) || exit 2
for f in "${FILES[@]}"; do
    name=$(basename "$f")
    test -f "$OLD/$name.o"
    if [[ ! -e "$TMP/overlay/$name" ]]; then cp -p "$OLD/$name.o" "$TMP/objects/$name.o"; fi
done
OPT="${VITA_AOT_OPT:-s}"
[[ "$OPT" == 2 || "$OPT" == 3 || "$OPT" == s ]] || { echo "Invalid AOT optimization tier" >&2; exit 1; }
export VITA_D3D_OPT="$OPT" VITA_D3D_AUDIT="$PWD/tools/vita/audit-armv7-symbols.py" VITA_D3D_NM="$VITASDK/bin/arm-vita-eabi-nm" OLD
export VITA_D3D_CXX="$VITASDK/bin/arm-vita-eabi-g++" GEN TMP
export VITA_D3D_INC="$PWD/vita/include" VITA_D3D_SIMDE="$VITA_REXSDK/thirdparty/simde"
overlay_files=("$TMP"/overlay/*.cpp)
if (( ${#overlay_files[@]} )); then
printf '%s\0' "${overlay_files[@]}" | xargs -0 -P "${VITA_AUDIT_JOBS:-2}" -n 1 bash -c '
    set -euo pipefail
    file="$1"; name=$(basename "$file")
    "$VITA_D3D_CXX" -std=c++23 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard \
      -O"$VITA_D3D_OPT" -ffunction-sections -fdata-sections -ffp-contract=off -fno-strict-aliasing -Wno-psabi \
      -I "$GEN" -I "$VITA_D3D_INC" -isystem "$TMP/headers" -isystem "$VITA_D3D_SIMDE" \
      -c "$file" -o "$TMP/objects/$name.o"
    python3 "$VITA_D3D_AUDIT" "$VITA_D3D_NM" "$GEN/$name" "$TMP/objects/$name.o" --baseline "$OLD/$name.o"
    echo "PASS $name"
' _
fi
mv "$TMP/objects" "$OUT"
