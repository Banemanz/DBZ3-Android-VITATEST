#!/usr/bin/env python3
"""Optional owner-local D3D entry hooks for the verified B3 US AOT build.

Addresses are the published Renut hook roles in docs/renut/HOOKMAP_BUDOKAI.md.
Only emits changed TUs; use their original include directory to compile.
Function bodies are never published. Inject after the scheduler checkpoint
so direct AND indirect calls reach hooks without changing dispatch ABI.
"""
import argparse
import pathlib
import re
from prepare_codegen import mask_non_code

ROLES = {
    "82231110":0, "82232630":1, # BlockOnFence, IsFencePending
    "8223BF08":2, "82239380":3, # DrawIndexed, Swap
    "8223DF08":4, "822324F0":5, # Resolve, KickOff
    "82238EC0":6, "8223BA00":7, # SyncPresent, BeginVertices
    "82230EE0":8, "82231328":9, # RingAllocate, AllocateInlineData
    "82235918":10, "8223AD40":11, # CBlocker::Check, ClearF
}
PATTERN = re.compile(r"(?m)^DEFINE_REX_FUNC\(sub_([0-9A-Fa-f]{8})\)\s*\{\s*VITA_REX_EXEC\(base\)\.checkpoint\(0x([0-9A-Fa-f]{8})u\);")
DECL = 'extern bool vita_d3d_entry(unsigned, PPCContext&, uint8_t*);\n'
def instrument(source):
    edits=[]; seen=set()
    for m in PATTERN.finditer(mask_non_code(source)):
        address=m[1].upper()
        if address not in ROLES: continue
        if m[2].upper()!=address: raise ValueError("checkpoint mismatch: "+address)
        if address in seen: raise ValueError("duplicate hook: "+address)
        seen.add(address)
        edits.append((m.end(),f"\n\tif (vita_d3d_entry({ROLES[address]}u, ctx, base)) return;"))
    if not edits:return source,seen
    # The generated first include declares PPCContext.
    match=re.search(r"(?m)^#include [^\n]+\n",source)
    if not match:raise ValueError("missing generated include")
    edits.append((match.end(),DECL))
    for i,insert in sorted(edits,reverse=True):source=source[:i]+insert+source[i:]
    return source,seen

def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("source",type=pathlib.Path)
    ap.add_argument("output",type=pathlib.Path)
    a=ap.parse_args()
    if a.output.exists() or a.source.resolve() in a.output.resolve().parents:
        raise ValueError("output must be new and outside owner-local input")
    result={}; all_seen=set()
    for file in sorted(a.source.glob("*_recomp.*.cpp")):
        out,seen=instrument(file.read_text())
        if all_seen&seen:raise ValueError("duplicate hook across TUs")
        all_seen|=seen
        if seen:result[file.name]=out
    if all_seen!=set(ROLES):raise ValueError("missing hook roles: "+str(set(ROLES)-all_seen))
    a.output.mkdir(parents=True)
    for name,out in result.items():(a.output/name).write_text(out)
    print(f"Verified {len(all_seen)} D3D hook bodies across {len(result)} TUs")
if __name__=="__main__":main()
