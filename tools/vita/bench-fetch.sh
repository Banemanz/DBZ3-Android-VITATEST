#!/usr/bin/env bash
# Independent CPU-only RGBA8 decode microbenchmark, no GPU/display/title.
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT="${VITA_BENCH_OUT:-out/vita/bench-fetch}"
CXX="${CXX:-g++}"
mkdir -p "$OUT"
flags=(-std=c++17 -O2 -Wall -Wextra -Werror -I vita/include)
objects=()
for file in guest_memory kernel_memory gpu_ring graphics_device render_core; do
    "$CXX" "${flags[@]}" -c "vita/src/$file.cpp" -o "$OUT/$file.o"
    objects+=("$OUT/$file.o")
done
"$CXX" "${flags[@]}" tools/vita/bench-rgba8.cpp vita/src/xenos_fetch.cpp "${objects[@]}" -o "$OUT/current"
if [[ -n "${VITA_FETCH_BASELINE:-}" ]]; then
    git show "${VITA_FETCH_BASELINE}:vita/src/xenos_fetch.cpp" > "$OUT/baseline.cpp"
    "$CXX" "${flags[@]}" tools/vita/bench-rgba8.cpp "$OUT/baseline.cpp" "${objects[@]}" -o "$OUT/baseline"
    for run in 1 2 3; do
        echo -n "baseline: "; "$OUT/baseline"
        echo -n "current:  "; "$OUT/current"
    done
else
    "$OUT/current"
fi
