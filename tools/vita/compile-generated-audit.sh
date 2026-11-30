#!/usr/bin/env bash
# Private ARMv7 object compilation and unresolved-symbol inventory only.
# No generated code or object is committed, packaged or transferred.
set -euo pipefail
cd "$(dirname "$0")/../.."
: "${VITASDK:?Set VitaSDK directory}"
: "${VITA_REXSDK:?Set pinned ReXGlue source directory}"
: "${1:?Pass local prepared ARMv7-generated directory}"
GEN=$(realpath "$1")
OUT="${VITA_AUDIT_OUT:-$(pwd)/out/vita/codegen-objects}"
mkdir -p "$OUT"
python3 tools/vita/prepare_sdk_headers.py "$VITA_REXSDK" out/vita/sdk-headers
export VITA_AUDIT_CXX="$VITASDK/bin/arm-vita-eabi-g++" VITA_AUDIT_HEADERS="$(pwd)/out/vita/sdk-headers" VITA_AUDIT_INC="$(pwd)/vita/include" VITA_AUDIT_SIMDE="$VITA_REXSDK/thirdparty/simde" VITA_AUDIT_LOG="$OUT"
shopt -s nullglob
FILES=("$GEN"/*_init.cpp "$GEN"/*_recomp.*.cpp)
(( ${#FILES[@]} > 1 )) || { echo "Expected upstream standalone generated init/recomp files" >&2; exit 2; }
printf '%s\0' "${FILES[@]}" | xargs -0 -P "${VITA_AUDIT_JOBS:-2}" -n1 bash -c '
    file="$1"; name=$(basename "$file")
    tmp="$VITA_AUDIT_LOG/$name.o.part"
    if "$VITA_AUDIT_CXX" -std=c++23 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard \
       -Os -ffunction-sections -fdata-sections -ffp-contract=off -fno-strict-aliasing -Wno-psabi \
       -fmax-errors=20 -I "$VITA_AUDIT_INC" -isystem "$VITA_AUDIT_HEADERS" -isystem "$VITA_AUDIT_SIMDE" \
       -c "$file" -o "$tmp" >"$VITA_AUDIT_LOG/$name.log" 2>&1; then
        mv "$tmp" "$VITA_AUDIT_LOG/$name.o"
        printf "PASS %s\n" "$name"
    else
        rm -f "$tmp"; printf "FAIL %s\n" "$name"; exit 1
    fi
' _ | tee "$OUT/summary.txt"

# Explicit object list so files from previous configurations cannot leak in.
OBJ=()
for f in "${FILES[@]}"; do OBJ+=("$OUT/$(basename "$f").o"); done
"$VITASDK/bin/arm-vita-eabi-size" -t "${OBJ[@]}" > "$OUT/size.txt"
"$VITASDK/bin/arm-vita-eabi-nm" -P -g "${OBJ[@]}" > "$OUT/symbols.txt"
python3 - "$OUT/symbols.txt" "$OUT/unresolved.txt" <<'PY'
import sys
undefined=set(); defined=set()
for line in open(sys.argv[1]):
    parts=line.split()
    if len(parts)<2: continue
    name,kind=parts[:2]
    if kind in ("U","w","v"): undefined.add(name)
    elif len(kind)==1: defined.add(name)
with open(sys.argv[2],"w") as f:
    for name in sorted(undefined-defined): print(name,file=f)
print("Unresolved external symbols:",len(undefined-defined))
PY
tail -2 "$OUT/size.txt"
