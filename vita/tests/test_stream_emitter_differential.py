"""Compile actual rewritten statements and compare RAM/register/fault state."""
import pathlib, subprocess, tempfile, unittest, sys
ROOT=pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'tools/vita'))
from batch_armv7_streams import rewrite

class StreamDifferential(unittest.TestCase):
    def test_compiled_stream_fault_parity(self):
        original="""\tea = 4 + ctx.r7.u32;
\tREX_STORE_U32(ea, ctx.r11.u32);
\tctx.r7.u32 = ea;
\tctx.r11.u64 = ctx.r12.u64 + 4;
\tea = 8 + ctx.r7.u32;
\tctx.r13.u64 = REX_LOAD_U64(ea);
\tctx.r7.u32 = ea;
\tea = -6 + ctx.r7.u32;
\tREX_STORE_U16(ea, ctx.r11.u16);
\tctx.r7.u32 = ea;
\tea = 14 + ctx.r7.u32;
\tctx.r14.u64 = REX_LOAD_U8(ea);
\tctx.r7.u32 = ea;
"""
        optimized,stats=rewrite(original)
        self.assertEqual(stats["accesses"],4)
        source=r'''
#include "vita_recomp/guest_memory.hpp"
#include <array>
#include <random>
#include <iostream>
#include <cassert>
using namespace vita_recomp;
struct Reg { union { uint64_t u64; uint32_t u32; uint16_t u16; }; };
struct Context {Reg r7{},r11{},r12{},r13{},r14{};};
#define VITA_REX_MEM m
#define REX_STORE_U32(a,b) m.store<uint32_t>(a,b)
#define REX_STORE_U16(a,b) m.store<uint16_t>(a,b)
#define REX_LOAD_U64(a) m.load<uint64_t>(a)
#define REX_LOAD_U8(a) m.load<uint8_t>(a)
void before(GuestMemory& m,Context& ctx){uint32_t ea;
''' + original + r'''
}
void after(GuestMemory& m,Context& ctx){uint32_t ea;
''' + optimized + r'''
}
struct Observation {
    FaultCode code=FaultCode::mmio; uint32_t addr=0; size_t n=0;
    bool operator==(const Observation& r) const {return code==r.code&&addr==r.addr&&n==r.n;}
};
Observation run(GuestMemory& m,Context& c,bool opt) {
    try{if(opt)after(m,c);else before(m,c);}
    catch(const Fault& f){return {f.code(),f.address(),f.size()};}
    return {};
}
int main(){
    GuestMemory a(1<<20),b(1<<20);
    std::mt19937 rng(0x74);
    std::array<uint8_t,8192> initial{},x{},y{};
    for(auto& v:initial)v=uint8_t(rng());
    constexpr uint32_t base=0x10000;
    assert(a.commit(base,8192)&&b.commit(base,8192));
    assert(a.alias(0x40000,base,8192)&&b.alias(0x40000,base,8192));
    a.write(base,initial.data(),initial.size()); b.write(base,initial.data(),initial.size());
    unsigned count=0;
    for(unsigned mode=0;mode<3;++mode){
        if(mode==1)assert(a.protect(base+4096,4096,false)&&b.protect(base+4096,4096,false));
        if(mode==2)assert(a.unmap(base+4096,4096)&&b.unmap(base+4096,4096));
        for(unsigned i=0;i<8192;++i){
            Context l{},r{};l.r7.u64=0xabcde00000000000ull|((i&1?base:0x40000)+i);
            l.r11.u64=rng();l.r12.u64=rng();r=l;
            assert(run(a,l,false)==run(b,r,true));
            assert(l.r7.u64==r.r7.u64&&l.r11.u64==r.r11.u64&&l.r12.u64==r.r12.u64&&l.r13.u64==r.r13.u64&&l.r14.u64==r.r14.u64);
            ++count;
        }
        size_t n=mode==2?4096:8192;a.read(base,x.data(),n);b.read(base,y.data(),n);
        assert(x==y);
    }
    std::cout<<"Generated ARMv7 stream differential: "<<count<<" RAM/alias/protected/unmapped cases\n";
}
'''
        with tempfile.TemporaryDirectory() as d:
            f=pathlib.Path(d)/'test.cpp'; exe=f.with_suffix('')
            f.write_text(source)
            subprocess.run(['g++','-std=c++17','-O2','-I',str(ROOT/'vita/include'),str(f),str(ROOT/'vita/src/guest_memory.cpp'),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True)
