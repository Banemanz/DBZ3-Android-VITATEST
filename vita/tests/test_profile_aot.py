import io
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / "tools" / "vita"))
import profile_aot as p

BODY = """#include "fixture.h"
DEFINE_REX_FUNC(hot) {
    VITA_REX_EXEC(base).checkpoint(0x82000000u);
    if (vita_d3d_entry(0u, ctx, base)) return;
loc_82000008:
    VITA_REX_EXEC(base).checkpoint(0x82000008u);
    goto loc_82000008;
}
DEFINE_REX_FUNC(next) {
    VITA_REX_EXEC(base).checkpoint(0x82000010u);
}
DEFINE_REX_FUNC(cold) {
    VITA_REX_EXEC(base).checkpoint(0x82000020u);
}
"""

def line(seq, pc, stalled=0):
    return f"AOT HEARTBEAT seq={seq} stalled={stalled}s phase=1 T1 pc={pc:08x} lr=00000000\n"

class ProfileTests(unittest.TestCase):
    def test_stall_and_duplicate_not_counted(self):
        count = p.samples(io.StringIO(line(1, 0x82000000) + line(1, 0x82000000) +
                                    line(2, 0x82000010, 2) + line(3, 0x82000008)))
        self.assertEqual(sum(count.values()), 2)
        self.assertEqual(count[0x82000000], 1)

    def test_loop_site_maps_to_owner_and_ambiguous_skipped(self):
        records = [("a.cpp", name, sites) for name, _, _, sites in p.functions(BODY)]
        records += [("b.cpp", "duplicate", {0x82000020})]
        chosen, missed, ambiguous = p.choose(records, {0x82000008: 5, 0x82000000: 2,
            0x82000010: 4, 0x82000020: 99, 0xdeadbeef: 3}, 1, 1)
        self.assertEqual(chosen, {"a.cpp": {"hot": 7}})
        self.assertEqual((missed, ambiguous), (3, 99))

    def test_overlay_preserves_every_source_byte(self):
        output = p.specialize(BODY, {"hot", "next"})
        self.assertEqual(output.count(p.PUSH), 2)
        self.assertEqual(output.count(p.POP), 2)
        self.assertIn(p.POP + p.PUSH + "DEFINE_REX_FUNC(next)", output)
        self.assertEqual(output.replace(p.PUSH, "").replace("\n"+p.POP, ""), BODY)
        with self.assertRaises(ValueError):
            p.specialize(output, {"hot"})

    def test_owner_source_unchanged_and_hooks_retained(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            src, hooks, out = root/"input", root/"hooks", root/"output"
            src.mkdir(); hooks.mkdir()
            name = "fixture_recomp.0.cpp"
            source = BODY.replace("    if (vita_d3d_entry(0u, ctx, base)) return;\n", "")
            (src/name).write_text(source)
            (hooks/name).write_text(BODY)
            log = root/"log.txt"
            log.write_text(line(1, 0x82000008))
            report = p.build(src, hooks, log, out)
            self.assertEqual(report["selected_samples"], 1)
            self.assertIn("vita_d3d_entry", (out/name).read_text())
            self.assertEqual((src/name).read_text(), source)
            self.assertEqual((hooks/name).read_text(), BODY)
            with self.assertRaises(ValueError):
                p.build(src, hooks, log, out)
