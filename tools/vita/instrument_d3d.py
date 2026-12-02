#!/usr/bin/env python3
"""Optional owner-local D3D entry hooks for the verified B3 US AOT build.

Addresses include the published Renut hook roles and owner-verified SDK packet emitter helpers.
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
    "8223E7C8":12, "8223EB60":13, # masked register / float constant uploads
    "8223EA08":14, "8223E888":15, # fetch / special register uploads
}
PATTERN = re.compile(r"(?m)^DEFINE_REX_FUNC\(sub_([0-9A-Fa-f]{8})\)\s*\{\s*VITA_REX_EXEC\(base\)\.checkpoint\(0x([0-9A-Fa-f]{8})u\);")
DECL = 'extern bool vita_d3d_entry(unsigned, PPCContext&, uint8_t*);\n'
TAIL_DECL = 'extern bool vita_d3d_tail(unsigned, PPCContext&, uint8_t*);\n'
# Real SDK continuation labels, only after the original dirty flush and
# allocator/kickoff. Match the first live instruction and epilogue as well.
TAILS = {
    "8223BA00": ("8223BCE8", "8223BEB4", 7),
    "8223BF08": ("8223C198", "8223C374", 2),
}
def instrument_tail(body, address, helper="vita_d3d_tail"):
    if address not in TAILS:return body
    start, end, role=TAILS[address]
    marker=f"loc_{start}:\n"
    exit_marker=f"loc_{end}:\n"
    if body.count(marker)!=1 or body.count(exit_marker)!=1 or body.index(marker)>=body.index(exit_marker):
        raise ValueError("missing/ambiguous continuation: "+address)
    at=body.index(marker)+len(marker)
    injection=f"\tif ({helper}({role}u, ctx, base)) goto loc_{end};\n"
    after=body[at:]
    if after.startswith(injection):return body
    if not after.startswith("\t// li r11,8450\n\tctx.r11.s64 = 8450;"):
        raise ValueError("continuation instruction mismatch: "+address)
    stack=176 if role==7 else 208
    if f"{exit_marker}\t// addi r1,r1,{stack}\n" not in body:
        raise ValueError("continuation epilogue mismatch: "+address)
    return body[:at]+injection+body[at:]

def instrument(source):
    edits=[]; seen=set()
    masked=mask_non_code(source)
    for m in PATTERN.finditer(masked):
        address=m[1].upper()
        if address not in ROLES: continue
        if m[2].upper()!=address: raise ValueError("checkpoint mismatch: "+address)
        if address in seen: raise ValueError("duplicate hook: "+address)
        seen.add(address)
        existing=re.match(r"\s*if \(vita_d3d_entry\((\d+)u, ctx, base\)\) return;",source[m.end():])
        if address in TAILS:
            # Generated functions are top-level and the closing brace is
            # unindented; no unrelated function may contain a hook label.
            end=masked.find("\n}",m.end())
            if end<0:raise ValueError("missing function end: "+address)
            body=source[m.start():end]
            new=instrument_tail(body,address)
            if new!=body:
                label=TAILS[address][0]
                start=m.start()+body.index(f"loc_{label}:\n")+len(f"loc_{label}:\n")
                insert=new[start-m.start():start-m.start()+len(new)-len(body)]
                edits.append((start,insert))
        if existing:
            if int(existing[1])!=ROLES[address]:raise ValueError("hook role mismatch: "+address)
            continue
        edits.append((m.end(),f"\n\tif (vita_d3d_entry({ROLES[address]}u, ctx, base)) return;"))
    if not edits:return source,seen
    # The generated first include declares PPCContext.
    match=re.search(r"(?m)^#include [^\n]+\n",source)
    if not match:raise ValueError("missing generated include")
    if DECL not in source:edits.append((match.end(),DECL))
    if seen & TAILS.keys() and TAIL_DECL not in source:edits.append((match.end(),TAIL_DECL))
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
        original=file.read_text()
        out,seen=instrument(original)
        if all_seen&seen:raise ValueError("duplicate hook across TUs")
        all_seen|=seen
        if out!=original:result[file.name]=out
    if all_seen!=set(ROLES):raise ValueError("missing hook roles: "+str(set(ROLES)-all_seen))
    a.output.mkdir(parents=True)
    for name,out in result.items():(a.output/name).write_text(out)
    print(f"Verified {len(all_seen)} D3D hook bodies; {len(result)} changed TUs")
if __name__=="__main__":main()
