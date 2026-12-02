#!/usr/bin/env python3
"""Fold generated update-address streams into one checked RAM translation.

Every operation retains its original order, effective address and register
updates. This pass only sees complete generated statements, not PPC comments.
No window spans a label, branch, function call, scheduler boundary, or an
unknown expression. Rejected pages use the original per-access slow path.
"""
import argparse, collections, json, re, shutil
from pathlib import Path
from prepare_codegen import mask_non_code
from optimize_armv7_aot import pure_bridge

UPDATE = re.compile(r'[ \t]*ea = (?P<step>-?\d+) \+ ctx\.(?P<base>r(?:[0-9]|[12][0-9]|3[01]))\.u32;\n'
                    r'(?P<op>[ \t]*(?:REX_STORE_U(?P<sb>8|16|32|64)\(ea, (?P<value>ctx\.(?:r(?:[0-9]|[12][0-9]|3[01]))\.[us](?:8|16|32|64))\);|'
                    r'(?P<dst>ctx\.r(?:[0-9]|[12][0-9]|3[01])\.[us](?:32|64)) = REX_LOAD_U(?P<lb>8|16|32|64)\(ea\);))\n'
                    r'[ \t]*ctx\.(?P=base)\.u32 = ea;')

def rewrite(text):
    mask=mask_non_code(text)
    run=[]; edits=[]; stats=collections.Counter(); delta=0; bridges=0
    def flush():
        nonlocal delta,bridges
        if len(run)>=2:
            lo=min(x[1] for x in run);hi=max(off+int(m['sb'] or m['lb'])//8 for m,off in run)
            if hi-lo<=4096:
                a=run[0][0].start();b=run[-1][0].end();pos=a;out=[]
                for m,off in run:
                    out.append(text[pos:m.start('op')]);t='uint'+(m['sb'] or m['lb'])+'_t';offset=off-lo
                    if m['sb']:out.append(f'\tVITA_REX_MEM.window_store<{t}>(vita_stream, {offset}u, {t}({m["value"]}));')
                    else:out.append(f'\t{m["dst"]} = VITA_REX_MEM.window_load<{t}>(vita_stream, {offset}u);')
                    pos=m.end('op')
                out.append(text[pos:b]);access='write' if any(m['sb'] for m,_ in run) else 'read'
                edits.append((a,b,f'\t{{ const auto vita_stream = VITA_REX_MEM.aot_window(ctx.{run[0][0]["base"]}.u32 + uint32_t({lo}), {hi-lo}u, ::vita_recomp::Access::{access});\n'+''.join(out)+'\n\t}'))
                stats['streams']+=1;stats['accesses']+=len(run);stats['page_walks_avoided']+=len(run)-1
        run.clear();delta=0;bridges=0
    pos=0;boundary=True
    while pos<len(mask):
        end=mask.find('\n',pos);end=len(mask) if end<0 else end
        m=UPDATE.match(mask,pos)
        if boundary and m and text[m.start():m.end()]==mask[m.start():m.end()] and -32768<=int(m['step'])<=32767:
            # A destination equal to the update register is architecturally
            # dubious; reject rather than inventing a proof for it.
            if m['dst'] and m['dst'].startswith('ctx.'+m['base']+'.'):
                flush();pos=m.end()+1;continue
            if run and (run[-1][0]['base']!=m['base'] or len(run)>=64):flush()
            delta+=int(m['step']);run.append((m,delta));bridges=0;pos=m.end()+1;continue
        line=mask[pos:end];original=text[pos:end]
        if line.strip() or (original.strip() and not original.lstrip().startswith('//')):
            if run and bridges<32 and original==line and pure_bridge(line) and not line.lstrip().startswith('ctx.'+run[-1][0]['base']+'.'):
                bridges+=1
            else:flush()
        if line.strip():boundary=line.rstrip().endswith((";","{","}",":"))
        pos=end+1
    flush()
    pos=0;out=[]
    for a,b,repl in edits:out.extend((text[pos:a],repl));pos=b
    out.append(text[pos:]);return ''.join(out),stats

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('source',type=Path);p.add_argument('output',type=Path);p.add_argument('--report',type=Path,required=True);a=p.parse_args()
    if a.output.exists() or a.source.resolve() in a.output.resolve().parents:p.error('new output outside source required')
    shutil.copytree(a.source,a.output);report={};total=collections.Counter()
    for f in sorted(a.output.glob('*_recomp.*.cpp')):
        original=f.read_text();result,stats=rewrite(original)
        if stats:f.write_text(result);report[f.name]=dict(stats);total.update(stats)
    a.report.write_text(json.dumps({'totals':dict(total),'units':report},indent=2)+'\n');print('Update-address streams:',dict(total),'across',len(report),'units')
if __name__=='__main__':main()
