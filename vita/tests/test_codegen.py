import pathlib
import sys
import tempfile
import unittest
sys.path.insert(0,str(pathlib.Path(__file__).resolve().parents[2]/"tools"/"vita"))
import prepare_codegen as cg

PCH = """// fake header
// Memory Access
#define REX_RAW_ADDR(x) (base + x)
#define REX_LOAD_U64(x) x
#define REX_MM_LOAD_U64(x) x
#define REX_LOOKUP_FUNC(x,y) x
#define REX_CALL_INDIRECT_FUNC(x) x
// Flush Mode
#define KEEP_THIS() 1
"""

class OverlayTests(unittest.TestCase):
    def test_known_raw_forms(self):
        body = """
simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR((r.u32 + 16) & ~0xF));
simde_mm_store_si128((simde__m128i*)REX_RAW_ADDR(ea), v);
r.u32 = *(uint32_t*)REX_RAW_ADDR(ea);
r.u64 = *(uint64_t*)REX_RAW_ADDR(ea);
__sync_bool_compare_and_swap(reinterpret_cast<uint32_t*>(REX_RAW_ADDR(ea)), r.s32, 0);
__sync_bool_compare_and_swap(reinterpret_cast<uint64_t*>(REX_RAW_ADDR(ea)), r.s64, 0);
memset((void*)REX_RAW_ADDR(ea), 0, 32);
memset((void*)REX_RAW_ADDR(ea), 0, 128);
"""
        result, n = cg.adapt_source(body,"fixture.cpp")
        self.assertEqual(n,8)
        self.assertIn("REX_VITA_RAW_READ((r.u32 + 16) & ~0xF, 16)",result)
        self.assertIn("REX_VITA_RAW_WRITE(ea, 128)",result)
        self.assertIn("REX_VITA_RAW_READ(ea, 8)",result)
        self.assertEqual(result.count("REX_VITA_RAW_WRITE"),5)

    def test_high_product_conversion(self):
        code = ("r3.u64 = static_cast<uint64_t>((static_cast<__uint128_t>(r4.u64) * static_cast<__uint128_t>(r5.u64)) >> 64);\n"
                "r3.s64 = static_cast<int64_t>((static_cast<__int128>(static_cast<int64_t>(r4.s64)) * static_cast<__int128>(static_cast<int64_t>(r5.s64))) >> 64);")
        result,_ = cg.adapt_source(code,"math.cpp")
        self.assertNotIn("__int128",result)
        self.assertNotIn("__uint128_t",result)
        self.assertIn("multiply_high_unsigned(r4.u64, r5.u64)",result)
        self.assertIn("multiply_high_signed_bits",result)
        with self.assertRaises(ValueError):
            cg.adapt_source("x = (__int128)a;","math.cpp")

    def test_audit_ignores_comments_and_strings(self):
        text='// base + a, REX_RAW_ADDR(foo)\nconst char* msg = "base[a]";\n'
        self.assertEqual(cg.adapt_source(text,"x"),(text,0))

    def test_fail_closed(self):
        for snippet in ("auto p = base + 1;", "auto v = base[0];",
                        "auto p = REX_RAW_ADDR(a);", "x = REX_PHYS_HOST_OFFSET(a);"):
            with self.subTest(snippet=snippet), self.assertRaises(ValueError):
                cg.adapt_source(snippet,"x")

    def test_pch(self):
        result=cg.adapt_pch(PCH,"fixture_pch.h")
        self.assertIn('vita_recomp/codegen_adapter.hpp',result)
        self.assertIn('KEEP_THIS',result)
        self.assertNotIn('base + x',result)
        with self.assertRaises(ValueError):
            cg.adapt_pch(PCH.replace("#define REX_LOOKUP_FUNC","// invalid"),"bad")

    def test_copy_and_original_untouched(self):
        with tempfile.TemporaryDirectory() as tmp:
            src=pathlib.Path(tmp)/"generated"; src.mkdir()
            p=src/"fixture_pch.h"; p.write_text(PCH)
            f=src/"fixture.cpp"; f.write_text("memset((void*)REX_RAW_ADDR(ea), 0, 32);")
            dst=pathlib.Path(tmp)/"out"
            self.assertEqual(cg.prepare(src,dst),1)
            self.assertEqual(p.read_text(),PCH)
            self.assertIn("REX_VITA_RAW_WRITE", (dst/f.name).read_text())
            with self.assertRaises(ValueError):
                cg.prepare(src,dst)
            with self.assertRaises(ValueError):
                cg.prepare(src,src/"nested")

    def test_failed_output_not_published(self):
        with tempfile.TemporaryDirectory() as tmp:
            root=pathlib.Path(tmp)
            src=root/"g"; src.mkdir(); (src/"g_pch.h").write_text(PCH)
            (src/"bad.cpp").write_text("auto p = base + 4;")
            dst=root/"out"
            with self.assertRaises(ValueError):
                cg.prepare(src,dst)
            self.assertFalse(dst.exists())


