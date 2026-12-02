#!/usr/bin/env python3
"""Local-only differential oracle for native D3D upload/draw transactions.

Never commit, upload or package the extracted source. The input is the
owner's existing scheduler/ARM-optimized source; the test builds only
the audited SDK functions, and traps ANY unmodelled call. No title entry
point, original shaders, assets, executable or full generated unit is run.
"""
import argparse
import pathlib
import re
from instrument_d3d import TAILS, instrument_tail

FUNCTION = re.compile(r"(?m)^DEFINE_REX_FUNC\(([^)]+)\) \{")
CALL = re.compile(r"\b((?:sub_|__savegprlr_|__restgprlr_)\w+)\(ctx, base\)")
ROOTS = {"sub_" + x for x in ("8223E7C8", "8223EB60", "8223EA08", "8223E888",
                              "8223BA00", "8223BF08", "82231328", "82230EE0", "82230B08")}
# Non-admitted branches must raise, not return a fabricated SDK result.
FALLBACKS = {"sub_" + x for x in ("82231E20", "822324F0", "82235BC0", "8223E188",
                                   "8223E438", "8223F8F8", "82240458", "822406C8",
                                   "82235820", "82235918", "82235850")}

def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("source", type=pathlib.Path)
    ap.add_argument("output", type=pathlib.Path)
    args = ap.parse_args()
    if args.output.exists() or args.source.resolve() in args.output.resolve().parents:
        raise ValueError("temporary oracle output must be new and outside owner sources")
    found = {}
    for path in sorted(args.source.glob("*_recomp.*.cpp")):
        text = path.read_text()
        matches = list(FUNCTION.finditer(text))
        for i, match in enumerate(matches):
            name = match[1]
            if name not in ROOTS and not name.startswith(("__savegprlr_", "__restgprlr_")):
                continue
            if name in found:
                raise ValueError("duplicate function " + name)
            # Remove only the known native entry hook for the original oracle.
            body = text[match.start():matches[i+1].start() if i+1<len(matches) else len(text)]
            found[name] = re.sub(r"(?m)^\s*if \(vita_d3d_(?:entry|tail)\([^\n]+\n", "\n", body)
    names = set(ROOTS)
    while True:
        missing = names - found.keys()
        if missing:
            raise ValueError("missing functions " + str(sorted(missing)))
        bodies = "\n".join(found[n] for n in sorted(names))
        calls = set(CALL.findall(bodies))
        extra = {n for n in calls if n.startswith(("__savegprlr_", "__restgprlr_"))} - names
        if not extra:
            break
        names |= extra
    unknown = calls - names
    if unknown != FALLBACKS:
        raise ValueError("unexpected call graph: " + str(sorted(unknown ^ FALLBACKS)))
    header = '#include "dbz3_pch.h"\n#include <stdexcept>\n'
    declarations = "\n".join(f"DECLARE_REX_FUNC({n});" for n in sorted(names | unknown))
    stubs = "\n".join(f'REX_FUNC({n}) {{ (void)ctx; (void)base; throw std::runtime_error("unexpected fallback {n}"); }}'
                       for n in sorted(unknown))
    tails = []
    for address in TAILS:
        name = "sub_" + address
        body = instrument_tail(found[name], address, "vita_d3d_test_tail")
        tails.append(body.replace(f"DEFINE_REX_FUNC({name})", f"DEFINE_REX_FUNC({name}_tail)", 1))
    header += "extern bool vita_d3d_test_tail(unsigned, PPCContext&, uint8_t*);\n"
    args.output.write_text(header + declarations + "\n" + bodies + "\n" + stubs + "\n" + "\n".join(tails))
    print(f"Owner-local oracle: {len(names)} functions, {len(unknown)} forbidden fallback calls")

if __name__ == "__main__":
    main()
