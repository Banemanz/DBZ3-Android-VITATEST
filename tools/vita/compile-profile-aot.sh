#!/usr/bin/env bash
# Build an owner-local optimized object cache from previous successful AOT
# objects, D3D hook overlay, and the user's probe.log. Do not commit the output.
set -euo pipefail
cd "$(dirname "$0")/../.."
: "${VITASDK:?Set pinned VitaSDK directory}"
: "${VITA_REXSDK:?Set pinned ReXGlue source directory}"
: "${1:?Usage: compile-profile-aot.sh SCHEDULED LOG BASE_OBJECTS NEW_DIR [HOOK_SOURCE HOOK_OBJECTS]}"
: "${2:?Pass the owner-local probe.log}"
: "${3:?Pass the complete prior baseline AOT object set}"
: "${4:?Pass a new private output directory}"
src=$(realpath "$1"); log=$(realpath "$2"); baseline=$(realpath "$3"); out=$(realpath -m "$4")
[[ ! -e "$out" ]] || { echo "Output must be new" >&2; exit 1; }
[[ "$out/" != "$src/"* && "$out/" != "$baseline/"* ]] || { echo "Output cannot be inside inputs" >&2; exit 1; }
hook_args=(); hook_obj=""
if [[ -n "${5:-}" ]]; then
    : "${6:?Pass matching hook objects}"
    hook_args=(--overlay "$(realpath "$5")")
    hook_obj=$(realpath "$6")
elif [[ -n "${6:-}" ]]; then
    echo "Missing hook source overlay" >&2; exit 1
fi
jobs=${VITA_AUDIT_JOBS:-4}
[[ "$jobs" =~ ^[1-9][0-9]*$ ]] && (( jobs <= 16 )) || { echo "Invalid job count" >&2; exit 1; }
mkdir -p "$(dirname "$out")"
work=$(mktemp -d "$(dirname "$out")/.profile-aot-XXXXXXXX")
trap 'rm -rf "$work"' EXIT
python3 tools/vita/profile_aot.py "$src" "$log" "$work/source" "${hook_args[@]}" \
    --max-functions "${VITA_PROFILE_FUNCTIONS:-16}" --max-units "${VITA_PROFILE_UNITS:-4}" --report "$work/profile.json"
python3 tools/vita/prepare_sdk_headers.py "$VITA_REXSDK" "$work/sdk-headers"
mkdir "$work/objects"
shopt -s nullglob
files=("$src"/*_init.cpp "$src"/*_recomp.*.cpp)
(( ${#files[@]} > 1 )) || { echo "Missing owner-generated inputs" >&2; exit 1; }
# Build one complete object inventory; exact previous hook objects take
# precedence over baseline. Never mix missing or duplicate source names.
for f in "${files[@]}"; do
    name=$(basename "$f").o
    object="$baseline/$name"
    if [[ -n "$hook_obj" && -f "$hook_obj/$name" ]]; then object="$hook_obj/$name"; fi
    test -f "$object"
    cp "$object" "$work/objects/$name"
done
export PROFILE_CXX="$VITASDK/bin/arm-vita-eabi-g++" PROFILE_NM="$VITASDK/bin/arm-vita-eabi-nm"
export PROFILE_SRC="$src" PROFILE_OUT="$work/objects" PROFILE_HEADERS="$work/sdk-headers" PROFILE_INC="$PWD/vita/include" PROFILE_SIMDE="$VITA_REXSDK/thirdparty/simde"
export PROFILE_SIZE="$VITASDK/bin/arm-vita-eabi-size"
printf '%s\0' "$work"/source/*.cpp | xargs -0 -P "$jobs" -n1 bash -c '
    set -euo pipefail
    input=$1; name=$(basename "$input")
    target="$PROFILE_OUT/$name.o"
    "$PROFILE_CXX" -std=c++23 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard \
        -Os -ffunction-sections -fdata-sections -ffp-contract=off -fno-strict-aliasing -Wno-psabi \
        -I "$PROFILE_SRC" -I "$PROFILE_INC" -isystem "$PROFILE_HEADERS" -isystem "$PROFILE_SIMDE" \
        -c "$input" -o "$target.part"
    # Optimization may inline internal helpers; all defined public symbols
    # and weak aliases must remain. Undefined references can be eliminated.
    "$PROFILE_NM" --defined-only -g -P "$target" | cut -d" " -f1,2 | LC_ALL=C sort > "$target.before"
    "$PROFILE_NM" --defined-only -g -P "$target.part" | cut -d" " -f1,2 | LC_ALL=C sort > "$target.after"
    # Compiler-generated weak C++ template instantiations may disappear.
    # Compare guest ABI symbols specifically, not compiler internals.
    diff <(grep -E "^(sub_|__imp__|__save|__rest)" "$target.before") \
         <(grep -E "^(sub_|__imp__|__save|__rest)" "$target.after")
    "$PROFILE_SIZE" "$target" "$target.part"
    rm "$target.before" "$target.after"
    mv "$target.part" "$target"
    echo "PASS $name"
' _
mv "$work" "$out"
trap - EXIT
echo "Complete local object cache: $out/objects"
