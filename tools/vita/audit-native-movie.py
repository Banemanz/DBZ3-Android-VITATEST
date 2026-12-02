#!/usr/bin/env python3
"""Owner-local PE/PPC movie-lifecycle candidate audit; no title bytes emitted.
Find exact string addresses and nearby LIS+ADDI/ORI constructions or pointers
to them, then associate with generated function ranges and direct call edges.
These are *candidates*, not proof of a player ABI or safe hook.
"""
import argparse, json, re, struct
from collections import defaultdict
from bisect import bisect_right
from pathlib import Path

def sections(data):
    if data[:2] != b"MZ":
        raise ValueError("expected decoded PE")
    pe = struct.unpack_from("<I",data,0x3c)[0]
    if data[pe:pe+4] != b"PE\0\0":
        raise ValueError("invalid PE")
    n = struct.unpack_from("<H",data,pe+6)[0]
    sz = struct.unpack_from("<H",data,pe+20)[0]
    base = struct.unpack_from("<I",data,pe+24+28)[0]
    rows=[]
    for i in range(n):
        off=pe+24+sz+i*40
        name=data[off:off+8].rstrip(b"\0").decode()
        virtual,rva,raw,ptr=struct.unpack_from("<IIII",data,off+8)
        if ptr+raw>len(data):
            raise ValueError("invalid PE section bounds")
        rows.append((name,base+rva,data[ptr:ptr+min(raw,virtual)]))
    return rows

def audit(image, generated):
    rows=sections(image)
    labels={}
    # General CRI/MPEG/Sofdec patterns; print offsets and coarse categories.
    for name,base,data in rows:
        if name not in (".rdata",".data"):continue
        for m in re.finditer(rb"[\x20-\x7e]{4,180}",data):
            s=m.group().lower()
            group = ("movie_asset" if b".sfd" in s else
                     "player_create" if b"mwply" in s and b"create" in s else
                     "sofdec" if b"sofdec" in s or b"sfd" in s else None)
            if group: labels[base+m.start()]=group
    # Pointers to strings in initialized read-only/data sections.
    roots=dict(labels)
    for name,base,data in rows:
        if name not in (".rdata",".data"):continue
        for i in range(0,len(data)-3,4):
            addr=struct.unpack_from(">I",data,i)[0]
            if addr in labels:
                roots[base+i]=labels[addr]+":pointer"
    names={}
    edges=defaultdict(set)
    for p in sorted(generated.glob("*_recomp.*.cpp")):
        s=p.read_text()
        funcs=list(re.finditer(r"^DEFINE_REX_FUNC\((?:rex_)?sub_([0-9a-fA-F]{8})\)",s,re.M))
        for i,m in enumerate(funcs):
            addr=int(m.group(1),16); names[addr]=p.name
            body=s[m.end():funcs[i+1].start() if i+1<len(funcs) else len(s)]
            edges[addr].update(int(x,16) for x in re.findall(r"\b(?:rex_)?sub_([0-9a-fA-F]{8})\s*\(\s*ctx\s*,\s*base\s*\)",body))
    starts=sorted(names)
    refs=defaultdict(set)
    text=next((row for row in rows if row[0]==".text"),None)
    if not text or not starts:raise ValueError("missing text or generated functions")
    _,base,code=text
    # Conservative adjacent register construction scan. We do not prove
    # register liveness or branch reachability; report the instruction
    # site and enclosing generated function for manual review.
    for i in range(0,len(code)-3,4):
        word=struct.unpack_from(">I",code,i)[0]
        op=word>>26;rd=(word>>21)&31;ra=(word>>16)&31
        if op not in (14,24,32):continue
        for j in range(max(0,i-32),i,4):
            prior=struct.unpack_from(">I",code,j)[0]
            if prior>>26!=15 or (prior>>16)&31:continue
            reg=(prior>>21)&31
            if reg!=(rd if op==24 else ra):continue
            hi=(prior&0xffff)<<16;lo=word&0xffff
            target=(hi|lo) if op==24 else ((hi+(lo if lo<0x8000 else lo-0x10000))&0xffffffff)
            if target not in roots:continue
            site=base+i;k=bisect_right(starts,site)-1
            if k>=0 and site-starts[k]<=0x4000:
                refs[starts[k]].add((site,target,roots[target]))
    callers=defaultdict(set)
    for f, callees in edges.items():
        for c in callees:callers[c].add(f)
    return {"labels_found":len(labels),"pointer_candidates":len(roots)-len(labels),
        "functions":[{"function":hex(f),"source":names[f],"refs":[{"site":hex(s),"target":hex(t),"category":c} for s,t,c in sorted(refs[f])],
           "direct_callers":[hex(x) for x in sorted(callers[f])],"direct_callees":[hex(x) for x in sorted(edges[f])]}
            for f in sorted(refs)]}

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument("image",type=Path);p.add_argument("generated",type=Path);p.add_argument("output",type=Path)
    a=p.parse_args()
    result=audit(a.image.read_bytes(),a.generated)
    a.output.write_text(json.dumps(result,indent=2)+"\n")
    print(f"{result['labels_found']} movie-related string candidates, {result['pointer_candidates']} pointer candidates, {len(result['functions'])} candidate functions")
if __name__=="__main__":main()
