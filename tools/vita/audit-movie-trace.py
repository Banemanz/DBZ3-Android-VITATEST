#!/usr/bin/env python3
"""Correlate movie file events and candidate PPC backchains to owner-local
generated functions. Reports addresses/edges only, never generated bodies.
A saved LR is a witness, not proof of the movie lifecycle ABI.
"""
import argparse, json, re
from pathlib import Path
ENTRY=re.compile(r'^DEFINE_REX_FUNC\((\w+)\)', re.M)
LR=re.compile(r'ctx\.lr = 0x([0-9A-Fa-f]{8});\n\s*(\w+)\((?:ctx, base|ctr\.u32)\);')
MOVIE=re.compile(r'^MOVIE GUEST (OPEN|READ|CLOSE)\b(.*)$')
STACK=re.compile(r'^MOVIE STACK sp=([0-9a-f]+) candidates=([0-9a-f,]*)$',re.I)
def index(directory):
    hits={}
    for path in sorted(directory.glob('*_recomp.*.cpp')):
        text=path.read_text();entries=list(ENTRY.finditer(text))
        for i,ent in enumerate(entries):
            end=entries[i+1].start() if i+1<len(entries) else len(text)
            for m in LR.finditer(text,ent.end(),end):
                hits.setdefault(m[1].lower(),[]).append({'function':ent[1],'callee':m[2],'partition':path.name})
    return hits
def correlate(log, hits):
    events=[]
    for line in log.splitlines():
        if m:=MOVIE.match(line):
            fields=dict(re.findall(r'(\w+)=([^\s]+)',m[2]))
            record={'kind':m[1],**fields}
            record['return_site']=hits.get(fields.get('lr','').lower(),[])
            events.append(record)
        elif events and (m:=STACK.match(line)):
            candidates=[v for v in m[2].lower().split(',') if v]
            events[-1]['stack_witness']=[{'lr':v,'matches':hits.get(v,[])} for v in candidates]
    return events
def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('source',type=Path);p.add_argument('log',type=Path);p.add_argument('report',type=Path)
    a=p.parse_args()
    hits=index(a.source);events=correlate(a.log.read_text(errors='replace'),hits)
    a.report.write_text(json.dumps({'call_sites':len(hits),'events':events},indent=2)+'\n')
    print('Indexed',len(hits),'return sites;',len(events),'movie events')
if __name__=='__main__':main()
