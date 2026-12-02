#!/usr/bin/env python3
"""Pass owner-local PE shader microcode to the generic decoder; report aggregate
coverage, never save or print original shader bytes. Requires existing decoded
PE image, not an ISO. Usage: audit-shader-coverage.py IMAGE.PE AUDITOR"""
import pathlib
import struct
import subprocess
import sys

def audit(image, auditor):
    seen = set()
    lines = []
    pos = 0
    while True:
        pos = image.find(b"\x10\x2a\x11", pos)
        if pos < 0:
            break
        if pos % 4 or pos + 36 > len(image) or image[pos + 3] not in (0, 1):
            pos += 1
            continue
        flags, virtual, physical, _, _, _, shader, reserved1, reserved2 = struct.unpack_from(">9I",image,pos)
        size = virtual + physical
        if reserved1 or reserved2 or not 36 <= virtual <= size <= len(image)-pos or shader+24 > virtual:
            pos += 1
            continue
        container = image[pos:pos+size]
        pos += size
        if container in seen:
            continue
        seen.add(container)
        offset, length = struct.unpack_from(">II",container,shader)
        # Shader container virtual and physical segments, XenosRecomp shader.h.
        start = virtual + offset
        if not length or length % 12 or offset + length > physical:
            raise ValueError("unsupported shader container extent")
        words = struct.unpack_from(f">{length//4}I",container,start)
        lines.append(("vs" if flags & 1 else "ps")+" "+" ".join(f"{w:08x}" for w in words))
    if not lines:
        raise ValueError("no shader containers found")
    subprocess.run([str(pathlib.Path(auditor).resolve())],input="\n".join(lines)+"\n",text=True,check=True)

if __name__ == "__main__":
    if len(sys.argv)!=3:
        raise SystemExit(__doc__)
    audit(pathlib.Path(sys.argv[1]).read_bytes(),sys.argv[2])
