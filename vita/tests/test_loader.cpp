#include "vita_recomp/disc_io.hpp"
#include "vita_recomp/data_check.hpp"
#include "vita_recomp/media_install.hpp"
#include "vita_recomp/image_loader.hpp"
#include "vita_recomp/xex_layout.hpp"
#include "vita_recomp/screen.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <unistd.h>
namespace fs=std::filesystem;
using namespace vita_recomp;
namespace {
unsigned passed=0,failed=0;
void check(bool ok,const char* name){std::cout<<(ok?"PASS ":"FAIL ")<<name<<"\n";(ok?passed:failed)++;}
template<class Fn>void rejects(Fn fn,const char* name){try{fn();check(false,name);}catch(const std::exception&){check(true,name);}}
void w16(std::vector<uint8_t>& b,size_t o,uint16_t n){b.at(o)=uint8_t(n);b.at(o+1)=uint8_t(n>>8);}
void w32(std::vector<uint8_t>& b,size_t o,uint32_t n){w16(b,o,uint16_t(n));w16(b,o+2,uint16_t(n>>16));}
void b32(std::vector<uint8_t>& b,size_t o,uint32_t n){for(unsigned i=0;i<4;++i)b.at(o+i)=uint8_t(n>>(24-8*i));}
void entry(std::vector<uint8_t>& b,size_t o,uint16_t left,uint16_t right,uint32_t sector,uint32_t size,bool dir,const char* name){
    w16(b,o,left);w16(b,o+2,right);w32(b,o+4,sector);w32(b,o+8,size);b.at(o+12)=dir?0x10:0;b.at(o+13)=std::strlen(name);
    std::memcpy(b.data()+o+14,name,std::strlen(name));
}
void write(const fs::path& p,const std::vector<uint8_t>& b){
    std::ofstream f(p,std::ios::binary);f.write(reinterpret_cast<const char*>(b.data()),b.size());if(!f)throw std::runtime_error("fixture write");
}
struct Context {struct {uint64_t u64;} r1{},r3{};};
void synthetic_entry(Context& c,uint8_t* token){
    auto& mem=Execution<Context>::from(token).memory;
    c.r3.u64=mem.load<uint32_t>(0x82002000)+c.r1.u64;
    mem.store<uint32_t>(0x82002004,0x12345678);
}
struct Temp {
    fs::path dir;
    Temp(){char p[]="/tmp/vita-loader-XXXXXX";const char* d=mkdtemp(p);if(!d)throw std::runtime_error("mkdtemp");dir=d;}
    ~Temp(){std::error_code e;fs::remove_all(dir,e);}
};
}
int main(int argc,char** argv){
    Temp tmp;
    constexpr unsigned S=2048;
    std::vector<uint8_t> disc(40*S);
    std::memcpy(disc.data()+32*S,"MICROSOFT*XBOX*MEDIA",20);
    w32(disc,32*S+20,33);w32(disc,32*S+24,S);
    entry(disc,33*S,0,0,34,S,true,"demo");
    entry(disc,34*S,0,8,35,3,false,"first.bin");
    entry(disc,34*S+32,0,0,36,S,true,"data");
    entry(disc,36*S,0,0,37,3,false,"other.bin");
    std::memcpy(disc.data()+35*S,"abc",3);std::memcpy(disc.data()+37*S,"xyz",3);
    const auto img=tmp.dir/"disc.iso";write(img,disc);
    ReadOnlyDisc d(img.string());
    auto files=read_xdvdfs(d);
    check(files.size()==2&&files[0].path=="demo/first.bin"&&files[1].path=="demo/data/other.bin","nested XDVDFS");
    check(sha256_range(d,35*S,3)=="ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad","SHA256 abc");
    check(sha256_range(d,0,0)=="e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855","SHA256 empty");
    const auto dest=tmp.dir/"extracted";
    std::vector<ImportFile> plan{{files[0],"first.bin"},{files[1],"data/other.bin"}};
    uint64_t transferred=0;
    extract_disc_files(d,plan,dest.string(),[](void* u,const char*,uint64_t n,uint64_t){*static_cast<uint64_t*>(u)=n;},&transferred);
    check(transferred==6&&ReadOnlyDisc((dest/"data/other.bin").string()).size()==3&&
          !fs::exists(dest.string()+".importing"),"transactional streaming extraction");
    rejects([&]{extract_disc_files(d,plan,dest.string());},"never overwrite completed data");
    rejects([&]{extract_disc_files(d,{{files[0],"../escape"}},(tmp.dir/"bad").string());},"reject path traversal");
    rejects([&]{extract_disc_files(d,{{files[0],"CON.txt"}},(tmp.dir/"bad").string());},"reject Windows reserved path");
    const auto cancellation=tmp.dir/"cancel";
    rejects([&]{extract_disc_files(d,plan,cancellation.string(),[](void*,const char*,uint64_t,uint64_t){throw std::runtime_error("cancel");});},"cancel failed extraction");
    check(!fs::exists(cancellation)&&!fs::exists(cancellation.string()+".importing"),"failed extraction cleanup");
    check(!has_import_receipt(dest.string(),"verified"),"legacy extracted directory has no import receipt");
    rejects([&]{revalidate_disc_files(d,{{files[1],"first.bin"}},dest.string(),"verified");},"legacy import rejects changed data");
    check(!has_import_receipt(dest.string(),"verified"),"failed validation never publishes receipt");
    revalidate_disc_files(d,plan,dest.string(),"verified");
    check(has_import_receipt(dest.string(),"verified"),"original disc revalidation publishes receipt");
    auto fresh=tmp.dir/"fresh";
    extract_disc_files(d,plan,fresh.string(),nullptr,nullptr,"verified");
    check(has_import_receipt(fresh.string(),"verified"),"new receipt published with transactional extraction");
    auto modified=disc;w16(modified,34*S+32,8);write(tmp.dir/"cycle.iso",modified);
    rejects([&]{read_xdvdfs(ReadOnlyDisc((tmp.dir/"cycle.iso").string()));},"cyclic tree rejected");
    modified=disc;w32(modified,34*S+4,0xffffffffu);write(tmp.dir/"bounds.iso",modified);
    rejects([&]{read_xdvdfs(ReadOnlyDisc((tmp.dir/"bounds.iso").string()));},"out-of-range extent rejected");
    // Sparse XGD3 layout with offsets above 4 GiB.
    {
        auto p=tmp.dir/"sparse.iso";
        std::ofstream f(p,std::ios::binary);f.seekp(0x2080000);f.write(reinterpret_cast<const char*>(disc.data()),disc.size());
        f.seekp(0x100000000ull);f.write("LARGE",5);f.close();
        ReadOnlyDisc large(p.string());char s[5]{};large.read(0x100000000ull,s,5);
        check(read_xdvdfs(large).size()==2&&std::memcmp(s,"LARGE",5)==0,"XGD3 and 64-bit I/O");
    }
    std::string detail;
    check(!installed_media_ready(dest.string(),detail),"synthetic data not accepted as supported title");
    rejects([&]{import_owned_media(img.string(),(tmp.dir/"not-title").string());},"disc import rejects unsupported media");
    // Original synthetic memory-layout PE32. Distinct text/data protections.
    std::vector<uint8_t> pe(0x3000);
    pe[0]='M';pe[1]='Z';w32(pe,60,0x80);std::memcpy(pe.data()+0x80,"PE\0\0",4);
    w16(pe,0x84,0x1f2);w16(pe,0x86,2);w16(pe,0x94,224);w16(pe,0x96,0x100);
    const size_t h=0x98;w16(pe,h,0x10b);w32(pe,h+16,0x1000);w32(pe,h+28,0x82000000);
    w32(pe,h+56,0x3000);w32(pe,h+60,0x200);w16(pe,h+68,14);
    const size_t sec=h+224;w32(pe,sec+8,0x1000);w32(pe,sec+12,0x1000);w32(pe,sec+36,0x60000020);
    w32(pe,sec+40+8,0x1000);w32(pe,sec+40+12,0x2000);w32(pe,sec+40+36,0xc0000040);
    pe[0x2003]=42;write(tmp.dir/"image.pe",pe);
    Execution<Context> e(6*4096);
    auto image=load_mapped_pe(ReadOnlyDisc((tmp.dir/"image.pe").string()),e.memory);
    auto stack=allocate_guest_stack(e.memory,0x70000000,8192);
    Execution<Context>::Mapping funcs[]={{image.entry,synthetic_entry}};e.install(funcs,1);
    Context c{};call_entry(e,image,stack,c);
    check(image.entry==0x82001000&&c.r3.u64==stack.sp+42&&e.memory.load<uint32_t>(0x82002004)==0x12345678,"mapped image and first guest call");
    rejects([&]{e.memory.store<uint32_t>(image.entry,0);},"read-only code pages");
    GuestMemory tiny(4096);
    rejects([&]{load_mapped_pe(ReadOnlyDisc((tmp.dir/"image.pe").string()),tiny);},"image budget enforcement");
    check(!tiny.committed_bytes(),"failed allocation leaves memory unchanged");
    // Synthetic XEX metadata with 4 KiB pages; use the same mapped PE.
    std::vector<uint8_t> xex(0x300);
    std::memcpy(xex.data(),"XEX2",4);
    b32(xex,8,uint32_t(xex.size()));b32(xex,16,0x80);b32(xex,20,2);
    b32(xex,24,0x10100);b32(xex,28,0x82001000);
    b32(xex,32,0x20200);b32(xex,36,0x2000);
    b32(xex,0x84,0x3000);b32(xex,0x80+0x10c,0x10000000);
    b32(xex,0x80+0x110,0x82000000);b32(xex,0x80+0x180,3);
    b32(xex,0x80+0x184,0x13);b32(xex,0x80+0x184+24,0x11);b32(xex,0x80+0x184+48,0x12);
    auto layout=read_xex_layout(xex.data(),xex.size());
    GuestMemory page_mem(0x3000);
    auto mapped=map_xex_image(layout,pe.data(),pe.size(),page_mem);
    check(mapped.entry==0x82001000&&layout.stack_size==0x2000&&page_mem.load<uint32_t>(0x82002000)==42,"security descriptor mapping");
    rejects([&]{page_mem.store<uint32_t>(0x82001000,0);},"XEX security code page read-only");
    // Import pairing and all-or-nothing variable relocation, including
    // read-only slots in the mapped image.
    auto import_layout=layout;
    import_layout.libraries={{"test.exe",{0x82002010,0x82001010,0x82001014}}};
    page_mem.store<uint32_t>(0x82002010,0x00000042);
    page_mem.protect(0x82001000,4096,true);
    page_mem.store<uint32_t>(0x82001014,0x00000043);
    page_mem.store<uint32_t>(0x82001010,0x01000042);
    page_mem.protect(0x82001000,4096,false);
    auto imports=read_xex_imports(import_layout,page_mem);
    check(imports.size()==2&&imports[0].thunk_address==0x82001010&&!imports[1].thunk_address,"import pairing by ordinal");
    rejects([&]{bind_xex_variables(import_layout,imports,{},page_mem);},"missing variable import fails closed");
    check(page_mem.load<uint32_t>(0x82001014)==0x43,"missing variable leaves original unchanged");
    bind_xex_variables(import_layout,imports,{{"test.exe",0x43,0x82002000}},page_mem);
    check(page_mem.load<uint32_t>(0x82001014)==0x82002000&&page_mem.load<uint32_t>(0x82002010)==0x42,"guest variable relocation");
    rejects([&]{page_mem.store<uint32_t>(0x82001014,0);},"import relocation restores code page protection");
    b32(xex,0x80+0x184+48,0x22);
    rejects([&]{read_xex_layout(xex.data(),xex.size());},"XEX descriptor extent mismatch");
    rejects([&]{read_xex_layout(xex.data(),32);},"truncated XEX headers");
    w32(pe,sec+40+12,0x1000);write(tmp.dir/"overlap.pe",pe);
    rejects([&]{load_mapped_pe(ReadOnlyDisc((tmp.dir/"overlap.pe").string()),tiny);},"reject overlapping sections");
    // Optional native host preview uses the exact framebuffer renderer.
    if(argc==2){
        std::vector<uint32_t> frame(960*544);
        Screen screen(frame.data(),960,960,544);
        screen.message("INSTALL ORIGINAL DISC DATA","COPY YOUR USA XBOX 360 DISC TO:\nux0:data/vita-recomp-probe/disc.iso",
                       "EXECUTABLE NOT FOUND\nRUNTIME CHECKS PASSED","CROSS: IMPORT DISC   START: EXIT");
        std::ofstream ppm(argv[1],std::ios::binary);ppm<<"P6\n960 544\n255\n";
        for(uint32_t color:frame){char rgb[]={char(color),char(color>>8),char(color>>16)};ppm.write(rgb,3);}
        check(bool(ppm),"host framebuffer preview");
    }
    std::cout<<"LOADER RESULT "<<passed<<"/"<<passed+failed<<" passed\n";
    return failed?1:0;
}
