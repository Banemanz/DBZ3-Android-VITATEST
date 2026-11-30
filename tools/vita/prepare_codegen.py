#!/usr/bin/env python3
"""Create a local memory/dispatch overlay of ReXGlue v0.10.0 output.

This is an integration boundary, NOT a complete Vita SDK port. The generated
code must already exist locally. No binaries or game data are downloaded, and
the original source tree is not edited. Fail closed on unknown memory forms.
"""
import argparse
import pathlib
import re
import shutil
import sys
import tempfile

BEGIN = "// Memory Access"
END = "// Flush Mode"

# The v0.10.0 builders emit REX_RAW_ADDR only in these seven instruction
# families: vector loads/stores, atomic load/CAS, and dcbz/dcbzl. Prefix and
# suffix together distinguish read/write and size. Use a balanced parser
# because the emitted effective address may itself contain parentheses.
FORMS = (
    (r"simde_mm_load_si128\(\(simde__m128i\*\)\s*$", r"^\)", "READ", 16),
    (r"simde_mm_store_si128\(\(simde__m128i\*\)\s*$", r"^\s*,", "WRITE", 16),
    (r"\*\(uint32_t\*\)\s*$", r"^\s*;", "READ", 4),
    (r"\*\(uint64_t\*\)\s*$", r"^\s*;", "READ", 8),
    (r"__sync_bool_compare_and_swap\(reinterpret_cast<uint32_t\*>\(\s*$", r"^\)\s*,", "WRITE", 4),
    (r"__sync_bool_compare_and_swap\(reinterpret_cast<uint64_t\*>\(\s*$", r"^\)\s*,", "WRITE", 8),
    (r"memset\(\(void\*\)\s*$", r"^\s*,\s*0\s*,\s*32\s*\)", "WRITE", 32),
    (r"memset\(\(void\*\)\s*$", r"^\s*,\s*0\s*,\s*128\s*\)", "WRITE", 128),
)

# Ignore comments and strings during the audit, retaining indices/line numbers.
NON_CODE = re.compile(r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'')
def mask_non_code(text):
    return NON_CODE.sub(lambda m: ''.join('\n' if c == '\n' else ' ' for c in m[0]), text)

def adapt_source(text, name):
    masked = mask_non_code(text)
    replacements = []
    for match in re.finditer(r"\bREX_RAW_ADDR\s*\(", masked):
        depth = 1
        end = match.end()
        while end < len(masked) and depth:
            depth += (masked[end] == "(") - (masked[end] == ")")
            end += 1
        if depth:
            raise ValueError(f"{name}: unclosed raw address")
        before = masked[max(0,match.start()-160):match.start()]
        after = masked[end:end+50]
        form = next((f for f in FORMS if re.search(f[0], before) and re.search(f[1], after)), None)
        if not form:
            raise ValueError(f"{name}:{text.count(chr(10),0,match.start())+1}: unknown REX_RAW_ADDR use")
        # size-aware checked pointer; keep all surrounding code intact.
        replacements.append((match.start(),end,
            f"REX_VITA_RAW_{form[2]}({text[match.end():end-1]}, {form[3]})"))
    for start,end,repl in reversed(replacements):
        text = text[:start]+repl+text[end:]
    # The pinned arithmetic builder emits these exact high-product expressions.
    # Keep the remaining assignments/condition updates untouched.
    unsigned = r"static_cast<uint64_t>\(\(static_cast<__uint128_t>\(([^()]+)\) \* static_cast<__uint128_t>\(([^()]+)\)\) >> 64\)"
    signed = r"static_cast<int64_t>\(\(static_cast<__int128>\(static_cast<int64_t>\(([^()]+)\)\) \* static_cast<__int128>\(static_cast<int64_t>\(([^()]+)\)\)\) >> 64\)"
    def rewrite_math(pattern, repl, value):
        for m in reversed(list(re.finditer(pattern,mask_non_code(value)))):
            args=[value[m.start(i):m.end(i)] for i in (1,2)]
            value=value[:m.start()]+repl.format(*args)+value[m.end():]
        return value
    text = rewrite_math(unsigned,"::vita_recomp::multiply_high_unsigned({0}, {1})",text)
    text = rewrite_math(signed,"static_cast<int64_t>(::vita_recomp::multiply_high_signed_bits(uint64_t({0}), uint64_t({1})))",text)
    masked = mask_non_code(text)
    old = re.search(r"\bbase\s*(?:\+|-|\[)|\bREX_PHYS_HOST_OFFSET\s*\(|\bREX_RAW_ADDR\b|\b__u?int128(?:_t)?\b",masked)
    if old:
        raise ValueError(f"{name}:{text.count(chr(10),0,old.start())+1}: remaining flat-address assumption")
    return text,len(replacements)

def adapt_pch(text, name):
    # Match the concrete markers used by the pinned SDK, with sanity checks.
    if text.count(BEGIN) != 1 or text.count(END) != 1:
        raise ValueError(f"{name}: not a recognized v0.10.0 PCH")
    start = text.index(BEGIN)
    end = text.index(END)
    chunk = text[start:end]
    if end < start or any(m not in chunk for m in
            ("#define REX_RAW_ADDR", "#define REX_LOAD_U64", "#define REX_MM_LOAD_U64",
              "#define REX_CALL_INDIRECT_FUNC", "#define REX_LOOKUP_FUNC")):
        raise ValueError(f"{name}: unexpected v0.10.0 memory/dispatch section")
    # Replace from the comment line to the next comment line. Keep separators.
    replacement = '''// Vita memory and dispatch bridge (local generated overlay)
#include "vita_recomp/codegen_adapter.hpp"
#undef REX_FUNC_PROLOGUE
#define REX_FUNC_PROLOGUE() ((void)0)
#define REX_MEMORY_SIZE 0x100000000ull

'''
    return text[:start]+replacement+text[end:]

def prepare(src, dst):
    src=src.resolve(); dst=dst.resolve()
    if not src.is_dir() or dst.exists() or src == dst or src in dst.parents:
        raise ValueError("source must be a directory; output must be a new directory outside source")
    # Never overwrite source or existing output. Write atomically after scanning.
    pchs=list(src.glob("*_pch.h"))
    if len(pchs)!=1:
        raise ValueError("expected exactly one *_pch.h")
    files=list(src.rglob("*"))
    if any(p.is_symlink() for p in files):
        raise ValueError("generated source must not contain symlinks")
    dst.parent.mkdir(parents=True,exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dst.parent,prefix=".vita-overlay-") as temp:
        root=pathlib.Path(temp)/"generated"
        shutil.copytree(src,root)
        count=0
        for p in sorted(root.rglob("*")):
            if p.suffix not in (".cpp",".h",".hpp") or not p.is_file():
                continue
            text=p.read_text(encoding="utf-8")
            if p.relative_to(root) == pchs[0].relative_to(src):
                text=adapt_pch(text,str(p.relative_to(root)))
            else:
                text,n=adapt_source(text,str(p.relative_to(root)))
                count+=n
            p.write_text(text,encoding="utf-8")
        root.rename(dst)
    return count

def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("generated",type=pathlib.Path)
    ap.add_argument("output",type=pathlib.Path)
    args=ap.parse_args()
    try:
        count=prepare(args.generated,args.output)
    except (ValueError,OSError) as e:
        print(f"Vita overlay failed: {e}",file=sys.stderr)
        return 1
    print(f"Prepared {args.output}: {count} explicit-size raw accesses; memory/dispatch overlay only.")
    return 0

if __name__=="__main__":
    sys.exit(main())
