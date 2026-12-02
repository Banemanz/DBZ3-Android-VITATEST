#!/usr/bin/env python3
"""Extend private movie candidates with bounded call paths to file, audio,
timing and thread imports. Emits only addresses, roles and import names.
No body, asset, or assumption that a candidate is a safe replacement."""
import argparse
from collections import defaultdict, deque
import json
from pathlib import Path
import re

FUNC = re.compile(r"(?m)^DEFINE_REX_FUNC\((?:rex_)?sub_([0-9A-Fa-f]{8})\)")
CALL = re.compile(r"\b(?:rex_)?sub_([0-9A-Fa-f]{8})\s*\(\s*ctx\s*,\s*base\s*\)")
IMP = re.compile(r"\b__imp__(\w+)\s*\(\s*ctx\s*,\s*base\s*\)")
INDIRECT = re.compile(r"REX_CALL_INDIRECT_FUNC\(")
GROUPS = {
    "file": re.compile(r"^(Nt(Create|Open|Read|Close|QueryInformation)File|NtClose)$"),
    "audio": re.compile(r"^(XAudio|XMA|XAudio2|Xma)", re.I),
    "time": re.compile(r"^(KeQuery(SystemTime|PerformanceCounter)|NtQuerySystemTime|KeDelayExecutionThread)"),
    "worker": re.compile(r"^(ExCreateThread|KeWaitFor|NtWaitFor|KeSetEvent|NtSetEvent)"),
}

def index(root):
    edges, imports, indirect, source = {}, {}, {}, {}
    for p in sorted(root.glob("*_recomp.*.cpp")):
        text=p.read_text()
        funcs=list(FUNC.finditer(text))
        for i,m in enumerate(funcs):
            a=int(m[1],16)
            if a in source: raise ValueError(f"duplicate generated function {a:x}")
            body=text[m.end():funcs[i+1].start() if i+1<len(funcs) else len(text)]
            source[a]=p.name
            edges[a]=set(int(x,16) for x in CALL.findall(body))
            imports[a]=set(IMP.findall(body))
            indirect[a]=len(INDIRECT.findall(body))
    return edges,imports,indirect,source

def paths(start,edges,imports,depth):
    seen={start}
    q=deque([(start,[start])])
    results={}
    while q:
        f,path=q.popleft()
        for name in sorted(imports.get(f,())):
            for role,pat in GROUPS.items():
                if pat.search(name) and role not in results:
                    results[role]={"import":name,"path":[hex(x) for x in path]}
        if len(path)>depth:continue
        for c in sorted(edges.get(f,())):
            if c not in seen:
                seen.add(c);q.append((c,path+[c]))
        if len(results)==len(GROUPS):break
    return results

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("candidates",type=Path);p.add_argument("generated",type=Path);p.add_argument("output",type=Path)
    p.add_argument("--depth",type=int,default=7)
    args=p.parse_args()
    if not 1<=args.depth<=12:p.error("bounded depth 1..12")
    data=json.loads(args.candidates.read_text())
    edges,imports,indirect,source=index(args.generated)
    roots={int(f["function"],16) for f in data["functions"]}
    # Examine candidate callers as well; most string anchors are generic
    # lookup/diagnostic routines rather than the actual lifecycle owner.
    roots|={int(c,16) for f in data["functions"] for c in f["direct_callers"]}
    rows=[]
    for f in sorted(roots):
        if f not in source:continue
        result=paths(f,edges,imports,args.depth)
        rows.append({"function":hex(f),"source":source[f],"direct_imports":sorted(imports[f]),
                     "indirect_count":indirect[f],"paths":result})
    args.output.write_text(json.dumps({"indexed":len(source),"candidates":len(rows),"depth":args.depth,
        "functions":rows},indent=2)+"\n")
    counts=defaultdict(int)
    for row in rows:
        for role in row["paths"]:counts[role]+=1
    print(f"Movie lifecycle index: {len(source)} functions, {len(rows)} candidates/callers, reachable roles {dict(counts)}")
if __name__=="__main__":main()
