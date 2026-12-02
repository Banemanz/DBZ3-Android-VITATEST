#!/usr/bin/env python3
"""Static, fail-closed ARMv7 peephole pass for the pinned scheduled ReXGlue output.

Transforms only proved patterns, never guest memory/dispatch/checkpoint or
floating-point semantics. No user profile, game address list or title data.
Keep the owner-local original and build into a new directory.
"""
import argparse
import collections
import json
import pathlib
import re
import shutil
import tempfile

from prepare_codegen import mask_non_code

FUNC = re.compile(r"(?m)^DEFINE_REX_FUNC\((\w+)\)\s*\{")
# ReXGlue replicates a PPC low word in both halves for its 64-bit rotate.
# A <=32-bit mask discards the duplicated upper word.
ROTATE = re.compile(
    r"\b__builtin_rotateleft64\((?P<reg>ctx\.r(?:[0-9]|[12][0-9]|3[01]))\.u32"
    r"\s*\|\s*\(\s*(?P=reg)\.u64\s*<<\s*32\s*\)\s*,\s*"
    r"(?P<shift>\d+)\s*\)\s*&\s*(?P<mask>0[xX][0-9a-fA-F]+)(?![\w.])"
)
CHECKPOINT = re.compile(r"(?m)^[ \t]*VITA_REX_EXEC\(base\)\.checkpoint\([^\n]+")
FIELD = re.compile(r"\bPPCCRRegister\s+(cr[0-7])\s*\{\s*\}\s*;")
OPERAND = r"(?:ctx\.r(?:[0-9]|[12][0-9]|3[01])\.[us](?:32|64)|-?(?:0[xX][0-9a-fA-F]+|[0-9]+))"
PAIR = re.compile(
    rf"(?<![\w.])(?P<cr>cr[0-7])\.compare<(?P<type>u?int(?:32|64)_t)>\("
    rf"\s*(?P<left>{OPERAND})\s*,\s*(?P<right>{OPERAND})\s*,\s*xer\s*\)\s*;"
    rf"\s*if\s*\(\s*(?P<neg>!?)(?P=cr)\.(?P<test>eq|lt|gt)\s*\)"
)
OP = {("eq", ""): "==", ("eq", "!"): "!=", ("lt", ""): "<",
      ("lt", "!"): ">=", ("gt", ""): ">", ("gt", "!"): "<="}

# Only the pinned emitter's exact ordinary RAM operations. Exclude MMIO,
# arbitrary expressions, signed address overflow, calls, labels and
# checkpoints. Comments may span between operations, but any non-code
# token in the actual statement disqualifies it.
WINDOW_LOAD = re.compile(
    r"[ \t]*(?P<dst>(?:ctx\.[rf](?:[0-9]|[12][0-9]|3[01])|temp)\.[us](?:32|64))\s*=\s*"
    r"(?:(?P<cast>int(?:8|16|32|64)_t)\()?REX_LOAD_U(?P<bits>8|16|32|64)\(ctx\.(?P<base>r(?:[0-9]|[12][0-9]|3[01]))\.u32 \+ (?P<offset>-?\d+)\)(?(cast)\));[ \t]*")
WINDOW_STORE = re.compile(
    r"[ \t]*REX_STORE_U(?P<bits>8|16|32|64)\(ctx\.(?P<base>r(?:[0-9]|[12][0-9]|3[01]))\.u32 \+ "
    r"(?P<offset>-?\d+), (?P<value>(?:ctx\.[rf](?:[0-9]|[12][0-9]|3[01])|temp)\.[us](?:8|16|32|64))\);[ \t]*")

