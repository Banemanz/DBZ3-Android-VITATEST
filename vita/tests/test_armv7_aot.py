import pathlib
import random
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / "tools" / "vita"))
import optimize_armv7_aot as opt

HEAD = """DEFINE_REX_FUNC(example) {
    VITA_REX_EXEC(base).checkpoint(0x82000000u);
    if (vita_d3d_entry(0u, ctx, base)) return;
    PPCCRRegister cr6{};
    PPCXERRegister xer{};
"""
PAIR = """    cr6.compare<int32_t>(ctx.r3.s32, -1, xer);
    // bne
    if (!cr6.eq) goto loc_82000020;
    ctx.r4.u64 = 1;
loc_82000020:
    VITA_REX_EXEC(base).checkpoint(0x82000020u);
"""
ROT = "    ctx.r5.u64 = __builtin_rotateleft64(ctx.r3.u32 | (ctx.r3.u64 << 32), 7) & 0xFFFFFFF0;\n"

class StaticAotTests(unittest.TestCase):
    def test_exact_rewrites_preserve_checkpoints_and_hooks(self):
        original = HEAD + PAIR + ROT + "}\n"
        result, stats = opt.rewrite(original)
        self.assertEqual(stats["integer_branch_pairs"], 1)
        self.assertEqual(stats["word_rotates"], 1)
        self.assertNotIn("cr6.compare", result)
        self.assertNotIn("PPCCRRegister cr6", result)
        self.assertIn("static_cast<int32_t>(ctx.r3.s32) != static_cast<int32_t>(-1)", result)
        self.assertIn("std::rotl(uint32_t(ctx.r3.u32), 7)", result)
        self.assertIn("if (vita_d3d_entry", result)
        self.assertEqual(result.count(".checkpoint("), 2)
        again, again_stats = opt.rewrite(result)
        self.assertEqual(again, result)
        self.assertEqual(again_stats["word_rotates"], 0)

    def test_unknown_cr_use_retains_all_flags(self):
        for extra in ("ctx.r6.u64 = cr6.raw();", "other(cr6);", "if (cr6.lt) return;",
                      "cr6.set_raw(5);", "ctx.cr6 = cr6;"):
            original = HEAD + PAIR + extra + "\n}\n"
            result, stats = opt.rewrite(original)
            self.assertEqual(result, original)
            self.assertEqual(stats["integer_branch_pairs"], 0)

    def test_label_or_statement_splits_pair(self):
        for middle in ("loc_82000004:", "ctx.r3.u64 = 12;", "call(ctx,base);"):
            original = HEAD + PAIR.replace("// bne", middle) + "}\n"
            self.assertEqual(opt.rewrite(original)[0], original)

    def test_unsupported_rotates_and_comments(self):
        bad = [ROT.replace("0xFFFFFFF0", "0x100000000"),
               ROT.replace("<< 32", "<< 31"),
               ROT.replace("ctx.r3.u64 <<", "ctx.r4.u64 <<"),
               ROT.replace("7)", "64)"),
               ROT.replace("= __builtin", "= 1 + __builtin"),
               "// " + ROT, 'const char* sample = "' + ROT.strip() + '";\n']
        for fragment in bad:
            original = HEAD + fragment + "}\n"
            self.assertEqual(opt.rewrite(original)[0], original)

    def test_ram_windows_barriers_and_base_write(self):
        load = "    ctx.r4.u64 = REX_LOAD_U32(ctx.r1.u32 + -8);\n"
        store = "    REX_STORE_U16(ctx.r1.u32 + 3, ctx.r4.u32);\n"
        last = "    ctx.r1.u64 = REX_LOAD_U64(ctx.r1.u32 + 16);\n"
        result, stats = opt.rewrite(HEAD + load + store + last + load + "}\n")
        self.assertEqual(stats["ram_windows"], 1)
        self.assertEqual(stats["ram_window_operations"], 3)
        self.assertIn("uint32_t(-8), 32u, ::vita_recomp::Access::write", result)
        self.assertIn("window_load<uint64_t>(vita_span, 24u)", result)
        self.assertEqual(result.count("REX_LOAD_U32"),1)
        for barrier in ("loc_82000010:\n", "    VITA_REX_EXEC(base).checkpoint(0u);\n",
                        "    call(ctx,base);\n", "    ctx.r1.u64 = 0;\n",
                        "    REX_MM_STORE_U32(ctx.r1.u32 + 4, ctx.r4.u32);\n"):
            original=HEAD+load+barrier+store+last+"}\n"
            self.assertEqual(opt.rewrite(original)[0],original)
        original=HEAD+"    if (ctx.r3.u32)\n"+load+store+last+"}\n"
        self.assertEqual(opt.rewrite(original)[0],original)

    def test_raw_fpr_adjacent_pairs(self):
        a="    ctx.f1.u64 = REX_LOAD_U64(ctx.r3.u32 + 8);\n"
        b="    ctx.f2.u64 = REX_LOAD_U64(ctx.r3.u32 + 16);\n"
        result,stats=opt.rewrite(HEAD+a+b+"}\n")
        self.assertEqual(stats["ram_window_operations"],2)
        self.assertIn("window_load<uint64_t>",result)
        # Do not pair across a conditional or mixed load/store.
        for tail in ("    if (ctx.r4.u32)\n"+b,
                     "    REX_STORE_U64(ctx.r3.u32 + 16, ctx.f2.u64);\n"):
            source=HEAD+a+tail+"}\n"
            self.assertEqual(opt.rewrite(source)[0],source)
        # Store pairs must not consume an FP register as a numeric double.
        result,stats=opt.rewrite(HEAD+"    REX_STORE_U64(ctx.r3.u32 + 8, ctx.f1.u64);\n"+
           "    REX_STORE_U64(ctx.r3.u32 + 16, ctx.f2.u64);\n"+"}\n")
        self.assertEqual(stats["ram_window_operations"],2)
        self.assertIn("ctx.f1.u64",result)

    def test_float_temp_signed_and_link_register_windows(self):
        fragment = """    temp.u32 = REX_LOAD_U32(ctx.r3.u32 + 0);
    ctx.f0.f64 = double(temp.f32);
    temp.f32 = float(ctx.f0.f64);
    REX_STORE_U32(ctx.r3.u32 + 4, temp.u32);
    ctx.r9.s64 = int16_t(REX_LOAD_U16(ctx.r3.u32 + 8));
    ctx.lr = ctx.r9.u64;
    ctx.r11.s64 = int32_t(REX_LOAD_U32(ctx.r3.u32 + 12));
"""
        transformed,stats=opt.rewrite(HEAD+fragment+"}\n")
        self.assertEqual(stats["ram_window_operations"],4)
        self.assertIn("int16_t(VITA_REX_MEM.window_load<uint16_t>",transformed)
        self.assertIn("int32_t(VITA_REX_MEM.window_load<uint32_t>",transformed)
        self.assertIn("temp.u32 = VITA_REX_MEM.window_load<uint32_t>",transformed)
        self.assertIn("ctx.f0.f64 = double(temp.f32);",transformed)
        self.assertIn("ctx.lr = ctx.r9.u64;",transformed)
        for barrier in ("ctx.fpscr.disableFlushMode();", "loc_82000004:", "ctx.r3.u64 = 0;", "unknown(ctx);"):
            single="    temp.u32 = REX_LOAD_U32(ctx.r3.u32 + 0);\n"
            orig=HEAD+single+"    "+barrier+"\n"+single+"}\n"
            self.assertEqual(opt.rewrite(orig)[0],orig)

    @unittest.skipUnless(shutil.which("g++"), "native compiler required")
    def test_compiled_ram_window(self):
        source="""DEFINE_REX_FUNC(fixture) {
    Reg temp{};
    ctx.f1.u64 = REX_LOAD_U64(ctx.r2.u32 + 0);
    ctx.f2.u64 = REX_LOAD_U64(ctx.r2.u32 + 8);
    REX_STORE_U64(ctx.r2.u32 + 16, ctx.f2.u64);
    REX_STORE_U64(ctx.r2.u32 + 24, ctx.f1.u64);
    temp.u32 = REX_LOAD_U32(ctx.r2.u32 + 32);
    ctx.f1.f64 = double(temp.f32);
    temp.f32 = float(ctx.f1.f64);
    REX_STORE_U32(ctx.r2.u32 + 36, temp.u32);
    ctx.r5.s64 = int16_t(REX_LOAD_U16(ctx.r2.u32 + 40));
    ctx.lr = ctx.r5.u64;
    ctx.r4.u64 = REX_LOAD_U32(ctx.r1.u32 + -8);
    ctx.r4.u64 = ctx.r4.u64 + 17;
    REX_STORE_U16(ctx.r1.u32 + 3, ctx.r4.u32);
    ctx.r5.u64 = REX_LOAD_U64(ctx.r1.u32 + 16);
    ctx.r1.u64 = REX_LOAD_U32(ctx.r1.u32 + 4);
}
"""
        transformed, stats=opt.rewrite(source)
        self.assertEqual(stats["ram_window_operations"],11)
        self.assertEqual(stats["ram_window_bridged_assignments"],3)
        root=pathlib.Path(__file__).resolve().parents[2]
        prelude=r"""
#include "vita_recomp/guest_memory.hpp"
#include <random>
#include <cstdio>
using namespace vita_recomp;
union Reg { uint64_t u64; uint32_t u32; int64_t s64; double f64; float f32; };
struct Context { Reg r1,r4,r5,r2,f1,f2; uint64_t lr=0; };
#define DEFINE_REX_FUNC(name) void name(Context& ctx, GuestMemory* base)
#define VITA_REX_MEM (*base)
#define REX_LOAD_U32(a) base->load<uint32_t>(uint32_t(a))
#define REX_LOAD_U64(a) base->load<uint64_t>(uint32_t(a))
#define REX_LOAD_U16(a) base->load<uint16_t>(uint32_t(a))
#define REX_STORE_U32(a,v) base->store<uint32_t>(uint32_t(a),uint32_t(v))
#define REX_STORE_U16(a,v) base->store<uint16_t>(uint32_t(a),uint16_t(v))
#define REX_STORE_U64(a,v) base->store<uint64_t>(uint32_t(a),uint64_t(v))
"""
        main=r"""
int main(){
    GuestMemory a(65536),b(65536);
    if(!a.commit(0x10000,8192)||!b.commit(0x10000,8192))return 1;
    std::mt19937 rng(62);
    uint8_t bytes[8192];for(auto& x:bytes)x=uint8_t(rng());
    a.write(0x10000,bytes,sizeof(bytes));b.write(0x10000,bytes,sizeof(bytes));
    for(unsigned i=0;i<32768;++i){
        Context x{{0x10000u+rng()%8192},{rng()},{rng()},{0x10000u+rng()%8192},{rng()},{rng()}},y=x;
        auto call=[](auto fn,Context& c,GuestMemory& m){
            try {fn(c,&m);return uint64_t(0);}
            catch(const Fault& e){return (uint64_t(e.address())<<16)|(uint64_t(e.size())<<8)|unsigned(e.code());}
        };
        auto fa=call(original::fixture,x,a),fb=call(optimized::fixture,y,b);
        if(fa!=fb||std::memcmp(&x,&y,sizeof(x)))return 2;
        if(i==16384&&(!a.protect(0x11000,4096,false)||!b.protect(0x11000,4096,false)))return 3;
    }
    uint8_t x[8192],y[8192];a.read(0x10000,x,sizeof(x));b.read(0x10000,y,sizeof(y));
    if(std::memcmp(x,y,sizeof(x)))return 4;
    std::puts("32768 compiled checked RAM-window differentials");return 0;
}
"""
        with tempfile.TemporaryDirectory() as temp:
            p=pathlib.Path(temp)
            (p/"window.cpp").write_text(prelude+"namespace original{\n"+source+"}\nnamespace optimized{\n"+transformed+"}\n"+main)
            subprocess.run(["g++","-std=c++20","-O2","-I",str(root/"vita/include"),
                            str(p/"window.cpp"),str(root/"vita/src/guest_memory.cpp"),"-o",str(p/"test")],check=True)
            subprocess.run([str(p/"test")],check=True)

    def test_all_units_overlay_and_new_output(self):
        with tempfile.TemporaryDirectory() as temp:
            root=pathlib.Path(temp)
            src, hooks, dst = root/"src", root/"hooks", root/"dst"
            src.mkdir(); hooks.mkdir()
            (src/"fixture_init.cpp").write_text("int marker;\n")
            name="fixture_recomp.0.cpp"
            (src/name).write_text((HEAD+PAIR+ROT+"}\n").replace("    if (vita_d3d_entry(0u, ctx, base)) return;\n",""))
            (hooks/name).write_text(HEAD+PAIR+ROT+"}\n")
            result=opt.prepare(src,dst,hooks)
            self.assertEqual(result["units"],2)
            self.assertEqual(result["word_rotates"],1)
            self.assertIn("vita_d3d_entry", (dst/name).read_text())
            self.assertIn("__builtin_rotateleft64", (src/name).read_text())
            with self.assertRaises(ValueError):
                opt.prepare(src,dst,hooks)
            (hooks/name).write_text((HEAD+PAIR+ROT+"}\n").replace("checkpoint(0x82000020u)", "checkpoint(0x82000024u)"))
            with self.assertRaisesRegex(ValueError, "checkpoint inventory"):
                opt.prepare(src,root/"invalid",hooks)
            self.assertFalse((root/"invalid").exists())

    @unittest.skipUnless(shutil.which("g++"), "native compiler required")
    def test_compiled_differential(self):
        # Generate every shift, narrow-mask, signedness, branch inversion
        # from synthetic functions. Run transformed and original from
        # identical machine-register and checkpoint state.
        rng=random.Random(0x59)
        source=[]
        for n in range(64):
            ty=("int32_t","uint32_t","int64_t","uint64_t")[n%4]
            member=("s32","u32","s64","u64")[n%4]
            flag=("eq","lt","gt")[n%3]
            neg="!" if n&1 else ""
            mask=rng.getrandbits(32) if n>1 else (0 if n==0 else 0xffffffff)
            source.append(f"""DEFINE_REX_FUNC(fn_{n}) {{
    VITA_REX_EXEC(base).checkpoint(0x82000000u);
    PPCCRRegister cr6{{}};
    PPCXERRegister xer{{}};
    ctx.r5.u64 = __builtin_rotateleft64(ctx.r3.u32 | (ctx.r3.u64 << 32), {n}) & 0x{mask:08X};
    cr6.compare<{ty}>(ctx.r3.{member}, ctx.r4.{member}, xer);
    if ({neg}cr6.{flag}) goto loc_82000020;
    ctx.r5.u64 ^= 0x123456789abcdef0ull;
loc_82000020:
    VITA_REX_EXEC(base).checkpoint(0x82000020u);
}}\n""")
        original="".join(source)
        optimized, stats=opt.rewrite(original)
        self.assertEqual(stats["word_rotates"],64)
        self.assertEqual(stats["integer_branch_pairs"],64)
        prelude=r"""
#include <bit>
#include <cstdint>
#include <random>
#include <cstdio>
union Reg { uint64_t u64; int64_t s64; uint32_t u32; int32_t s32; };
struct Context { Reg r3,r4,r5; };
struct PPCXERRegister{uint8_t so=0;};
struct PPCCRRegister{uint8_t lt,gt,eq,so;template<class T>void compare(T a,T b,const PPCXERRegister& x){lt=a<b;gt=a>b;eq=a==b;so=x.so;}};
struct Exec {unsigned count=0;void checkpoint(unsigned p){count=(count*19)^p;}};
#define VITA_REX_EXEC(x) (*(x))
#define DEFINE_REX_FUNC(name) void name(Context& ctx, Exec* base)
#define __builtin_rotateleft64(a,b) std::rotl(uint64_t(a),int(b))
"""
        main="int main(){std::mt19937_64 rng(1);unsigned count=0;\n"
        for n in range(64):
            main+=f"""for(unsigned i=0;i<8192;++i){{Context a{{{{rng()}} ,{{rng()}},{{rng()}}}},b=a; if(i<8){{a.r3.u64=b.r3.u64=i&1?0:~0ull;a.r4.u64=b.r4.u64=i&2?0:~0ull;}} Exec x,y;
            original::fn_{n}(a,&x);optimized::fn_{n}(b,&y); if(a.r5.u64!=b.r5.u64||x.count!=y.count)return 1; ++count;}}\n"""
        main+='std::printf("%u compiled integer transform parity cases\\n",count);}\n'
        with tempfile.TemporaryDirectory() as temp:
            p=pathlib.Path(temp)
            (p/"test.cpp").write_text(prelude+"namespace original{\n"+original+"}\nnamespace optimized{\n"+optimized+"}\n"+main)
            subprocess.run(["g++","-std=c++20","-O2",str(p/"test.cpp"),"-o",str(p/"test")],check=True)
            subprocess.run([str(p/"test")],check=True)

if __name__=="__main__":
    unittest.main()
