#!/usr/bin/env python3
"""Install cooperative scheduler safepoints in local ReXGlue C++ output.

The compiler emits goto-based CFGs rather than C++ loops. Mark every
backward-target block once, including self-loops and switch dispatch.
No guest instruction, conditional expression, memory value or branch is
rewritten. The original locally generated tree is never changed.
"""
import argparse
import collections
import json
import pathlib
import re
import shutil
import tempfile
from prepare_codegen import mask_non_code

FUNCTION = re.compile(r"(?m)^DEFINE_REX_FUNC\((\w+)\)\s*\{")
LABEL = re.compile(r"(?m)^\s*(loc_[0-9a-fA-F]{8}):")
GOTO = re.compile(r"\bgoto\s+(\w+)\s*;")
PROLOGUE = re.compile(r"\bREX_FUNC_PROLOGUE\s*\(\s*\)\s*;")
IMPORT = re.compile(r"\b__imp__(\w+)\s*\(")
MMIO = re.compile(r"\bREX_MM_(?:LOAD|STORE)_U(?:8|16|32|64)\s*\(")

def mapping(source):
    return {name:int(addr,16) for addr,name in
            re.findall(r"\{\s*(0x[0-9a-fA-F]+)\s*,\s*(\w+)\s*\}",source)}

def instrument(text, addresses, filename):
    masked=mask_non_code(text)
    fn=list(FUNCTION.finditer(masked))
    stats=collections.Counter()
    imports=collections.Counter()
    edits=[]
    for i,m in enumerate(fn):
        start=m.end()
        end=fn[i+1].start() if i+1<len(fn) else len(masked)
        name=m[1]
        body=masked[start:end]
        stats["functions"]+=1
        # All normal generated bodies have a prologue. Tiny SDK save/restore
        # helpers may be unmapped; still instrument their backedge labels.
        addr=addresses.get(name)
        if addr is None:
            suffix=re.search(r"sub_([0-9a-fA-F]{8})$",name)
            addr=int(suffix[1],16) if suffix else 0
        for pro in PROLOGUE.finditer(body):
            edits.append((start+pro.start(),start+pro.end(),
                f"VITA_REX_EXEC(base).checkpoint(0x{addr:08X}u);"))
            stats["entry_sites"]+=1
            if not addr:stats["unknown_entry_pc"]+=1
        labels={l[1]:l.end() for l in LABEL.finditer(body)}
        backward=set()
        for g in GOTO.finditer(body):
            stats["branches"]+=1
            if g[1] not in labels:
                raise ValueError(f"{filename}:{name}: unresolved local branch {g[1]}")
            if labels[g[1]]<=g.start():
                stats["backward_edges"]+=1
                backward.add(g[1])
        for target in backward:
            pos=start+labels[target]
            edits.append((pos,pos,f"\n\tVITA_REX_EXEC(base).checkpoint(0x{target[4:]}u);"))
            stats["loop_sites"]+=1
        imports.update(x[1] for x in IMPORT.finditer(body))
        stats["mmio_sites"]+=len(list(MMIO.finditer(body)))
    for a,b,s in sorted(edits,reverse=True):text=text[:a]+s+text[b:]
    return text,stats,imports

def prepare(src,dst):
    src=src.resolve();dst=dst.resolve()
    if not src.is_dir() or dst.exists() or src==dst or src in dst.parents:
        raise ValueError("choose a new output directory outside the generated source")
    inits=list(src.glob("*_init.cpp"))
    if len(inits)!=1:raise ValueError("expected one generated mapping table")
    addresses=mapping(inits[0].read_text())
    totals=collections.Counter();imports=collections.Counter()
    dst.parent.mkdir(parents=True,exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dst.parent,prefix=".vita-cfg-") as tmp:
        root=pathlib.Path(tmp)/"generated";shutil.copytree(src,root)
        for path in sorted(root.glob("*_recomp.*.cpp")):
            s,stats,calls=instrument(path.read_text(),addresses,path.name)
            path.write_text(s);totals.update(stats);imports.update(calls)
        if not totals["functions"] or not totals["entry_sites"]:
            raise ValueError("no recognized generated function bodies")
        root.rename(dst)
    return {"stats":dict(totals),"import_call_sites":dict(imports)}

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("source",type=pathlib.Path)
    p.add_argument("output",type=pathlib.Path)
    p.add_argument("--report",type=pathlib.Path)
    a=p.parse_args()
    report=prepare(a.source,a.output)
    if a.report:a.report.write_text(json.dumps(report,indent=2,sort_keys=True)+"\n")
    print(json.dumps(report["stats"],sort_keys=True))
if __name__=="__main__":main()
