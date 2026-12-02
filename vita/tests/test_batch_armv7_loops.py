"""Synthetic generated-loop grammar, with no title source."""
import importlib.util
from pathlib import Path
import unittest
p=Path(__file__).resolve().parents[2]/'tools/vita/batch_armv7_loops.py'
spec=importlib.util.spec_from_file_location('batch',p)
batch=importlib.util.module_from_spec(spec);spec.loader.exec_module(batch)
HEADER='loc_82000000:\n\tVITA_REX_EXEC(base).checkpoint(0x82000000u);\n'
TAIL='\t// bdnz 0x82000000\n\t--ctr.u64;\n\tif (ctr.u32 != 0) goto loc_82000000;\n'
def copy(w=64,step=8,s=8,d=9,r=10,op='d'):
    return (f'\t// l{op}u r{r},{step}(r{s})\n\tea = {step} + ctx.r{s}.u32;\n'
            f'\tctx.r{r}.u64 = REX_LOAD_U{w}(ea);\n\tctx.r{s}.u32 = ea;\n'
            f'\t// st{op}u r{r},{step}(r{d})\n\tea = {step} + ctx.r{d}.u32;\n'
            f'\tREX_STORE_U{w}(ea, ctx.r{r}.u{w});\n\tctx.r{d}.u32 = ea;\n')
class BatchTests(unittest.TestCase):
    def test_copy_widths(self):
        for op,width in [('b',8),('h',16),('w',32),('d',64)]:
            old=HEADER+copy(width,width//8,op=op)+TAIL
            new,stats=batch.optimize(old)
            self.assertEqual(stats,[dict(site='82000000',kind='copy')])
            self.assertIn(f'aot_bulk_copy<uint{width}_t>',new)
            self.assertIn(old[len(HEADER):],new)
            self.assertIn('account_bulk_checkpoints(n)',new)
    def test_reject_variations(self):
        for body in (copy(s=8,d=8),copy(s=8,r=8),copy(step=16),copy().replace('ctx.r8.u32 = ea;','ctx.r8.u64 = ea;'),copy().replace('REX_LOAD_U64','REX_MM_LOAD_U64'),copy()+'\tfoo();\n'):
            old=HEADER+body+TAIL
            self.assertEqual(batch.optimize(old),(old,[]))
    def test_fill16(self):
        old=HEADER+batch.repeat_fill_body('4','6')+TAIL
        new,stats=batch.optimize(old)
        self.assertEqual(stats[0]['kind'],'fill16');self.assertIn('aot_bulk_fill<uint32_t,4>',new)
    def test_wrong_branch(self):
        old=HEADER+copy()+TAIL.replace('goto loc_82000000','goto loc_82000004')
        self.assertEqual(batch.optimize(old),(old,[]))
if __name__=='__main__':unittest.main()
