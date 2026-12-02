#!/usr/bin/env python3
"""Validate a private ARM object against the generated guest entry inventory.

No baseline object set is required. A baseline, when supplied, must agree
with the source-derived weak aliases and strong implementations as well.
"""
import argparse
import pathlib
import re
import subprocess
from prepare_codegen import mask_non_code

FUNC = re.compile(r"(?m)^DEFINE_REX_FUNC\((\w+)\)\s*\{")
PREFIX = re.compile(r"^(?:sub_|rex_sub_|__imp__|__save|__rest)")


def inventory(source):
    names = FUNC.findall(mask_non_code(source))
    if len(names) != len(set(names)):
        raise ValueError("duplicate generated function definition")
    return {(name, "W") for name in names} | {("__imp__" + name, "T") for name in names}


def symbols(nm, obj, expected):
    names = {name for name, _ in expected}
    result = set()
    for line in subprocess.check_output([nm, "--defined-only", "-g", "-P", str(obj)], text=True).splitlines():
        parts = line.split()
        if len(parts) >= 2 and (parts[0] in names or PREFIX.match(parts[0])):
            result.add(tuple(parts[:2]))
    return result


def check(nm, source, obj, baseline=None):
    expected = inventory(source.read_text(encoding="utf-8"))
    if source.name.endswith("_init.cpp"):
        if expected:
            raise ValueError("unexpected generated functions in init unit")
    elif not expected:
        raise ValueError("empty generated function inventory")
    for candidate in (obj, baseline):
        if candidate is None:
            continue
        actual = symbols(nm, candidate, expected)
        if actual != expected:
            raise ValueError(f"{candidate}: missing={sorted(expected-actual)} extra={sorted(actual-expected)}")
    return len(expected)//2


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("nm")
    p.add_argument("source", type=pathlib.Path)
    p.add_argument("object", type=pathlib.Path)
    p.add_argument("--baseline", type=pathlib.Path)
    a = p.parse_args()
    print(f"AUDIT {a.source.name}: {check(a.nm, a.source, a.object, a.baseline)} guest entry/alias pairs")


if __name__ == "__main__":
    main()
