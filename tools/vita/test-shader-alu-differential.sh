#!/usr/bin/env bash
# Compare against the pre-M37 evaluator without embedding/duplicating it.
# No title data is used. Optional host-only microbenchmark.
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT="${VITA_ALU_DIFF_OUT:-out/vita/alu-differential}"
mkdir -p "$OUT"
CXX="${CXX:-g++}"
LEGACY=a65e16995ffb822decfd55984fce07677414fd6a
git show "$LEGACY":vita/src/xenos_program.cpp >"$OUT/legacy.cpp"
# Compile the old implementation against its own public declarations.
# This also isolates changes to the compiled fragment-plan ABI.
mkdir -p "$OUT/legacy-include/vita_recomp"
git show "$LEGACY":vita/include/vita_recomp/xenos_program.hpp >"$OUT/legacy-include/vita_recomp/xenos_program.hpp"
flags=(-std=c++17 -O2 -pthread -I vita/include)
"$CXX" -I "$OUT/legacy-include" -I vita/include/vita_recomp "${flags[@]}" -Dexecute_program=execute_program_legacy -Ddecode_program=decode_program_legacy   -Dshader_uniforms=shader_uniforms_legacy -Dprepare_fragment=prepare_fragment_legacy   -DFragmentPlan=FragmentPlanLegacy -c "$OUT/legacy.cpp" -o "$OUT/legacy.o"
"$CXX" "${flags[@]}" tools/vita/test-shader-alu-differential.cpp   vita/src/{xenos_program,gpu_ring,guest_memory,kernel_memory}.cpp "$OUT/legacy.o" -o "$OUT/compare"
"$OUT/compare"
