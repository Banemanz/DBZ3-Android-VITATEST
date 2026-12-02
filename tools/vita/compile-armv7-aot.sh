#!/usr/bin/env bash
# Owner-local whole-AOT compiler: no profiles and no generated assets in Git.
set -euo pipefail
cd "$(dirname "$0")/../.."
: "${VITASDK:?Set pinned VitaSDK}"
: "${VITA_REXSDK:?Set pinned ReXGlue SDK}"
: "${1:?Usage: compile-armv7-aot.sh SCHEDULED BASE_OBJECTS NEW_DIR [HOOK_OVERLAY]}"
: "${2:?Pass previous complete object inventory or - for a fresh build}"
: "${3:?Pass new private output directory}"
src=$(realpath "$1"); base=
if [[ "$2" != - ]]; then base=$(realpath "$2"); fi
out=$(realpath -m "$3")
[[ ! -e "$out" && "$out/" != "$src/"* && ( -z "$base" || "$out/" != "$base/"* ) ]] || { echo "Output must be new and outside inputs" >&2; exit 1; }
overlay=()
if [[ -n "${4:-}" ]]; then overlay=(--overlay "$(realpath "$4")"); fi
jobs=${VITA_AUDIT_JOBS:-4}
[[ "$jobs" =~ ^[1-9][0-9]*$ ]] && (( jobs <= 16 )) || { echo "Invalid job count" >&2; exit 1; }
opt=${VITA_AOT_OPT:-2}
[[ "$opt" == 2 || "$opt" == 3 || "$opt" == s ]] || { echo "Invalid AOT optimization tier" >&2; exit 1; }
mkdir -p "$(dirname "$out")"
work=$(mktemp -d "$(dirname "$out")/.armv7-aot-XXXXXXXX")
trap 'rm -rf "$work"' EXIT
python3 tools/vita/optimize_armv7_aot.py "$src" "$work/pre-bulk-source" "${overlay[@]}" --report "$work/report.json"
python3 tools/vita/batch_armv7_loops.py "$work/pre-bulk-source" "$work/pre-stream-source" --report "$work/bulk-report.json"
python3 tools/vita/batch_armv7_streams.py "$work/pre-stream-source" "$work/source" --report "$work/stream-report.json"
rm -rf "$work/pre-stream-source"
rm -rf "$work/pre-bulk-source"
python3 tools/vita/prepare_sdk_headers.py "$VITA_REXSDK" "$work/sdk-headers"
mkdir "$work/objects"
export AOT_CXX="$VITASDK/bin/arm-vita-eabi-g++" AOT_NM="$VITASDK/bin/arm-vita-eabi-nm" AOT_SIZE="$VITASDK/bin/arm-vita-eabi-size"
export AOT_HEADERS="$work/sdk-headers" AOT_INC="$PWD/vita/include" AOT_SIMDE="$VITA_REXSDK/thirdparty/simde" AOT_OUT="$work/objects" AOT_BASE="$base" AOT_OPT="$opt"
shopt -s nullglob
files=("$work/source"/*_init.cpp "$work/source"/*_recomp.*.cpp)
(( ${#files[@]} > 1 )) || exit 1
export AOT_SOURCE="$src" AOT_AUDIT="$PWD/tools/vita/audit-armv7-symbols.py"
if [[ -n "$base" ]]; then
    for f in "${files[@]}"; do test -f "$base/$(basename "$f").o"; done
fi
printf '%s\0' "${files[@]}" | xargs -0 -P "$jobs" -n1 bash -c '
    set -euo pipefail
    f=$1; name=$(basename "$f"); target="$AOT_OUT/$name.o"
    "$AOT_CXX" -std=c++23 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard \
        -O"$AOT_OPT" -ffunction-sections -fdata-sections -ffp-contract=off -fno-strict-aliasing -Wno-psabi \
        -I "$AOT_INC" -isystem "$AOT_HEADERS" -isystem "$AOT_SIMDE" -c "$f" -o "$target.part"
    baseline=()
    if [[ -n "$AOT_BASE" ]]; then baseline=(--baseline "$AOT_BASE/$name.o"); fi
    python3 "$AOT_AUDIT" "$AOT_NM" "$AOT_SOURCE/$name" "$target.part" "${baseline[@]}"
    mv "$target.part" "$target"
    if [[ -n "$AOT_BASE" ]]; then "$AOT_SIZE" "$AOT_BASE/$name.o" "$target"
    else "$AOT_SIZE" "$target"; fi
    echo "PASS $name"
' _
mv "$work" "$out"
trap - EXIT
echo "Whole-AOT object cache: $out/objects"
