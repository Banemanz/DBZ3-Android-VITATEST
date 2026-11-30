#!/usr/bin/env python3
"""Link already-compiled local AOT objects, never producing game code.
Emit fail-closed ABI wrappers only for missing runtime import functions.
"""
import pathlib
import re
import subprocess
import sys
if len(sys.argv)<4:
    raise SystemExit("usage: prepare-local-aot-link.py NM OUTPUT OBJECT...")
nm,out,*objects=sys.argv[1:]
undefined,defined=set(),set()
for line in subprocess.check_output([nm,"-P","-g",*objects],text=True).splitlines():
    fields=line.split()
    if len(fields)<2 or len(fields[1])!=1: continue
    name,kind=fields[:2]
    if kind in ("U","w","v"): undefined.add(name)
    else: defined.add(name)
for p in ("kernel_imports.def","xam_imports.def"):
    for name in re.findall(r"VITA_(?:KERNEL|XAM)_IMPORT\([^,]+,\s*(\w+)\)",(pathlib.Path("vita/include/vita_recomp")/p).read_text()):
        defined.add("__imp__"+name)
missing=sorted(x for x in (undefined-defined) if x.startswith("__imp__"))
if any(not re.fullmatch(r"__imp__\w+",x) for x in missing): raise SystemExit("invalid import name")
with open(out,"w") as f:
    f.write("#include <rex/ppc/context.h>\n#include <stdexcept>\n#include <cstdio>\n")
    for x in missing:
        f.write(f'extern "C" void {x}(PPCContext&,uint8_t*) {{ throw std::runtime_error("UNSUPPORTED IMPORT: {x[7:]}"); }}\n')
print(f"Local AOT link: {len(objects)} objects, {len(missing)} fail-closed runtime imports")