# A straight-line integer assignment cannot observe memory/guest scheduling.
# Do not carry a token over a write to its base, or a call, branch, label,
# MMIO, unknown expression, signed division, or any possible memory access.
PURE_REG = r"ctx\.r(?:[0-9]|[12][0-9]|3[01])\.[us](?:8|16|32|64)"
PURE_ATOM = rf"(?:{PURE_REG}|-?(?:0[xX][0-9a-fA-F]+|[0-9]+)(?:[uUlL]{{0,3}}))"
PURE_ASSIGN = re.compile(rf"[ \t]*(?P<dst>{PURE_REG})\s*=\s*{PURE_ATOM}(?:\s*(?:[+&|^-])\s*{PURE_ATOM})?;[ \t]*")

# The pinned emitter spills single-precision floating-point loads through
# a local union and uses a separate conversion assignment. Keep the
# conversion in place (including guest rounding), only reuse RAM lookup.
FP_BRIDGE = re.compile(r"[ \t]*(?:ctx\.f(?:[0-9]|[12][0-9]|3[01])\.f64 = double\(temp\.f32\)|temp\.f32 = float\(ctx\.f(?:[0-9]|[12][0-9]|3[01])\.f64\));[ \t]*")
LR_BRIDGE = re.compile(r"[ \t]*ctx\.lr = ctx\.r(?:[0-9]|[12][0-9]|3[01])\.u64;[ \t]*")

def pure_bridge(line):
    return PURE_ASSIGN.fullmatch(line) or FP_BRIDGE.fullmatch(line) or LR_BRIDGE.fullmatch(line)

