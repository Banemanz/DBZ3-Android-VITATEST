#!/usr/bin/env bash
# Optional, pinned host-only shader compiler experiment. No SDK shader compiler
# or title shader binaries; only generic profiles are linked to the Vita probe.
set -euo pipefail
cd "$(dirname "$0")/../.."
: "${VITA_OPENSHACCCG:?Set VITA_OPENSHACCCG to a checkout of frangarcj/open-shacccg}"
pin=26da8ebc44717147d002c60d4a80cd6604aace7f
test "$(git -C "$VITA_OPENSHACCCG" rev-parse HEAD)" = "$pin"
test -z "$(git -C "$VITA_OPENSHACCCG" status --porcelain --untracked-files=no)"
OUT="${VITA_SHADER_OUT:-out/vita/open-shader}"
mkdir -p "$OUT/core" "$OUT/repeat"
CXX="${CXX:-g++}"
AR="${AR:-ar}"
# Portable core source set from the pinned CMakeLists. GCC's libstdc++ needs
# a direct <array> include for this revision of shader_profiles.cpp.
sources=(core/allocator core/compiler frontend/cg_compat spirv/spirv_cross_adapter
    spirv/spirv_pipeline spirv/spirv_reader backend/backend backend/machine_ir
    backend/program_builder backend/typed_ir backend/shader_profiles gxp/gxp_writer
    gxp/gxp_reader usse/usse)
objects=()
for src in "${sources[@]}"; do
    object="$OUT/core/${src##*/}.o"
    "$CXX" -O2 -std=c++17 -include array -I"$VITA_OPENSHACCCG/include" -I"$VITA_OPENSHACCCG/src" \
      -c "$VITA_OPENSHACCCG/src/$src.cpp" -o "$object"
    objects+=("$object")
done
"$AR" rcs "$OUT/core/libopen.a" "${objects[@]}"
"$CXX" -O2 -std=c++17 -Wall -Wextra -Werror -I"$VITA_OPENSHACCCG/include" \
    tools/vita/compile-open-shader.cpp "$OUT/core/libopen.a" -o "$OUT/compile"
"$OUT/compile" "$OUT"
"$OUT/compile" "$OUT/repeat"
for shader in matrix-uv color-product; do
    cmp "$OUT/$shader.gxp" "$OUT/repeat/$shader.gxp"
    cmp "$OUT/$shader.spv" "$OUT/repeat/$shader.spv"
    python3 "$VITA_OPENSHACCCG/tools/gxp_info.py" --json "$OUT/$shader.gxp" > "$OUT/$shader.json"
done
python3 - "$OUT" <<'PY'
import hashlib, json, pathlib, sys
out = pathlib.Path(sys.argv[1])
for shader, stage, names in (("matrix-uv", "vertex", ["inputPosition", "inputTexcoord", "wvp"]),
                             ("color-product", "fragment", [])):
    info = json.loads((out / (shader + ".json")).read_text())
    code = (out / (shader + ".gxp")).read_bytes()
    assert info["stage"] == stage and 156 <= info["logical_size"] <= len(code)
    assert [p["name"] for p in info["parameters"]] == names
    print(f"PASS deterministic {stage} GXP, SHA256 {hashlib.sha256(code).hexdigest()}")
PY
# Generic native GXP profiles are committed as deterministic source
# arrays; regenerate using the same pinned upstream core and compare.
"$CXX" -O2 -std=c++17 -Wall -Wextra -Werror -I"$VITA_OPENSHACCCG/include" -I"$VITA_OPENSHACCCG/src" \
    tools/vita/generate-native-shaders.cpp "$OUT/core/libopen.a" -o "$OUT/generate-native-shaders"
"$OUT/generate-native-shaders" "$OUT/native_shaders_generated.hpp"
cmp "$OUT/native_shaders_generated.hpp" vita/include/vita_recomp/native_shaders_generated.hpp
echo "PASS M35 native generic GXP profiles reproducible"
