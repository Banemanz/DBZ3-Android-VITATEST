#!/usr/bin/env python3
"""Copy just the pinned ReXGlue PPC instruction headers to a local ARMv7 overlay."""
import argparse
import pathlib
import shutil
import subprocess

PIN = "f5337cdc947ff6d4c4196737e2c807a48f2a1fc2"
HEADERS = ("assert.h","platform.h","types.h","image_info.h","ppc/func.h",
           "ppc/context.h","ppc/intrinsics.h","platform/fpscr.h")

def replace_once(s,old,new):
    if s.count(old)!=1:
        raise ValueError(f"SDK header changed: expected once: {old}")
    return s.replace(old,new,1)

def prepare(sdk,out):
    commit=subprocess.check_output(["git","-C",str(sdk),"rev-parse","HEAD"],text=True).strip()
    if commit!=PIN:
        raise ValueError(f"Expected SDK v0.10.0 {PIN}, found {commit}")
    for name in HEADERS:
        src=sdk/"include"/"rex"/name
        text=src.read_text()
        if name=="platform.h":
            text=replace_once(text,"#elif defined(__gnu_linux__)","#elif defined(__vita__)\n#define REX_PLATFORM_VITA 1\n#elif defined(__gnu_linux__)")
            text=replace_once(text,"#elif defined(_M_IX86) || defined(__i386__) || defined(_M_ARM) || defined(__arm__)","#elif defined(__arm__)\n#define REX_ARCH_ARMV7 1\n#elif defined(_M_IX86) || defined(__i386__)")
        elif name=="platform/fpscr.h":
            text=replace_once(text,"#include <rex/types.h>","#include <rex/types.h>\n#include <vita_recomp/armv7_fpscr.hpp>")
            text=replace_once(text,'#else\n#error "Missing implementation for FPSCR."','#elif defined(__arm__)\nusing FPSCRPlatform = ::vita_recomp::Armv7Fpscr;\n#else\n#error "Missing implementation for FPSCR."')
        elif name=="ppc/context.h":
            # ARM RMode encoding 01=up, 10=down; x86 MXCSR is reversed.
            text=replace_once(text,
                "  static constexpr size_t HostToGuest[] = {kRoundNearest, kRoundDown, kRoundUp, kRoundTowardZero};",
                "#if defined(__arm__)\n  static constexpr size_t HostToGuest[] = {kRoundNearest, kRoundUp, kRoundDown, kRoundTowardZero};\n#else\n  static constexpr size_t HostToGuest[] = {kRoundNearest, kRoundDown, kRoundUp, kRoundTowardZero};\n#endif")
        elif name=="ppc/intrinsics.h":
            # Existing NEON shifts use ARMv7-compatible vshl/vld/vst primitives.
            text=text.replace("defined(__aarch64__) || defined(_M_ARM64)","defined(__aarch64__) || defined(_M_ARM64) || defined(__arm__)")
            for old in ("uint64_t vals[2];","uint64_t res[2] =","uint8_t src[16];","uint8_t dst[16] ="):
                text=text.replace(old,"alignas(16) "+old)
            text=text.replace("inline uint8_t Vector","alignas(16) inline uint8_t Vector")
        dst=out/"rex"/name
        dst.parent.mkdir(parents=True,exist_ok=True)
        dst.write_text(text)
    shutil.copyfile(sdk/"LICENSE",out/"REXGLUE-LICENSE")
    return out

if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("sdk",type=pathlib.Path); p.add_argument("out",type=pathlib.Path)
    a=p.parse_args()
    prepare(a.sdk,a.out)
