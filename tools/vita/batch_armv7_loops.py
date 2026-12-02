#!/usr/bin/env python3
"""Private post-codegen optimizer: match complete generated loop bodies.
Only fixed-stride, contiguous unsigned loads/stores and fill loops.
No source assets or output objects are checked into Git.
"""
import argparse, hashlib, json, re, shutil
from pathlib import Path

HEADER = re.compile(r'^(loc_([0-9A-F]+)):\n\tVITA_REX_EXEC\(base\)\.checkpoint\(0x\2u\);\n',re.M)
SIZES = {'b':8,'h':16,'w':32,'d':64}
# Match generated statements as well as instruction comments; reject anything else.
COPY = re.compile(r'\t// l([bhwd])u r(\d+),(\d+)\(r(\d+)\)\n'
                  r'\tea = \3 \+ ctx\.r\4\.u32;\n'
                  r'\tctx\.r\2\.u64 = REX_LOAD_U(\d+)\(ea\);\n'
                  r'\tctx\.r\4\.u32 = ea;\n'
                  r'\t// st([bhwd])u r\2,\3\(r(\d+)\)\n'
                  r'\tea = \3 \+ ctx\.r\7\.u32;\n'
                  r'\tREX_STORE_U\5\(ea, ctx\.r\2\.u\5\);\n'
                  r'\tctx\.r\7\.u32 = ea;\n')
FILL = re.compile(r'\t// st([bhwd])u r(\d+),(\d+)\(r(\d+)\)\n'
                  r'\tea = \3 \+ ctx\.r\4\.u32;\n'
                  r'\tREX_STORE_U(\d+)\(ea, ctx\.r\2\.u\5\);\n'
                  r'\tctx\.r\4\.u32 = ea;\n')
def repeat_fill_body(r, d):
    return (f'\t// stw r{r},0(r{d})\n'
            f'\t{{ const auto vita_span = VITA_REX_MEM.aot_window(ctx.r{d}.u32 + uint32_t(0), 16u, ::vita_recomp::Access::write);\n'
            f'\tVITA_REX_MEM.window_store<uint32_t>(vita_span, 0u, uint32_t(ctx.r{r}.u32));\n'
            + ''.join(f'\t// stw r{r},{i}(r{d})\n\tVITA_REX_MEM.window_store<uint32_t>(vita_span, {i}u, uint32_t(ctx.r{r}.u32));\n' for i in (4,8,12))+
            f'\t}}\n\t// addi r{d},r{d},16\n\tctx.r{d}.s64 = ctx.r{d}.s64 + 16;\n')
def optimize(text):
    report=[]; pieces=[]; prev=0
    for h in HEADER.finditer(text):
        at=h.end(); label=h[1]
        m=COPY.match(text,at)
        kind=None
        if m:
            l,r,step,s,bits,st,d=m.groups()
            if l==st and int(bits)==SIZES[l] and int(step)==int(bits)//8 and len({r,s,d})==3:
                kind='copy'; end=m.end()
                code=(f'auto vita_bulk = ::vita_recomp::aot_bulk_copy<uint{bits}_t>(VITA_REX_MEM, ctx.r{s}.u32 + {step}u, ctx.r{d}.u32 + {step}u, vita_budget);\n'
                      f'if (auto n = vita_bulk.count) {{ ctx.r{r}.u64 = vita_bulk.last; ctx.r{s}.u32 += n * {step}u; ctx.r{d}.u32 += n * {step}u; ea = ctx.r{d}.u32;')
        if not kind:
            m=FILL.match(text,at)
            if m:
                l,r,step,d,bits=m.groups()
                if int(bits)==SIZES[l] and int(step)==int(bits)//8 and r!=d:
                    kind='fill';end=m.end()
                    code=(f'if (auto n = ::vita_recomp::aot_bulk_fill<uint{bits}_t>(VITA_REX_MEM, ctx.r{d}.u32 + {step}u, ctx.r{r}.u{bits}, vita_budget)) {{ ctx.r{d}.u32 += n * {step}u; ea = ctx.r{d}.u32;')
        if not kind:
            m=re.match(r'\t// stw r(\d+),0\(r(\d+)\)\n',text[at:])
            if m and m[1]!=m[2]:
                r,d=m.groups(); body=repeat_fill_body(r,d)
                if text.startswith(body,at):
                    kind='fill16';end=at+len(body)
                    code=(f'if (auto n = ::vita_recomp::aot_bulk_fill<uint32_t,4>(VITA_REX_MEM, ctx.r{d}.u32, ctx.r{r}.u32, vita_budget)) {{ ctx.r{d}.u64 += n * 16u;')
        if not kind:continue
        tail=re.compile(r'\t// bdnz[+-]? 0x'+h[2].lower()+r'\n\t--ctr\.u64;\n\tif \(ctr\.u32 != 0\) goto '+label+r';\n',re.I).match(text,end)
        if not tail:continue
        stop=tail.end();done='vita_bulk_done_'+h[2]
        pieces.extend((text[prev:at], '\t{ const auto vita_budget = VITA_REX_EXEC(base).bulk_checkpoint_budget(ctr.u32);\n\t'+code+
            f' VITA_REX_EXEC(base).account_bulk_checkpoints(n); ctr.u64 -= n; if (ctr.u32 != 0) goto {label}; goto {done}; }} }}\n',
            text[at:stop],done+':;\n'))
        prev=stop;report.append({'site':h[2],'kind':kind})
    pieces.append(text[prev:])
    result=''.join(pieces)
    # Verified unrolled CRT block: a conservative body digest gates this
    # specialized rewrite. Keep the original compare, prefetch, branch and
    # checkpoint at every block boundary. No guest code bytes in this tool.
    marker='loc_822F585C:\n\tVITA_REX_EXEC(base).checkpoint(0x822F585Cu);\n'
    start=result.find(marker)
    if start>=0:
        start+=len(marker);end=result.find('\t// cmplw r4,r11',start)
        original=result[start:end]
        if end>start and hashlib.sha256(original.encode()).hexdigest()=='be9bb82829b7b908eefeb94da3a96a8ff50a74135ab49464af95bde06975154a':
            result=result[:start]+('\tif (auto blk = ::vita_recomp::aot_bulk_block128(VITA_REX_MEM, ctx.r4.u32+8u, ctx.r3.u32+8u); blk.copied) {\n'
                '\tctx.r7.u64=blk.v112; ctx.r8.u64=blk.v120; ctx.r6.u64=blk.v128; ctx.r4.u32+=128u; ctx.r3.u32+=128u; ea=ctx.r3.u32;\n'
                '\t} else {\n')+original+'\t}\n'+result[end:]
            report.append({'site':'822F585C','kind':'copy128'})
    return result,report
def main():
    p=argparse.ArgumentParser();p.add_argument('source',type=Path);p.add_argument('output',type=Path);p.add_argument('--report',type=Path,required=True);a=p.parse_args()
    if a.output.exists():p.error('new output required')
    shutil.copytree(a.source,a.output)
    stats={}
    for f in sorted(a.output.glob('*_recomp.*.cpp')):
        t=f.read_text(); out,found=optimize(t)
        if found:f.write_text(out);stats[f.name]=found
    a.report.write_text(json.dumps(stats,indent=2)+'\n')
    print('Matched',sum(map(len,stats.values())),'loops in',len(stats),'translation units')
if __name__=='__main__':main()
