#!/usr/bin/env python3
"""Owner-local feedback-directed ARM build overlay (no game data in source control).

Watchdog PCs identify *safepoints*, not instruction-level samples or exact time
percentages. Select a bounded number of hot generated functions/TUs and apply
GCC O3 only to their existing bodies. Preserve MMIO, safepoints, weak aliases,
FP semantics and the D3D entry-hook overlay. Output only changed TUs, compile
with the original generated directory on the include path at the usual -Os.
"""
import argparse
import collections
import json
import pathlib
import re

FUNCTION = re.compile(r"(?m)^DEFINE_REX_FUNC\((\w+)\)\s*\{")
CHECKPOINT = re.compile(r"(?m)^\s*VITA_REX_EXEC\(base\)\.checkpoint\(0x([0-9a-fA-F]{8})u\);")
HEARTBEAT = re.compile(r"^AOT HEARTBEAT seq=(\d+) stalled=(\d+)s .*?\bpc=([0-9a-fA-F]{8})\b")
PUSH = '#pragma GCC push_options\n#pragma GCC optimize ("O3")\n'
POP = '#pragma GCC pop_options\n'


def functions(text):
    starts = list(FUNCTION.finditer(text))
    return [(m[1], m.start(), starts[i+1].start() if i+1 < len(starts) else len(text),
             {int(x[1], 16) for x in CHECKPOINT.finditer(text, m.end(),
                         starts[i+1].start() if i+1 < len(starts) else len(text))})
            for i, m in enumerate(starts)]


def samples(log):
    counts = collections.Counter()
    previous = None
    for line in log:
        m = HEARTBEAT.match(line)
        if not m:
            continue
        sequence, stalled, pc = int(m[1]), int(m[2]), int(m[3], 16)
        if not stalled and sequence != previous and pc:
            counts[pc] += 1
        previous = sequence
    return counts


def choose(records, counts, max_functions, max_units):
    owners = collections.defaultdict(set)
    for unit, name, sites in records:
        for site in sites:
            owners[site].add((unit, name))
    weights = collections.Counter()
    unmatched = ambiguous = 0
    for pc, count in counts.items():
        matches = owners[pc]
        if not matches:
            unmatched += count
        elif len(matches) != 1:
            ambiguous += count
        else:
            weights[next(iter(matches))] += count
    selected = {}
    for (unit, name), count in sorted(weights.items(), key=lambda kv: (-kv[1], kv[0])):
        if sum(map(len, selected.values())) >= max_functions:
            break
        if unit not in selected and len(selected) >= max_units:
            continue
        selected.setdefault(unit, {})[name] = count
    return selected, unmatched, ambiguous


def specialize(text, names):
    if PUSH in text:
        raise ValueError("input already contains profile overlay")
    edits = []
    seen = set()
    for name, start, end, _ in functions(text):
        if name not in names:
            continue
        if name in seen:
            raise ValueError("duplicate generated function: " + name)
        seen.add(name)
        edits += [(start, PUSH), (end, "\n" + POP)]
    if seen != set(names):
        raise ValueError("missing generated functions")
    # End/start offsets may be identical for adjacent hot functions:
    # pop the previous function before pushing the next.
    inserts = collections.defaultdict(list)
    for pos, value in edits:
        inserts[pos].append(value)
    for pos in sorted(inserts, reverse=True):
        text = text[:pos] + ''.join(sorted(inserts[pos], key=lambda x: x == PUSH)) + text[pos:]
    return text


def build(source, overlay, log, output, max_functions=16, max_units=4):
    source, output = source.resolve(), output.resolve()
    if not source.is_dir() or output.exists() or source in output.parents:
        raise ValueError("output must be new and outside generated input")
    units = sorted(source.glob("*_recomp.*.cpp"))
    if not units:
        raise ValueError("missing generated compilation units")
    recs = []
    active = {}
    for p in units:
        active[p.name] = overlay / p.name if overlay and (overlay / p.name).is_file() else p
        for name, _, _, sites in functions(active[p.name].read_text()):
            recs.append((p.name, name, sites))
    with log.open() as f:
        counts = samples(f)
    selected, unmatched, ambiguous = choose(recs, counts, max_functions, max_units)
    if not selected:
        raise ValueError("no unambiguous sampled safepoints in generated sources")
    output.mkdir(parents=True)
    for unit, functions_ in selected.items():
        (output / unit).write_text(specialize(active[unit].read_text(), functions_))
    return {"heartbeat_samples":sum(counts.values()), "unmatched":unmatched, "ambiguous":ambiguous,
            "selected_samples":sum(sum(v.values()) for v in selected.values()), "units":selected}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("source", type=pathlib.Path)
    p.add_argument("log", type=pathlib.Path)
    p.add_argument("output", type=pathlib.Path)
    p.add_argument("--overlay", type=pathlib.Path)
    p.add_argument("--max-functions", type=int, default=16)
    p.add_argument("--max-units", type=int, default=4)
    p.add_argument("--report", type=pathlib.Path)
    a = p.parse_args()
    if not (1 <= a.max_functions <= 256 and 1 <= a.max_units <= 44):
        p.error("invalid bounded optimization budget")
    report = build(a.source, a.overlay, a.log, a.output, a.max_functions, a.max_units)
    if a.report:
        a.report.write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
