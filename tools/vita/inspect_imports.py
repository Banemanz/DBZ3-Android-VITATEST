#!/usr/bin/env python3
"""Inventory Xbox kernel/XAM imports from a local XEX and its mapped image.

Both files remain local. Output is API metadata only, never executable bytes.
Pass the image produced by the repository's existing tools/xex-image reader.
"""
import argparse
import collections
import json
import pathlib
import re
import struct

def inspect(xex, image, sdk):
    def u32(o): return struct.unpack_from(">I", xex, o)[0]
    if len(xex)<24 or xex[:4]!=b"XEX2":
        raise ValueError("not XEX2")
    limit=u32(8); sec=u32(16); count=u32(20)
    if not (24+8*count<=limit<=len(xex) and sec+0x184<=limit):
        raise ValueError("truncated XEX header")
    opt={u32(24+i*8):u32(28+i*8) for i in range(count)}
    base=u32(sec+0x110)
    if len(image)!=u32(sec+4):
        raise ValueError("mapped image size mismatch")
    off=opt[0x103ff]
    if off+12>limit:
        raise ValueError("truncated imports")
    size, strings, num=struct.unpack_from(">III",xex,off)
    if size<12 or off+size>limit or strings>size-12 or num>256:
        raise ValueError("invalid import table")
    string_end=off+12+strings
    p=off+12; names=[]
    for _ in range(num):
        end=xex.find(b"\0",p,string_end)
        if end<0:
            raise ValueError("invalid library name")
        names.append(xex[p:end].decode("ascii"))
        p=off+12+((end-(off+12)+4)//4)*4
    p=string_end
    result=[]
    while p<off+size:
        if p+40>off+size:
            raise ValueError("truncated library")
        length=u32(p)
        idx, records=struct.unpack_from(">HH",xex,p+36)
        idx &=255
        if not (40+4*records<=length<=off+size-p and idx<len(names)):
            raise ValueError("invalid import library")
        library=names[idx]
        module=library.split(".")[0]
        exports={}
        if module in ("xam","xboxkrnl","xbdm"):
            table=sdk/"src"/"kernel"/module/"export_table.inc"
            exports={int(o,16):(name,kind) for o,name,kind in re.findall(
                r"XE_EXPORT\(\w+,\s*(0x[0-9a-fA-F]+),\s*(\w+),\s*(\w+)\)",table.read_text())}
        distinct=collections.defaultdict(set)
        for i in range(records):
            va=u32(p+40+4*i)
            if not va: continue
            rva=va-base
            if not 0<=rva<=len(image)-4:
                raise ValueError("import record points outside image")
            value=struct.unpack_from(">I",image,rva)[0]
            kind=value>>24
            if kind not in (0,1):
                raise ValueError("unknown import record type")
            distinct[value&65535].add(kind)
        result.append({"library":library,"records":records,
            "imports":[{"ordinal":o,"name":exports.get(o,("unknown","unknown"))[0],
                        "kind":exports.get(o,("unknown","unknown"))[1],
                        "record_types":sorted(distinct[o])} for o in sorted(distinct)]})
        p+=length
    return {"image_bytes":len(image),"entry":opt.get(0x10100),"libraries":result}

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("xex",type=pathlib.Path)
    p.add_argument("image",type=pathlib.Path)
    p.add_argument("sdk",type=pathlib.Path)
    a=p.parse_args()
    print(json.dumps(inspect(a.xex.read_bytes(),a.image.read_bytes(),a.sdk),indent=2))

if __name__=="__main__":
    main()
