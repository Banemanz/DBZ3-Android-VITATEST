#!/usr/bin/env python3
"""Compare local generated imports/branch CFG to implemented runtime exports.

Use a private instrument_codegen report and compile-generated-audit unresolved
inventory. The output is a prioritized implementation checklist, not a
statement that an implemented API is complete or reached at runtime.
"""
import argparse
import collections
import json
import pathlib
import re

def category(name):
    if name.startswith(("Io","Stfs","Nt","Ob")):return "object/filesystem/driver"
    if name.startswith(("XeCrypt","XeKeys")):return "cryptography/key service"
    if name.startswith(("Rtl","__C_specific")):return "exception/RTL"
    if name.startswith(("Xam","XMsg")):return "XAM/platform"
    if name.startswith(("Ke","Kf","Ex")):return "kernel/scheduling"
    if name.startswith(("Vd","D3D")):return "graphics"
    if name.startswith(("XMA","XAudio")):return "audio"
    return "other"

def compare(report,unresolved,exports):
    calls=report["import_call_sites"]
    linked={x[7:] for x in unresolved if x.startswith("__imp__")}
    groups=collections.defaultdict(list)
    for name in sorted(linked|set(calls)):
        state="runtime" if name in exports else "unresolved" if name in linked else "generated/indirect"
        groups[category(name)].append({"name":name,"state":state,"direct_calls":calls.get(name,0)})
    return {"cfg":report["stats"],"linked_imports":len(linked),
            "unresolved_imports":len(linked-exports),"runtime_imports":len(linked&exports),
            "groups":{k:sorted(v,key=lambda x:(x["state"]!="unresolved",-x["direct_calls"],x["name"])) for k,v in sorted(groups.items())}}

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("cfg",type=pathlib.Path)
    p.add_argument("unresolved",type=pathlib.Path)
    p.add_argument("--json",type=pathlib.Path)
    a=p.parse_args()
    root=pathlib.Path(__file__).resolve().parents[2]
    exports=set()
    for file in ("kernel_imports.def","xam_imports.def"):
        exports.update(re.findall(r"VITA_(?:KERNEL|XAM)_IMPORT\([^,]+,\s*(\w+)\)",(root/"vita/include/vita_recomp"/file).read_text()))
    report=compare(json.loads(a.cfg.read_text()),a.unresolved.read_text().splitlines(),exports)
    if a.json:a.json.write_text(json.dumps(report,indent=2)+"\n")
    print("CFG:",json.dumps(report["cfg"],sort_keys=True))
    print(f"Linked imports {report['linked_imports']}; implemented {report['runtime_imports']}; unresolved {report['unresolved_imports']}")
    for family,items in report["groups"].items():
        missing=[x for x in items if x["state"]=="unresolved"]
        if missing:
            print(f"{family}: {len(missing)} unresolved")
            for x in missing:print(f"  {x['direct_calls']:3} direct sites  {x['name']}")
if __name__=="__main__":main()
