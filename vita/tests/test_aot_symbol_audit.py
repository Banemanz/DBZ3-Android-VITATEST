"""Title-independent regression for the fresh AOT source/alias audit."""
import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[2] / "tools" / "vita"
sys.path.insert(0, str(TOOLS))
spec = importlib.util.spec_from_file_location("audit_armv7_symbols", TOOLS / "audit-armv7-symbols.py")
audit = importlib.util.module_from_spec(spec)
spec.loader.exec_module(audit)


class AuditTests(unittest.TestCase):
    def test_inventory(self):
        self.assertEqual(audit.inventory("// DEFINE_REX_FUNC(sub_ignored) {\nDEFINE_REX_FUNC(xstart) {\n}\n"),
                         {("xstart", "W"), ("__imp__xstart", "T")})
        with self.assertRaises(ValueError):
            audit.inventory("DEFINE_REX_FUNC(xstart) {\n}\nDEFINE_REX_FUNC(xstart) {\n}\n")

    def test_actual_objects(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            source = root / "test_recomp.0.cpp"
            source.write_text("DEFINE_REX_FUNC(xstart) {\n}\nDEFINE_REX_FUNC(sub_82000000) {\n}\n")
            cxx = os.environ.get("CXX", "g++")
            nm = os.environ.get("NM", "nm")
            def compile_object(name, body):
                cpp, obj = root / (name + ".cpp"), root / (name + ".o")
                cpp.write_text(body)
                subprocess.run([cxx, "-c", str(cpp), "-o", str(obj)], check=True)
                return obj
            good = '''extern "C" {
void __imp__xstart() {}
void xstart() __attribute__((weak,alias("__imp__xstart")));
void __imp__sub_82000000() {}
void sub_82000000() __attribute__((weak,alias("__imp__sub_82000000")));
}
'''
            original = compile_object("good", good)
            self.assertEqual(audit.check(nm, source, original), 2)
            self.assertEqual(audit.check(nm, source, original, original), 2)
            missing = compile_object("missing", good.replace('void xstart() __attribute__((weak,alias("__imp__xstart")));', ""))
            strong = compile_object("strong", good.replace('void xstart() __attribute__((weak,alias("__imp__xstart")));', 'void xstart() {}'))
            extra = compile_object("extra", good + 'extern "C" void sub_unexpected() {}\n')
            for bad in (missing, strong, extra):
                with self.subTest(obj=bad.name):
                    with self.assertRaises(ValueError):
                        audit.check(nm, source, bad)
                    with self.assertRaises(ValueError):
                        audit.check(nm, source, original, bad)
            empty = root / "test_init.cpp"
            empty.write_text("// mapping table only\n")
            init = compile_object("init", 'extern "C" { int PPCFuncMappings = 1; }\n')
            self.assertEqual(audit.check(nm, empty, init), 0)
            with self.assertRaises(ValueError):
                audit.check(nm, empty, original)


if __name__ == "__main__":
    unittest.main()
