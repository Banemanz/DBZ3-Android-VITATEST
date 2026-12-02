#!/usr/bin/env python3
"""Instrument the verified owner-local movie wrapper, never copy AOT into Git.
Expected start/status/cleanup functions use the same single-slot wrapper.
Only exact runtime image verification and per-call argument gates enable it.
"""
import argparse,re,pathlib
ROLES={"820919D8":0,"820916C0":1,"820916E8":2,"820920C8":3,"82091CC0":4,"820914D8":5,"820917F8":6}
WITNESSES={"820919D8":["mulli r10,r3,408","bl 0x821f3a88","stw r11,60(r30)"],"820916C0":["mulli r10,r3,408","b 0x821f5328"],"820916E8":["mulli r10,r3,408","bl 0x821f5328","cmpwi cr6,r3,3"],"820920C8":["bl 0x821f98f0","stw r29,0(r28)"],"82091CC0":["bl 0x821f98f0","stw r28,0(r29)"],"820914D8":["bl 0x821f65a8","bl 0x821f6268","bl 0x821f5820"],"820917F8":["bl 0x820970d0","lbz r10,56(r31)"]}
def instrument(source):
 seen=set();edits=[]
 for m in re.finditer(r"(?m)^DEFINE_REX_FUNC\(sub_([0-9A-F]{8})\) \{\n\tVITA_REX_EXEC\(base\)\.checkpoint\(0x([0-9A-Fa-f]+)u\);",source):
  a=m[1]
  if a not in ROLES:continue
  if m[2].upper()!=a or a in seen:raise ValueError('invalid/duplicate movie wrapper '+a)
  end=source.find('\n}',m.end())
  if end<0 or any('// '+w not in source[m.end():end] for w in WITNESSES[a]):raise ValueError('movie wrapper witness mismatch '+a)
  seen.add(a);edits.append((m.end(),f'\n\tif (vita_movie_entry({ROLES[a]}u, ctx, base)) return;'))
 if edits:
  at=source.index('\n')+1;edits.append((at,'extern bool vita_movie_entry(unsigned, PPCContext&, uint8_t*);\n'))
  for at,addition in reversed(sorted(edits)):source=source[:at]+addition+source[at:]
 return source,seen
if __name__=='__main__':
 p=argparse.ArgumentParser();p.add_argument('source',type=pathlib.Path);p.add_argument('output',type=pathlib.Path);a=p.parse_args()
 if a.output.exists() or a.source.resolve() in a.output.resolve().parents:raise ValueError('new separate output required')
 result={};seen=set()
 for f in sorted(a.source.glob('*_recomp.*.cpp')):
  original=f.read_text();new,s=instrument(original)
  if seen&s:raise ValueError('duplicate wrapper across partitions')
  seen|=s
  if s:result[f.name]=new
 if seen!=set(ROLES):raise ValueError('missing movie roles '+str(set(ROLES)-seen))
 a.output.mkdir(parents=True)
 for name,s in result.items():(a.output/name).write_text(s)
 print(f'{len(seen)} verified native movie ABI entries in {len(result)} owner-local AOT partitions')
