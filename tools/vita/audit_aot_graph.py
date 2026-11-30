#!/usr/bin/env python3
"""Conservative direct-call reachability for a local generated core.

Indirect calls, callbacks, branch conditions and guest data are NOT solved.
This identifies potential paths and static support priorities, not proof
that an import is executed or that an unlisted import is unreachable.
"""
import argparse
import collections
import json
import pathlib
import re
from instrument_codegen import FUNCTION, IMPORT, mapping
from prepare_codegen import mask_non_code

CALL=re.compile(r"\b(\w+)\s*\(\s*ctx\s*,\s*base\s*\)")
INDIRECT=re.compile(r"\bREX_CALL_INDIRECT_FUNC\s*\(")

def canonical(name):
    return name[4:] if name.startswith("rex_sub_") else name

def scan(directory):
    edges={};imports={};dynamic={}
    init=list(directory.glob("*_init.cpp"))
    if len(init)!=1:raise ValueError("expected one generated mapping table")
    addresses=mapping(init[0].read_text())
    for p in sorted(directory.glob("*_recomp.*.cpp")):
        masked=mask_non_code(p.read_text())
        functions=list(FUNCTION.finditer(masked))
        for i,f in enumerate(functions):
            name=canonical(f[1])
            body=masked[f.end():functions[i+1].start() if i+1<len(functions) else len(masked)]
            if name in edges:raise ValueError("duplicate generated function "+name)
            edges[name]={canonical(x[1]) for x in CALL.finditer(body) if not x[1].startswith("__imp__")}
            imports[name]=set(IMPORT.findall(body))
            dynamic[name]=len(INDIRECT.findall(body))
    return addresses,edges,imports,dynamic

def reachable(edges,roots):
    parents={x:None for x in roots}
    q=collections.deque(roots)
    while q:
        x=q.popleft()
        for y in sorted(edges.get(x,())):
            if y in edges and y not in parents:parents[y]=x;q.append(y)
    return parents

def shortest_path(name,parents):
    path=[]
    while name is not None:path.append(name);name=parents[name]
    return path[::-1]

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("generated",type=pathlib.Path)
    p.add_argument("unresolved",type=pathlib.Path)
    p.add_argument("--entry",required=True,type=lambda x:int(x,0))
    p.add_argument("--json",type=pathlib.Path)
    a=p.parse_args()
    addresses,edges,imports,dynamic=scan(a.generated)
    names=[canonical(name) for name,addr in addresses.items() if addr==a.entry]
    roots=[name for name in names if name in edges]
    if not roots:raise ValueError("entry is not a recognized generated function")
    parents=reachable(edges,roots)
    missing={x[7:] for x in a.unresolved.read_text().splitlines() if x.startswith("__imp__")}
    root=pathlib.Path(__file__).resolve().parents[2]
    for file in ("kernel_imports.def","xam_imports.def"):
        missing-=set(re.findall(r"VITA_(?:KERNEL|XAM)_IMPORT\([^,]+,\s*(\w+)\)",(root/"vita/include/vita_recomp"/file).read_text()))
    rows=[]
    for name in sorted(missing):
        callers=[f for f,im in imports.items() if name in im]
        reached=[f for f in callers if f in parents]
        best=min((shortest_path(f,parents) for f in reached),key=len,default=[])
        rows.append({"import":name,"callers":len(callers),"directly_reachable_callers":len(reached),"shortest_direct_path":best})
    report={"entry":hex(a.entry),"total_functions":len(edges),"direct_reachable":len(parents),
        "reachable_indirect_sites":sum(dynamic[n] for n in parents),"unresolved":rows}
    if a.json:a.json.write_text(json.dumps(report,indent=2)+"\n")
    print(f"Directly reachable functions from entry: {len(parents)}/{len(edges)}; indirect sites in reachable functions: {report['reachable_indirect_sites']}")
    for row in sorted(rows,key=lambda r:(not r["directly_reachable_callers"],-r["directly_reachable_callers"],r["import"])):
        print(f"{row['directly_reachable_callers']:2}/{row['callers']:2} reachable callers {row['import']}")
if __name__=="__main__":main()
