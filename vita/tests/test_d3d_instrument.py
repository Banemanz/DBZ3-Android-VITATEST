import pathlib
import sys
import unittest
sys.path.insert(0,str(pathlib.Path(__file__).resolve().parents[2]/"tools"/"vita"))
import instrument_d3d as hook

def fixture(address):
    start,end,role=hook.TAILS[address]
    stack=176 if role==7 else 208
    return (f'#include "fixture.h"\nDEFINE_REX_FUNC(sub_{address}) {{\n'
            f'\tVITA_REX_EXEC(base).checkpoint(0x{address}u);\n'
            f'loc_{start}:\n\t// li r11,8450\n\tctx.r11.s64 = 8450;\n'
            f'loc_{end}:\n\t// addi r1,r1,{stack}\n\treturn;\n}}\n')

class ContinuationHooks(unittest.TestCase):
    def test_exact_and_idempotent(self):
        for address,(start,end,role) in hook.TAILS.items():
            src=fixture(address)
            patched,seen=hook.instrument(src)
            self.assertEqual(seen,{address})
            self.assertIn(f"loc_{start}:\n\tif (vita_d3d_tail({role}u, ctx, base)) goto loc_{end};",patched)
            self.assertEqual(patched.count("extern bool vita_d3d_tail"),1)
            self.assertEqual(hook.instrument(patched),(patched,seen))

    def test_changed_abi_fails_closed(self):
        for address in hook.TAILS:
            src=fixture(address)
            for edited in (src.replace("8450;","8451;"),src.replace("addi r1,r1,","addi r2,r1,"),
                           src.replace("loc_"+hook.TAILS[address][0]+":","wrong_label:")):
                with self.assertRaises(ValueError): hook.instrument(edited)

    def test_label_outside_function_not_admitted(self):
        address="8223BA00"
        src=fixture(address)
        src=src.replace("loc_8223BCE8:","}\nDEFINE_REX_FUNC(sub_00000000) {\nloc_8223BCE8:")
        with self.assertRaises(ValueError): hook.instrument(src)

if __name__=="__main__":unittest.main()
