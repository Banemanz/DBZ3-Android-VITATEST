import importlib.util, pathlib, sys, unittest
sys.path.insert(0,str(pathlib.Path(__file__).resolve().parents[2]/'tools/vita'))
from batch_armv7_streams import rewrite

def op(base='r7',step=4,reg='r11',bits=32):
    return f'\tea = {step} + ctx.{base}.u32;\n\tREX_STORE_U{bits}(ea, ctx.{reg}.u{bits});\n\tctx.{base}.u32 = ea;\n'

class Streams(unittest.TestCase):
    def test_update_interleaved(self):
        original=op()+'\tctx.r11.u64 = ctx.r12.u64 + 4;\n'+op()+op(step=-8)
        result,stats=rewrite(original)
        self.assertEqual(stats['accesses'],3)
        self.assertIn('ctx.r7.u32 + uint32_t(0), 12u',result)
        self.assertIn('window_store<uint32_t>(vita_stream, 8u',result)
        self.assertEqual(result.count('ctx.r7.u32 = ea;'),3)
    def test_reject_barrier(self):
        for stop in ['\tfoo(ctx, base);\n','loc_00000000:\n','\tctx.r7.u64 = 0;\n','\tif (ctx.r3.u32)\n','\tVITA_REX_EXEC(base).checkpoint(0);\n','\tctx.r1.u64 = REX_LOAD_U32(0);\n']:
            original=op()+stop+op()
            self.assertEqual(rewrite(original)[0],original)
    def test_read_write(self):
        load='\tea = 4 + ctx.r7.u32;\n\tctx.r11.u64 = REX_LOAD_U32(ea);\n\tctx.r7.u32 = ea;\n'
        result,stats=rewrite(load+op())
        self.assertEqual(stats['accesses'],2)
        self.assertIn('Access::write',result)
        self.assertIn('window_load<uint32_t>',result)
    def test_preserve_dynamic_address(self):
        original=op()+op(base='r8')+op()
        self.assertEqual(rewrite(original)[0],original)