class SchedulingTests(unittest.TestCase):
    def test_loop_headers_with_forward_and_backward_edges(self):
        from instrument_codegen import instrument
        body = """DEFINE_REX_FUNC(sub_82001234) {
    REX_FUNC_PROLOGUE();
    if (cr0.eq) goto loc_82001250;
loc_82001240:
    if (cr0.eq) goto loc_82001240;
    goto loc_82001250;
loc_82001250:
    if (!cr0.eq) goto loc_82001240;
    return;
}
DEFINE_REX_FUNC(other) {
    REX_FUNC_PROLOGUE();
    // goto loc_82001240;
    const char* s = "goto loc_82001240;";
}
"""
        result,stats,imports=instrument(body,{"other":0x82002000},"fixture.cpp")
        self.assertEqual(stats["functions"],2)
        self.assertEqual(stats["entry_sites"],2)
        self.assertEqual(stats["backward_edges"],2)
        self.assertEqual(stats["loop_sites"],1)
        self.assertIn("loc_82001240:\n\tVITA_REX_EXEC(base).checkpoint(0x82001240u);",result)
        self.assertIn("checkpoint(0x82002000u)",result)
        self.assertIn("if (cr0.eq) goto loc_82001240;",result)
        self.assertNotIn("checkpoint(0x82001250u)",result)
        self.assertFalse(imports)

    def test_unresolved_branch_rejected(self):
        from instrument_codegen import instrument
        with self.assertRaises(ValueError):
            instrument("DEFINE_REX_FUNC(sub_82001234) {\nREX_FUNC_PROLOGUE();\ngoto loc_82001250;\n}",{},"bad.cpp")

class CoverageTests(unittest.TestCase):
    def test_import_audit_distinguishes_direct_and_indirect(self):
        from audit_aot_coverage import compare
        r=compare({"stats":{"functions":2},"import_call_sites":{"IoCompleteRequest":3,"XamAlloc":2}},
                  ["__imp__IoCompleteRequest","__imp__XamAlloc","__imp__XeKeysGetKey"],{"XamAlloc"})
        self.assertEqual(r["linked_imports"],3)
        self.assertEqual(r["runtime_imports"],1)
        self.assertEqual(r["unresolved_imports"],2)
        self.assertEqual(r["groups"]["object/filesystem/driver"][0]["direct_calls"],3)

    def test_direct_graph_uses_only_reachable_edges(self):
        from audit_aot_graph import reachable,shortest_path
        nodes={"entry":{"a","unknown"},"a":{"b"},"b":{"entry"},"unreachable":set()}
        parents=reachable(nodes,["entry"])
        self.assertEqual(set(parents),{"entry","a","b"})
        self.assertEqual(shortest_path("b",parents),["entry","a","b"])


class D3DHookTests(unittest.TestCase):
    def test_entry_hook_direct_and_indirect(self):
        from instrument_d3d import instrument
        fixture = '#include "functions.h"\nDEFINE_REX_FUNC(sub_82231110) {\n VITA_REX_EXEC(base).checkpoint(0x82231110u);\n return;\n}\n'
        result,seen=instrument(fixture)
        self.assertEqual(seen,{"82231110"})
        self.assertIn("if (vita_d3d_entry(0u, ctx, base)) return;",result)
        self.assertLess(result.index("checkpoint"),result.index("if (vita_d3d_entry"))
        self.assertEqual(instrument(fixture.replace("82231110","82231114"))[1],set())
        self.assertEqual(instrument(result),(result,{"82231110"}))
        with self.assertRaises(ValueError): instrument(result.replace("0u, ctx, base","1u, ctx, base"))
        for address,role in [("8223E7C8",12),("8223EB60",13),("8223EA08",14),("8223E888",15)]:
            out,seen=instrument(fixture.replace("82231110",address))
            self.assertEqual(seen,{address})
            self.assertIn(f"vita_d3d_entry({role}u, ctx, base)",out)

if __name__=="__main__":
    unittest.main()
