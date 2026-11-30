#!/usr/bin/env python3
"""Reproduce the guest single-UTF-16-unit uppercase mapping."""
import argparse
from pathlib import Path
import unicodedata

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--check", action="store_true", help="verify existing table")
args = parser.parse_args()
if unicodedata.unidata_version != "15.0.0":
    raise SystemExit("Use Python with Unicode Data 15.0.0 (Python 3.12).")

mappings = []
for value in range(65536):
    upper = chr(value).upper()
    if len(upper) == 1 and ord(upper) != value and ord(upper) < 65536:
        mappings.append((value, ord(upper) - value))

ranges = []
i = 0
while i < len(mappings):
    first, delta = mappings[i]
    stride = 1
    if i + 1 < len(mappings):
        next_value, next_delta = mappings[i + 1]
        if next_delta == delta and next_value - first in (1, 2):
            stride = next_value - first
    j = i + 1
    while (j < len(mappings) and mappings[j][1] == delta
           and mappings[j][0] == mappings[j - 1][0] + stride):
        j += 1
    ranges.append((first, mappings[j - 1][0], stride, delta))
    i = j

# Verify the compact range representation independently for every BMP unit.
expanded = {value: value + delta
            for first, last, stride, delta in ranges
            for value in range(first, last + 1, stride)}
assert expanded == {value: value + delta for value, delta in mappings}
source = '''#pragma once
#include <cstdint>
#include <cstddef>
namespace vita_recomp {
// Unicode Data 15.0.0: BMP singleton uppercase mappings.
// Multi-unit uppercase expansions and locale-specific tailoring are not
// applicable to a single UTF-16-unit RtlUpcaseUnicodeChar API.
struct UpperRange {uint16_t first,last;uint8_t stride;int32_t delta;};
inline constexpr UpperRange upper_ranges[]={
''' + "".join("    {0x%04x,0x%04x,%d,%d},\n" % r for r in ranges) + '''};
inline uint16_t unicode_upper(uint16_t c) noexcept {
    size_t lo=0,hi=sizeof(upper_ranges)/sizeof(upper_ranges[0]);
    while(lo<hi){
        auto mid=(lo+hi)/2;auto r=upper_ranges[mid];
        if(c<r.first)hi=mid;
        else if(c>r.last)lo=mid+1;
        else return (c-r.first)%r.stride?c:uint16_t(int32_t(c)+r.delta);
    }
    return c;
}
}
'''
path = Path(__file__).resolve().parents[2] / "vita/include/vita_recomp/unicode_upper.hpp"
if args.check:
    if path.read_text() != source:
        raise SystemExit("Uppercase table differs from generator")
else:
    path.write_text(source)
print(f"Unicode table: {len(mappings)} singleton mappings, {len(ranges)} ranges")
