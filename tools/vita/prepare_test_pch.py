#!/usr/bin/env python3
"""Render the pinned upstream PCH's static body for an original synthetic core.

This exercises the *real* template, not a pretend title or generated title.
Only the template's configuration block is substituted.
"""
import pathlib
import sys
from prepare_codegen import adapt_pch

def prepare(sdk,out):
    template=(sdk/"resources/templates/codegen/pch_h.inja").read_text()
    start=template.index("#define REX_CONFIG_H_INCLUDED")
    end=template.index("// SDK Headers",start)
    # The template configuration contains Inja branches; this fixture selects
    # none of the optional codegen optimizations, preserving full registers.
    config="""#define REX_CONFIG_H_INCLUDED
#define REX_IMAGE_BASE 0x82000000ull
#define REX_IMAGE_SIZE 0x1000ull
#define REX_CODE_BASE 0x82000000ull
#define REX_CODE_SIZE 0x1000ull
#define REX_THUNK_RESERVE_SIZE 0ull
#define REXCRT_HEAP 0
"""
    header=template[:start]+config+template[end:]
    header=header.replace('{% include "codegen/_indirect_call.inja" %}',
                          (sdk/"resources/templates/codegen/_indirect_call.inja").read_text())
    if "{{" in header or "{%" in header:
        raise ValueError("unexpected template directives outside configuration")
    out.parent.mkdir(parents=True,exist_ok=True)
    out.write_text(adapt_pch(header,"upstream fixture"))

if __name__=="__main__":
    prepare(pathlib.Path(sys.argv[1]),pathlib.Path(sys.argv[2]))