def window_rewrites(body, original):
    """Fuse >=3 RAM ops or adjacent homogeneous pairs; preserve fault order."""
    run, edits = [], []
    bridges = 0
    stats = collections.Counter()
    def flush():
        nonlocal bridges
        pair = (len(run)==2 and run[0][3]==run[1][3] and
                all(not line.strip() or pure_bridge(line) for line in body[run[0][1]:run[1][0]].splitlines()))
        if len(run) >= 3 or pair:
            lo = min(int(m["offset"]) for _, _, m, _ in run)
            hi = max(int(m["offset"])+int(m["bits"])//8 for _, _, m, _ in run)
            if hi-lo <= 4096:
                a = run[0][0]
                b = run[-1][1]
                access = "write" if any(store for _, _, _, store in run) else "read"
                changed = []
                pos = a
                for start, end, m, store in run:
                    delta = int(m["offset"])-lo
                    ty = "uint"+m["bits"]+"_t"
                    changed.append(original[pos:start])
                    if store:
                        changed.append(f"\tVITA_REX_MEM.window_store<{ty}>(vita_span, {delta}u, {ty}({m['value']}));")
                    else:
                        value = f"VITA_REX_MEM.window_load<{ty}>(vita_span, {delta}u)"
                        if m["cast"]:
                            value = f"{m['cast']}({value})"
                        changed.append(f"\t{m['dst']} = {value};")
                    pos = end
                prologue = (f"\t{{ const auto vita_span = VITA_REX_MEM.aot_window(ctx.{run[0][2]['base']}.u32 + "
                            f"uint32_t({lo}), {hi-lo}u, ::vita_recomp::Access::{access});\n")
                edits.append((a,b,prologue+"".join(changed)+"\n\t}"))
                stats["ram_windows"] += 1
                if pair: stats["ram_window_pairs"] += 1
                stats["ram_window_fp_raw_ops"] += sum(
                    ("ctx.f" in (m["value"] if store else m["dst"]) or "temp." in (m["value"] if store else m["dst"])) for _,_,m,store in run)
                stats["ram_window_operations"] += len(run)
                stats["ram_window_bridged_assignments"] += sum(1 for a,b in zip(run,run[1:]) for line in body[a[1]:b[0]].splitlines() if pure_bridge(line))
                stats["ram_window_page_walks_avoided"] += len(run)-1
        run.clear()
        bridges = 0
    pos = 0
    boundary = True
    for line in body.splitlines(keepends=True):
        end = pos+len(line.rstrip("\r\n"))
        m = WINDOW_LOAD.fullmatch(body[pos:end])
        store = False
        if not m:
            m = WINDOW_STORE.fullmatch(body[pos:end])
            store = bool(m)
        if m and boundary and original[pos:end] == body[pos:end] and -32768 <= int(m["offset"]) <= 32767:
            if run and (m["base"] != run[-1][2]["base"] or len(run)>=64):
                flush()
            run.append((pos,end,m,store))
            bridges=0
            # Writing the address register terminates the window AFTER the
            # load. All preceding addresses still refer to the old base.
            if not store and m["dst"].startswith("ctx."+m["base"]+"."):
                flush()
        elif line.strip() or (original[pos:end].strip() and not original[pos:end].lstrip().startswith("//")):
            pure=pure_bridge(body[pos:end])
            if (run and boundary and pure and bridges<12 and original[pos:end]==body[pos:end]
                    and not body[pos:end].lstrip().startswith("ctx."+run[-1][2]["base"]+".")):
                bridges+=1
            else:
                flush()
        if line.strip():
            boundary = line.rstrip().endswith((";", "{", "}", ":"))
        pos += len(line)
    flush()
    return edits, stats

def rewrite(text):
    masked = mask_non_code(text)
    stats = collections.Counter()
    edits = []
    funcs = list(FUNC.finditer(masked))
    for n, fn in enumerate(funcs):
        start = fn.end()
        stop = funcs[n+1].start() if n+1 < len(funcs) else len(masked)
        body = masked[start:stop]
        stats["functions"] += 1
        windows, window_stats = window_rewrites(body, text[start:stop])
        edits.extend((start+a,start+b,r) for a,b,r in windows)
        stats.update(window_stats)
        for r in ROTATE.finditer(body):
            # Insist on the normal emitted assignment expression ending
            # immediately after the mask. Do not parse arbitrary C++ precedence.
            if int(r["shift"]) > 63 or int(r["mask"], 16) > 0xffffffff:
                continue
            if not re.match(r"[^\S\n]*;", body[r.end():r.end()+20]):
                continue
            # The rotate is the entire assignment RHS, so surrounding
            # operator precedence cannot change.
            prefix = body[body.rfind("\n", 0, r.start())+1:r.start()]
            if not re.fullmatch(r"[ \t]*ctx\.r(?:[0-9]|[12][0-9]|3[01])\.u64\s*=\s*", prefix):
                continue
            # No skipped non-code inside the expression, or nonstandard token.
            span = text[start+r.start():start+r.end()]
            if span != r[0]:
                continue
            repl = f"(std::rotl(uint32_t({r['reg']}.u32), {int(r['shift']) % 32}) & uint32_t({r['mask']}))"
            edits.append((start+r.start(), start+r.end(), repl))
            stats["word_rotates"] += 1

        pairs = collections.defaultdict(list)
        for pair in PAIR.finditer(body):
            if not body[body.rfind("\n", 0, pair.start())+1:pair.start()].strip():
                pairs[pair["cr"]].append(pair)
        for declaration in FIELD.finditer(body):
            field = declaration[1]
            ps = pairs[field]
            if not ps:
                continue
            # Conservative lexical non-escape/liveness proof: ALL uses of this
            # local must be the declaration, a matched comparison, or its
            # immediate consuming branch. Any raw(), set, address escape,
            # multiple consumer, label, call or other use prevents this field
            # from being rewritten. Every executed branch has its compare
            # immediately before it; no intervening write/exception/call.
            uses = list(re.finditer(rf"\b{field}\b", body))
            allowed = {declaration.start(1)}
            for p in ps:
                allowed.add(p.start("cr"))
                # The backreference is the only other use in PAIR.
                allowed.add(p.start("test") - len(field) - 1)
            if {u.start() for u in uses} != allowed:
                stats["retained_cr_fields"] += 1
                continue
            # Retain declaration as [[maybe_unused]]? Removing it is exact,
            # and the compiler eliminates unused xer automatically.
            edits.append((start+declaration.start(), start+declaration.end(), ""))
            for p in ps:
                a = p.start()
                semi = body.index(";", a)
                # Only remove the compare statement, keep intervening comments.
                edits.append((start+a, start+semi+1, ""))
                branch = re.search(r"\bif\s*\(", body[semi+1:p.end()])
                assert branch
                b = semi+1+branch.start()
                ty, left, right = p["type"], p["left"], p["right"]
                op = OP[p["test"], p["neg"]]
                edits.append((start+b, start+p.end(),
                              f"if (static_cast<{ty}>({left}) {op} static_cast<{ty}>({right}))"))
                stats["integer_branch_pairs"] += 1
            stats["elided_cr_fields"] += 1
    buf = []
    pos = 0
    for a, b, replacement in sorted(edits):
        if a < pos:
            raise ValueError("overlapping static rewrites")
        buf.extend((text[pos:a], replacement))
        pos = b
    buf.append(text[pos:])
    result = "".join(buf)
    # Explicit invariant, not just a count: never change any checkpoint,
    # function definition or injected native hook statement.
    protected = re.compile(r"(?m)^DEFINE_REX_FUNC\([^\n]+|^[ \t]*VITA_REX_EXEC\(base\)\.checkpoint\([^\n]+|^[ \t]*if \(vita_d3d_entry\([^\n]+")
    if protected.findall(text) != protected.findall(result):
        raise ValueError("changed protected generated statement")
    return result, stats

def prepare(src, dst, overlay=None):
    src, dst = src.resolve(), dst.resolve()
    if dst.exists() or not src.is_dir() or src in dst.parents or src == dst:
        raise ValueError("output must be a new directory outside source")
    all_files = list(src.glob("*"))
    if any(f.is_symlink() for f in all_files):
        raise ValueError("symlink in generated inputs")
    units = sorted(src.glob("*_recomp.*.cpp"))
    init = list(src.glob("*_init.cpp"))
    if not units or len(init) != 1:
        raise ValueError("missing generated units or init")
    overlays = {}
    if overlay:
        overlays = {f.name: f for f in overlay.glob("*.cpp")}
        if not set(overlays) <= {f.name for f in units} or any(f.is_symlink() for f in overlays.values()):
            raise ValueError("unexpected hook overlay file")
        for f in units:
            if f.name in overlays:
                original, replacement = f.read_text(), overlays[f.name].read_text()
                # Overlay must preserve original guest entry/checkpoint inventory.
                if FUNC.findall(original) != FUNC.findall(replacement):
                    raise ValueError("hook overlay function inventory differs")
                if CHECKPOINT.findall(mask_non_code(original)) != CHECKPOINT.findall(mask_non_code(replacement)):
                    raise ValueError("hook overlay checkpoint inventory differs")
    dst.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dst.parent, prefix=".armv7-source-") as temp:
        root = pathlib.Path(temp) / "source"
        shutil.copytree(src, root)
        aggregate = collections.Counter()
        for f in units:
            source = overlays.get(f.name, f).read_text(encoding="utf-8")
            result, stats = rewrite(source)
            (root / f.name).write_text(result, encoding="utf-8")
            aggregate.update(stats)
        root.rename(dst)
    return {"units": len(units)+1, "hook_units": len(overlays), **aggregate}

def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("source", type=pathlib.Path)
    ap.add_argument("output", type=pathlib.Path)
    ap.add_argument("--overlay", type=pathlib.Path)
    ap.add_argument("--report", type=pathlib.Path)
    a = ap.parse_args()
    result = prepare(a.source, a.output, a.overlay)
    if a.report:
        a.report.write_text(json.dumps(result, indent=2, sort_keys=True)+"\n")
    print(json.dumps(result, sort_keys=True))

if __name__ == "__main__":
    main()
