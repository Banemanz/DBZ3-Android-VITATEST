#!/usr/bin/env python3
"""Compare the portable CP dispatcher to the pinned upstream PM4 inventory.

This is a source-coverage check, not a claim of graphics conformance. Run
the independent host regressions to verify individual packet semantics.
No title executable, media, or generated command stream is read.
"""
import argparse
from pathlib import Path
import re

# These three upstream commands depend on graphics-query outputs not yet
# represented by the Vita draw sink. Don't silently acknowledge them.
QUERY_GAPS = {
    "PM4_VIZ_QUERY": "visibility result and conditional rendering",
    "PM4_EVENT_WRITE_EXT": "screen extent feedback",
    "PM4_EVENT_WRITE_ZPD": "depth/stencil sample counts",
}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("rex_sdk", type=Path, help="ReXGlue SDK source directory")
    args = parser.parse_args()
    local = Path(__file__).resolve().parents[2] / "vita/src/gpu_ring.cpp"
    header = args.rex_sdk / "include/rex/graphics/xenos.h"
    implementation = args.rex_sdk / "src/graphics/command_processor.cpp"
    names = {name: int(value, 16) for name, value in re.findall(
        r"\b(PM4_\w+)\s*=\s*(0x[0-9a-fA-F]+)", header.read_text()
    )}
    reference = set(re.findall(r"case\s+(PM4_\w+)\s*:", implementation.read_text()))
    # Limit this to the outer transport pump, since helpers may recognize
    # opcodes without actually dispatching them.
    pump = local.read_text().split("GpuRing::Progress GpuRing::pump", 1)[1]
    pump = pump.split("bool GpuRing::mm_read", 1)[0]
    supported = {int(value, 16) for value in re.findall(r"\bop\s*==\s*(0x[0-9a-fA-F]+)", pump)}
    if not reference or not reference <= names.keys():
        raise SystemExit("Upstream PM4 schema changed; review parser before using results.")
    missing = {name for name in reference if names[name] not in supported}
    extra = supported - set(names.values())
    print("Opcode  ReXGlue dispatch  Vita dispatch  Name / disposition")
    for name, value in sorted(names.items(), key=lambda entry: entry[1]):
        ref = "yes" if name in reference else "-"
        vita = "yes" if value in supported else "-"
        note = QUERY_GAPS.get(name, "upstream enum only" if ref == "-" else "")
        print(f"{value:02x}      {ref:16}  {vita:13} {name} {note}")
    print(f"Dispatcher coverage: {len(reference) - len(missing)}/{len(reference)} upstream handlers")
    for value in sorted(extra):
        print(f"{value:02x} private/local extension")
    if missing != QUERY_GAPS.keys():
        print("Coverage changed; reconcile explicit gap list with implementation.")
        print("New missing:", sorted(missing - QUERY_GAPS.keys()))
        print("No longer missing:", sorted(QUERY_GAPS.keys() - missing))
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
