#include "vita_recomp/disc_io.hpp"
#include "vita_recomp/data_check.hpp"
#include "vita_recomp/media_install.hpp"
#include "vita_recomp/image_loader.hpp"
#include "vita_recomp/xex_layout.hpp"
#include "vita_recomp/kernel_abi.hpp"
#include "vita_recomp/render_core.hpp"
#include "vita_recomp/graphics_device.hpp"
#include "vita_recomp/xenos_draw.hpp"
#include "vita_recomp/edram.hpp"
#include "vita_recomp/d3d_native_submit.hpp"
#include "vita_recomp/native_lower.hpp"
#include "vita_recomp/native_graph.hpp"
#include "gxp/gxp_reader.hpp"
#include <chrono>
#include <cmath>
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
struct Context {struct {uint64_t u64;} r1{},r3{},r4{},r5{},r6{},r7{},r8{},r9{},r10{};};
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
    {
        using namespace vita_recomp::render;
        constexpr uint32_t w=129,h=91;
        auto base=clear_frame(0xff293b55);
        ReferenceSurface expected,actual;
        reference_submit(base,expected,w,h,false);
        for(uint32_t y=0;y<h;++y)for(uint32_t x=0;x<w;++x){
            auto i=size_t(y)*w+x;
            if(x>12&&x<60&&y>4&&y<75){expected.depth[i]=.25f;expected.stencil[i]=3;}
            if(x>=80&&y>=20){expected.depth[i]=.75f;expected.stencil[i]=9;}
        }
        auto seed=make_native_depth_seed(expected,w,h);
        check(bool(seed)&&seed->geometry.indices.size()==12,"M63 nonuniform depth/stencil compressed to two rectangles");
        if(seed){
            auto replay=base;check(prepend_native_depth_seed(replay,*seed),"M63 seed prepends geometry with independent index offsets");
            reference_submit(base,actual,w,h,false);
            std::fill(actual.depth.begin(),actual.depth.end(),seed->background.first);
            std::fill(actual.stencil.begin(),actual.stencil.end(),seed->background.second);
            reference_submit(replay,actual,w,h,true);
            bool same_depth=std::equal(expected.depth.begin(),expected.depth.end(),actual.depth.begin(),[](float a,float b){return std::abs(a-b)<2e-6f;});
            check(same_depth&&expected.stencil==actual.stencil&&expected.color.rgba==actual.color.rgba,
                  "M63 restored depth/stencil and preserved masked color at odd surface dimensions");
            auto overlay=clear_frame(0xff5ab8de);for(auto& v:overlay.vertices)v.z=.5f;
            auto& d=overlay.draws.front();d.depth=Depth::less;d.stencil_front.test=Depth::equal;
            d.stencil_front.reference=9;d.stencil_back=d.stencil_front;
            reference_submit(overlay,expected,w,h,true);reference_submit(overlay,actual,w,h,true);
            check(expected.color.rgba==actual.color.rgba&&expected.stencil==actual.stencil,
                  "M63 restored state drives subsequent depth/stencil tests");
            if(argc==2){std::ofstream ppm(std::string(argv[1])+".m63-depth-seed.ppm",std::ios::binary);
                ppm<<"P6\n"<<w<<" "<<h<<"\n255\n";for(auto c:actual.color.rgba){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
                check(bool(ppm),"M63 depth seed reference image");}
        }
        for(size_t i=0;i<expected.depth.size();++i)expected.depth[i]=float(i)/float(expected.depth.size());
        check(!make_native_depth_seed(expected,w,h,64),"M63 high-entropy depth retains bounded reference fallback");
    }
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
    {
        auto more=xex;b32(more,20,4);
        b32(more,40,0x30000);b32(more,44,0x40);
        b32(more,48,0x50001);b32(more,52,123);
        auto meta=read_xex_layout(more.data(),more.size());
        GuestMemory gm(512*1024);KernelAbi kernel(gm);
        auto thread=kernel.bootstrap(meta);kernel.load_module(meta,"fixture.xex");
        auto h=kernel.module().module_handle(0),p=gm.load<uint32_t>(h+0x58);
        check(h&&gm.load<uint32_t>(h+0x1c)==meta.image.base&&gm.load<uint32_t>(h+0x3c)==meta.image.entry,"guest loader module descriptor");
        auto cert=std::find_if(kernel.module().variables().begin(),kernel.module().variables().end(),
            [](const VariableImport& v){return v.ordinal==0x266&&v.library=="xboxkrnl.exe";});
        check(cert!=kernel.module().variables().end()&&gm.load<uint32_t>(cert->guest_address)==0,
            "certification monitor variable is readable null when unattached");
        check(kernel.module().header_field(p,0x30000)==0x40&&kernel.module().privilege(6)==1&&kernel.module().privilege(7)==0,"original XEX header scalar and privilege");
        check(gm.load<uint32_t>(kernel.module().header_field(p,0x50001))==123,"XEX immediate pointer field");
        rejects([&]{gm.store<uint32_t>(p,0);},"guest header remains read-only");
        auto out=thread.stack.base;KernelAbi::Result result;
        check(kernel.invoke(0x110,{0xfffffffe,kernel.module().thread_type(),out},result)&&result.value==0&&gm.load<uint32_t>(out)==thread.kthread,"typed reference current thread");
        check(kernel.invoke(0x110,{0xfffffffe,kernel.module().event_type(),out},result)&&result.value==0xc0000024,"typed object mismatch");
        check(kernel.invoke(0x10f,{thread.kthread},result)&&!result.writes_r3,"reference managed object by pointer");
        check(kernel.invoke(0x105,{thread.kthread},result)&&result.value==0,"balanced object dereference");
        check(kernel.invoke(0x105,{thread.kthread},result)&&result.value==0,"pointer reference retains second ownership");
        rejects([&]{kernel.invoke(0x105,{thread.kthread},result);},"reject unbalanced dereference");
        rejects([&]{kernel.invoke(0x10f,{out},result);},"reject reference to unregistered guest address");
        // Generic independent linked module record lifecycle without a SDK context.
        kernel.thread_runner([](uint32_t a){return a==0x83001000;},[](uint32_t,const std::array<uint32_t,4>&){return 0;});
        kernel.register_linked_module({"fixture.dll",0x83000000,0x2000,0x83001000,0x10000000,false,{{1,"Entry",0x83001000}}});
        auto name=out+64;gm.write(name,"FIXTURE.DLL",12);
        check(!kernel.module().module_handle(name),"inactive prelinked module has no handle");
        check(kernel.invoke(0x199,{name,0,0x10000000,out},result)&&result.value==0&&gm.load<uint32_t>(out),"load explicitly linked module");
        auto dll=gm.load<uint32_t>(out);
        check(gm.load<uint32_t>(dll+0x1c)==0x83000000&&gm.load<uint32_t>(dll+0x3c)==0x83001000&&gm.load<uint16_t>(dll+0x40)==1,"linked module loader record");
        check(kernel.invoke(0x197,{dll,1,out},result)&&result.value==0&&gm.load<uint32_t>(out)==0x83001000,"linked export ordinal resolves mapped address");
        gm.write(name,"Entry",6);
        check(kernel.invoke(0x197,{dll,name,out},result)&&result.value==0&&gm.load<uint32_t>(out)==0x83001000,"linked export case-sensitive name");
        gm.write(name,"entry",6);
        check(kernel.invoke(0x197,{dll,name,out},result)&&result.value==0xc0000263&&!gm.load<uint32_t>(out),"missing export is an explicit error");
        check(kernel.invoke(0x1a1,{dll},result)&&result.value==0,"unload linked module reference");
        check(kernel.invoke(0x197,{dll,1,out},result)&&result.value==0xc0000008&&!gm.load<uint32_t>(out),"stale module handle refuses lookup");
        gm.write(name,"UNREGISTERED.XEX",17);
        check(kernel.invoke(0x199,{name,0,0,out},result)&&result.value==0xc000000f&&!gm.load<uint32_t>(out),"unregistered image fails closed");

    }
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
    std::vector<VariableImport> guards;
    bind_xex_variables(import_layout,imports,{},page_mem,&guards);
    check(guards.size()==1&&guards[0].ordinal==0x43&&guards[0].guest_address==0x6df00000,
          "diagnostic missing variable uses an inaccessible guard");
    rejects([&]{(void)page_mem.load<uint32_t>(guards[0].guest_address);},"unimplemented variable guard faults");
    // Restore the original test slot before testing the strict path.
    page_mem.protect(imports.back().value_address&~4095u,4096,true);
    page_mem.store<uint32_t>(imports.back().value_address,0x43);
    bind_xex_variables(import_layout,imports,{{"test.exe",0x43,0x82002000}},page_mem);
    check(page_mem.load<uint32_t>(0x82001014)==0x82002000&&page_mem.load<uint32_t>(0x82002010)==0x42,"guest variable relocation");
    rejects([&]{page_mem.store<uint32_t>(0x82001014,0);},"import relocation restores code page protection");
    b32(xex,0x80+0x184+48,0x22);
    rejects([&]{read_xex_layout(xex.data(),xex.size());},"XEX descriptor extent mismatch");
    rejects([&]{read_xex_layout(xex.data(),32);},"truncated XEX headers");
    w32(pe,sec+40+12,0x1000);write(tmp.dir/"overlap.pe",pe);
    rejects([&]{load_mapped_pe(ReadOnlyDisc((tmp.dir/"overlap.pe").string()),tiny);},"reject overlapping sections");
    // Mounted media I/O uses only registered paths; PPC pointers are decoded
    // as guest big-endian fields, and duplicated handles share position.
    {
        GuestMemory m(512*1024);m.commit(0x20000,8192);m.commit(0x30000,4096);m.commit(0x50000,4096);
        std::vector<uint8_t> bytes(5000);for(size_t i=0;i<bytes.size();++i)bytes[i]=uint8_t(i*13);
        write(dest/"scatter.bin",bytes);
        KernelObjects obj(m);obj.mount_read_only("game:",dest.string(),{"first.bin","data/other.bin","scatter.bin"});
        constexpr uint32_t base=0x20000,desc=base+32,attrs=base+48,name=base+96,ios=base+128;
        auto path=[&](const std::string& text){
            m.write(name,text.data(),text.size());m.store<uint16_t>(desc,uint16_t(text.size()));
            m.store<uint16_t>(desc+2,uint16_t(text.size()));m.store<uint32_t>(desc+4,name);
            m.store<uint32_t>(attrs,0);m.store<uint32_t>(attrs+4,desc);
        };
        auto call=[&](uint16_t id,KernelArgs args){KernelObjects::Result r;if(!obj.invoke(id,args,r))throw std::runtime_error("missing object handler");return r.value;};
        // The default optical-drive alias resolves actual registered files,
        // irrespective of case, slash style and trailing directory slash.
        path("D:\\data\\");
        check(call(0xdf,{base+12,0x00100001,attrs,ios,3})==0&&m.load<uint32_t>(ios)==0,"startup D: directory alias with exact access/options");
        check(call(0xe8,{m.load<uint32_t>(base+12),ios,base+208,24,5})==0,"D: directory handle query");
        auto optical_dir=m.load<uint32_t>(base+12);
        path("OTHER.BIN");m.store<uint32_t>(attrs,optical_dir);
        check(call(0xdf,{base+24,0x80000000,attrs,ios,0x40})==0,"open media relative to D: directory handle");
        auto relative=m.load<uint32_t>(base+24);
        check(call(0xf0,{relative,0,0,0,ios,base+256,3,0})==0&&m.load<uint32_t>(ios+4)==3,"relative media file reads actual bytes");
        call(0xcf,{relative});
        path("../first.bin");m.store<uint32_t>(attrs,optical_dir);
        check(call(0xdf,{base+24,0x80000000,attrs,ios,0})==0xc000000d,"relative root cannot traverse parent");
        path("D:/first.bin");m.store<uint32_t>(attrs,optical_dir);
        check(call(0xdf,{base+24,0x80000000,attrs,ios,0})==0xc000000d,"relative root cannot change drive");
        call(0xcf,{optical_dir});
        path("D:\\FIRST.BIN");
        check(call(0xe7,{attrs,base+512})==0&&m.load<uint64_t>(base+552)==3,"D: resolves verified file");
        path("D:\\..\\disc.iso");
        check(call(0xdf,{base+12,0x80000000,attrs,ios,0})==0xc000000d,"D: alias rejects traversal");
        path("D:\\FIRST.BIN");
        check(call(0xd2,{base+12,0x40000000,attrs,ios,0,0,0,1,0x20})==0xc0000022,"D: alias remains read only");
        // Guest DOS-device links may only target already mounted storage.
        path("\\??\\disc:");
        auto target_desc=base+64,target_name=base+320;
        auto target=[&](const std::string& text){
            m.write(target_name,text.data(),text.size());
            m.store<uint16_t>(target_desc,uint16_t(text.size()));
            m.store<uint16_t>(target_desc+2,uint16_t(text.size()));
            m.store<uint32_t>(target_desc+4,target_name);
        };
        target("\\Device\\CdRom0");
        check(obj.create_symbolic_link(desc,target_desc)==0,"guest disc symbolic link resolves verified mount");
        path("disc:/first.bin");
        check(call(0xe7,{attrs,base+512})==0&&m.load<uint64_t>(base+552)==3,"symbolic link lookup uses actual mounted file");
        path("disc:/../disc.iso");
        check(call(0xdf,{base+12,0x80000000,attrs,ios,0})==0xc000000d,"alias cannot bypass guest path traversal");
        path("evil:");target("\\Device\\Harddisk0");
        check(obj.create_symbolic_link(desc,target_desc)!=0,"unsupported absolute device cannot escape mount");
        path("\\??\\disc:");check(obj.delete_symbolic_link(desc)==0,"delete guest alias");
        path("disc:/first.bin");
        check(call(0xdf,{base+12,0x80000000,attrs,ios,0})==0xc0000034,"deleted alias no longer exposed");
        path("GAME:\\FIRST.BIN");
        check(call(0xdf,{base,0x80000000,attrs,ios,0x20})==0&&m.load<uint32_t>(ios+4)==1,"NtOpenFile case-insensitive registered path");
        auto h=m.load<uint32_t>(base);
        check(call(0xf0,{h,0,0,0,ios,base+4095,2,0})==0&&m.read_string(base+4095,2)=="ab"&&m.load<uint32_t>(ios+4)==2,"NtReadFile cross-page synchronous read");
        check(call(0xda,{h,base+4,0})==0,"duplicate file handle");
        auto d=m.load<uint32_t>(base+4);
        check(call(0xf0,{d,0,0,0,ios,base+200,8,0})==0&&m.read_string(base+200,1)=="c"&&m.load<uint32_t>(ios+4)==1,"duplicate file shares cursor and partial EOF");
        check(call(0xf0,{h,0,0,0,ios,base+200,1,0})==0xc0000011,"file EOF status");
        check(call(0xe8,{h,ios,base+208,24,5})==0&&m.load<uint64_t>(base+216)==3,"file standard info length");
        m.store<uint64_t>(base+208,0);
        check(call(0xf7,{h,ios,base+208,8,14})==0&&call(0xf0,{h,0,0,0,ios,base+200,3,0})==0&&m.read_string(base+200,3)=="abc","file position seek");
        path("game:/data/other.bin");
        check(call(0xe7,{attrs,base+512})==0&&m.load<uint64_t>(base+552)==3,"NtQueryFullAttributesFile actual file size");
        check(call(0xd2,{base+8,0x80000000,attrs,ios,0,0,0,1,0x20})==0,"NtCreateFile nine argument open path");
        check(call(0xd2,{base+12,0x40000000,attrs,ios,0,0,0,1,0x20})==0xc0000022,"deny write requested access");
        path("game:/../disc.iso");
        check(call(0xdf,{base+12,0x80000000,attrs,ios,0})==0xc000000d,"guest traversal rejected");
        path("game:/unregistered.bin");
        check(call(0xdf,{base+12,0x80000000,attrs,ios,0})==0xc0000034,"unregistered path not exposed");
        path("game:/");
        check(call(0xdf,{base+12,0x80000000,attrs,ios,1})==0,"open catalog root directory");
        auto dir=m.load<uint32_t>(base+12);
        check(call(0xe4,{dir,0,0,0,ios,base+1024,128,0,1})==0&&m.read_string(base+1088,4)=="data"&&m.load<uint32_t>(base+1080)==0x11,"directory emits child folder");
        path("*.bin");
        check(call(0xe4,{dir,0,0,0,ios,base+1024,128,desc,1})==0&&m.read_string(base+1088,9)=="first.bin"&&m.load<uint64_t>(base+1064)==3,"directory wildcard returns matching file");
        check(call(0xe4,{dir,0,0,0,ios,base+1024,128,0,0})==0&&m.read_string(base+1088,11)=="scatter.bin"&&m.load<uint64_t>(base+1064)==5000,"directory cursor continues filter");
        check(call(0xe4,{dir,0,0,0,ios,base+1024,128,0,0})==0x80000006,"directory exhaustion status");
        check(call(0xef,{dir,ios,base+1024,24,3})==0&&m.load<uint64_t>(base+1024)==4&&m.load<uint64_t>(base+1032)==0&&m.load<uint32_t>(base+1044)==512,"read-only volume capacity from catalog");
        path("game:/scatter.bin");
        check(call(0xdf,{base+16,0x80000000,attrs,ios,0x40})==0,"open scatter source");
        auto scatter=m.load<uint32_t>(base+16);
        m.store<uint32_t>(base+700,0x50000);m.store<uint32_t>(base+704,0x30000);
        check(call(0xf1,{scatter,0,0,0,ios,base+700,6000,0})==0&&m.load<uint32_t>(ios+4)==5000&&
              !std::memcmp(m.raw_read(0x50000,4096),bytes.data(),4096)&&
              !std::memcmp(m.raw_read(0x30000,904),bytes.data()+4096,904),"scatter read noncontiguous guest pages and partial EOF");
        m.store<uint64_t>(base+720,0);m.store<uint32_t>(base+704,0x30001);
        check(call(0xf1,{scatter,0,0,0,ios,base+700,5000,base+720})==0xc000000d,"scatter rejects unaligned segment before I/O");
        const auto savedir=tmp.dir/"save";obj.mount_save("save:",savedir.string());
        path("save:/profile.bin");
        check(call(0xd2,{base+20,0xc0000000,attrs,ios,0,0,0,2,0x40})==0&&m.load<uint32_t>(ios+4)==2,"create separate writable save");
        auto save=m.load<uint32_t>(base+20);
        m.write(base+800,"hello",5);
        check(call(0xff,{save,0,0,0,ios,base+800,5,0})==0&&m.load<uint32_t>(ios+4)==5,"write save through guest handle");
        check(call(0xdb,{save,ios})==0,"flush actual save file");
        m.store<uint64_t>(base+720,0);
        check(call(0xf0,{save,0,0,0,ios,base+810,5,base+720})==0&&m.read_string(base+810,5)=="hello","read persisted save payload");
        m.store<uint32_t>(base+704,0x30000);
        check(call(0x100,{save,0,0,0,ios,base+700,5000,base+720})==0&&m.load<uint32_t>(ios+4)==5000,"write gather across disjoint guest pages");
        check(call(0xe8,{save,ios,base+1024,24,5})==0&&m.load<uint64_t>(base+1032)==5000,"save reports real length");
        m.store<uint64_t>(base+720,SaveFile::max_bytes);
        check(call(0xff,{save,0,0,0,ios,base+800,1,base+720})==0xc000007f,"save rejects oversized write");
        call(0xcf,{save});
        check(call(0xdf,{base+20,0x80000000,attrs,ios,0x40})==0,"open existing save read-only");
        save=m.load<uint32_t>(base+20);
        check(call(0xff,{save,0,0,0,ios,base+800,1,0})==0xc0000022,"read-only save handle denies write");
        check(call(0xff,{h,0,0,0,ios,base+800,1,0})==0xc0000022,"disc media denies write");
        call(0xcf,{save});
        path("save:/../first.bin");
        check(call(0xd2,{base+20,0x40000000,attrs,ios,0,0,0,5,0x40})==0xc000000d,"save traversal rejected");
        path("save:/nested/file.bin");
        check(call(0xd2,{base+20,0x40000000,attrs,ios,0,0,0,5,0x40})==0xc000000d,"save nested path rejected");
        std::filesystem::create_symlink(dest/"first.bin",savedir/"link.bin");
        path("save:/link.bin");
        check(call(0xd2,{base+20,0x40000000,attrs,ios,0,0,0,5,0x40})==0xc0000022&&ReadOnlyDisc((dest/"first.bin").string()).size()==3,"save rejects symlink without modifying original");
        call(0xcf,{dir});call(0xcf,{scatter});
        call(0xcf,{h});call(0xcf,{d});call(0xcf,{m.load<uint32_t>(base+8)});
    }
    // An independent persistent local save-package fixture (no title data).
    {
        GuestMemory m(512*1024);constexpr uint32_t base=0x83000000,rec=base+0x100,output=base+0x800;
        constexpr uint32_t root=base+0x20,dispo=base+0x40,license=dispo+4,desc=base+0x50,
            attrs=base+0x60,name=base+0x70,ios=base+0xd0,handle=base+0xe0;
        m.commit(base,8192);KernelAbi k(m);XexLayout l{};l.stack_size=8192;l.tls_slots=64;k.bootstrap(l);
        auto dir=tmp.dir/"content-packages";k.content().mount(dir.string());
        k.platform().offline_profile(0x1122334455667788ull,"Fixture");
        auto xam=[&](uint16_t id,KernelArgs a){KernelObjects::Result r;if(!k.invoke_xam(id,a,r))throw std::runtime_error("missing XAM import");return r.value;};
        auto call=[&](uint16_t id,KernelArgs a){KernelAbi::Result r;if(!k.invoke(id,a,r))throw std::runtime_error("missing kernel import");return r.value;};
        auto record=[&](const std::string& n){
            std::array<uint8_t,KernelContent::record_size> raw{};m.write(rec,raw.data(),raw.size());
            m.store<uint32_t>(rec,1);m.store<uint32_t>(rec+4,1);m.store<uint16_t>(rec+8,'L');
            m.write(rec+0x108,n.data(),n.size());
        };
        auto path=[&](const std::string& n){
            m.write(name,n.data(),n.size());m.store<uint16_t>(desc,uint16_t(n.size()));
            m.store<uint16_t>(desc+2,uint16_t(n.size()));m.store<uint32_t>(desc+4,name);
            m.store<uint32_t>(attrs,0);m.store<uint32_t>(attrs+4,desc);
        };
        auto create=[&](uint32_t flags){return xam(0x259,{0,root,rec,flags,dispo,license,0,0,0});};
        m.write(root,"slot",5);record("Save_A");
        check(xam(0x25e,{1,output})==0&&m.load<uint32_t>(output)==1&&m.load<uint32_t>(output+4)==1&&
              m.load<uint64_t>(output+8)>0&&m.load<uint64_t>(output+16)<=m.load<uint64_t>(output+8),"content reports real local device capacity");
        check(xam(0x265,{2,0})==1167,"unmounted device not connected");
        check(create(1)==0&&m.load<uint32_t>(dispo)==1&&m.load<uint32_t>(license)==0,"create local package and mount");
        path("slot:/progress.bin");
        check(call(0xd2,{handle,0xc0000000,attrs,ios,0,0,0,3,0x40})==0,"create file within mounted package");
        auto h=m.load<uint32_t>(handle);m.write(output,"progress",8);
        check(call(0xff,{h,0,0,0,ios,output,8,0})==0&&m.load<uint32_t>(ios+4)==8&&call(0xdb,{h,ios})==0,"flush real package data");
        check(xam(0x25a,{root,0})==170,"cannot unmount with open file");
        call(0xcf,{h});
        check(xam(0x25a,{root,0})==0&&call(0xdf,{handle,0x80000000,attrs,ios,0x40})!=0,"closing package removes guest mount");
        check(create(1)==183&&create(2)==50,"reject duplicate create and destructive overwrite");
        check(create(3)==0&&m.load<uint32_t>(dispo)==2,"reopen existing package");
        check(call(0xdf,{handle,0x80000000,attrs,ios,0x40})==0&&
              call(0xf0,{m.load<uint32_t>(handle),0,0,0,ios,output,8,0})==0&&m.read_string(output,8)=="progress","package data persists across close and reopen");
        call(0xcf,{m.load<uint32_t>(handle)});xam(0x25a,{root,0});
        check(xam(0x262,{0,rec,dispo,output,0})==0&&m.load<uint32_t>(dispo)==1&&m.load<uint64_t>(output)==0x1122334455667788ull,"creator identity from actual local package");
        KernelContent restarted(m,k.objects(),k.platform());restarted.mount(dir.string());
        check(restarted.invoke(0x262,{0,rec,dispo,output,0},0).status==0&&m.load<uint32_t>(dispo)==1,"new content catalog reloads existing header");
        record("Save_B");check(create(4)==0&&xam(0x25a,{root,0})==0,"open-always creates new package");
        check(xam(0x25c,{0,1,1,0,1,dispo,handle})==0&&m.load<uint32_t>(dispo)==KernelContent::record_size,"enumerator reports record capacity");
        auto e=m.load<uint32_t>(handle);
        check(xam(0x250,{e,0,output,20,license,0})==122&&m.load<uint32_t>(license)==0,"short enumeration buffer does not consume record");
        check(xam(0x250,{e,0,output,KernelContent::record_size,license,0})==0&&m.load<uint32_t>(license)==1&&
              m.read_string(output+0x108,6)=="save_a","enumeration returns first canonical record");
        call(0xda,{e,handle+4,0});auto e2=m.load<uint32_t>(handle+4);
        check(xam(0x250,{e2,0,output,KernelContent::record_size,license,0})==0&&m.read_string(output+0x108,6)=="save_b"&&
              xam(0x250,{e,0,output,KernelContent::record_size,license,0})==18,"duplicated enumerator shares snapshot cursor");
        call(0xcf,{e2});call(0xcf,{e});
        k.platform().offline_profile(0x88,"Other");
        check(xam(0x262,{0,rec,dispo,output,0})==3&&m.load<uint32_t>(dispo)==0,"profile isolation prevents opening another profile");
        check(xam(0x25c,{0,1,1,0,1,dispo,handle})==0&&xam(0x250,{m.load<uint32_t>(handle),0,output,KernelContent::record_size,license,0})==18,"empty profile enumeration");
        call(0xcf,{m.load<uint32_t>(handle)});
        record("../bad");check(create(4)==87,"reject unsafe package filename");
        record("Save_C");m.write(root,"../bad",7);check(create(4)==87,"reject unsafe mount name");
        m.write(root,"slot",5);
        KernelObjects::Result wide;
        check(k.invoke_xam(0x259,{0,root,rec,4,dispo,license,0,0,0},wide,{},UINT64_MAX)&&wide.value==112,"reject 64-bit allocation hint exceeding available storage");
        fs::create_symlink(dir/"1122334455667788-save_a.files",dir/"0000000000000088-save_c.files");
        check(create(4)!=0,"reject preexisting symlink package folder");
    }
    // A real resource-to-frame pipeline, independent of any game data.
    {
        using namespace render;
        GuestMemory m(128*1024);
        constexpr uint32_t base=0x10000,verts=base,inds=base+0x1000,tex=base+0x2000;
        m.commit(base,0x4000);
        auto write_float=[&](uint32_t p,float f){uint32_t bits;std::memcpy(&bits,&f,4);m.store<uint32_t>(p,bits);};
        const float coords[4][5]={{-1,1,.5f,0,0},{1,1,.5f,1,0},{-1,-1,.5f,0,1},{1,-1,.5f,1,1}};
        // Nonzero binding offset + ARGB bytes, independent BE field decoding.
        for(unsigned i=0;i<4;++i){
            auto p=verts+16+i*28;
            for(unsigned j=0;j<3;++j)write_float(p+j*4,coords[i][j]);
            m.store<uint32_t>(p+12,0x80112233);
            write_float(p+16,coords[i][3]);write_float(p+20,coords[i][4]);
        }
        for(unsigned i=0;i<4;++i)m.store<uint32_t>(inds+4*i,65536+i);
        // 3x2 NPOT BGRA texture, padding at end of first source row.
        std::array<uint8_t,32> raw{};
        for(unsigned y=0;y<2;++y)for(unsigned x=0;x<3;++x){
            auto off=y*16+x*4;raw[off]=uint8_t(10+x);raw[off+1]=uint8_t(20+y);raw[off+2]=200;raw[off+3]=255;
        }
        m.write(tex,raw.data(),raw.size());
        auto image=decode_texture(m,tex,3,2,TextureFormat::bgra8,16);
        check(image.rgba[0]==0xff0a14c8&&image.rgba[5]==0xff0c15c8&&texture_pitch(3)==8&&texture_storage(image)==64,"pitched BGRA and GXM padded NPOT layout");
        m.store<uint16_t>(tex,0xf800);m.store<uint16_t>(tex+2,0x07e0);
        auto rgb=decode_texture(m,tex,2,1,TextureFormat::rgb565_be);
        check(rgb.rgba[0]==0xff0000ff&&rgb.rgba[1]==0xff00ff00,"big endian RGB565 expansion");
        uint8_t bc1[]={0x00,0xf8,0xe0,0x07,0xe4,0,0,0};m.write(tex,bc1,sizeof(bc1));
        auto b1=decode_texture(m,tex,3,2,TextureFormat::bc1);
        check(b1.rgba.size()==6&&b1.rgba[0]==0xff0000ff&&b1.rgba[1]==0xff00ff00&&b1.rgba[2]==0xff0055aa,"BC1 color endpoints, interpolation, partial block");
        uint8_t transparent[]={0,0,0xff,0xff,0xff,0xff,0xff,0xff};m.write(tex,transparent,8);
        check(decode_texture(m,tex,4,4,TextureFormat::bc1).rgba[15]==0,"BC1 transparent mode");
        uint8_t bc2[]={0x50,0xff,0,0,0,0,0,0,0,0xf8,0xe0,7,0,0,0,0};m.write(tex,bc2,16);
        auto b2=decode_texture(m,tex,4,4,TextureFormat::bc2);
        check(b2.rgba[0]==0x000000ff&&b2.rgba[1]==0x550000ff&&b2.rgba[2]==0xff0000ff,"BC2 explicit alpha nibble");
        uint8_t bc3[]={10,20,0x3e,0,0,0,0,0,0,0xf8,0xe0,7,0,0,0,0};m.write(tex,bc3,16);
        auto b3=decode_texture(m,tex,4,4,TextureFormat::bc3);
        check(b3.rgba[0]==0x000000ff&&b3.rgba[1]==0xff0000ff&&b3.rgba[2]==0x0a0000ff,"BC3 alpha endpoints and selector unpack");
        rejects([&]{decode_texture(m,tex,3,2,TextureFormat::rgba8,4);},"reject texture source pitch");
        rejects([&]{decode_texture(m,base+0x3fff,8,1,TextureFormat::rgba8);},"reject texture source crossing unmapped page");
        m.write(tex,raw.data(),raw.size());
        GraphicsDevice device(m,1024);
        auto vb=device.create_buffer(BufferKind::vertex,128),ib=device.create_buffer(BufferKind::index,16);
        device.upload_buffer(vb,0,verts,128);device.upload_buffer(ib,0,inds,16);
        auto a=device.create_texture(3,2,TextureFormat::bgra8,tex,16);
        check(device.resource_bytes()==168&&device.resource_count()==3,"GPU resource allocation accounting");
        rejects([&]{device.create_buffer(BufferKind::vertex,1024);},"GPU resource budget");
        rejects([&]{device.upload_buffer(vb,120,verts,16);},"reject buffer update outside extent");
        rejects([&]{device.upload_buffer(vb,0,base+0x3fff,16);},"failed buffer upload leaves original allocation intact");
        IndexedDraw draw;draw.vertex_buffer=vb;draw.index_buffer=ib;draw.texture=a;
        draw.vertex_offset=16;draw.count=4;draw.base_vertex=-65536;
        draw.layout={28,0,12,16,ColorFormat::argb_bytes};
        draw.index_format=IndexFormat::u32_be;draw.primitive=Primitive::triangle_strip;
        rejects([&]{device.draw_indexed(draw);},"reject draw outside frame");
        device.begin(0xff010203);
        auto invalid=draw;invalid.base_vertex=0;
        rejects([&]{device.draw_indexed(invalid);},"reject out-of-range rebased indices");
        invalid=draw;invalid.layout.stride=8;
        rejects([&]{device.draw_indexed(invalid);},"reject malformed vertex declaration");
        draw.state.transform=identity;draw.state.transform[0]=.5f;draw.state.transform[12]=-.5f;
        device.draw_indexed(draw);
        auto newraw=raw;for(unsigned y=0;y<2;++y)for(unsigned x=0;x<3;++x){newraw[y*16+x*4]=240;newraw[y*16+x*4+2]=0;}
        m.write(tex,newraw.data(),newraw.size());device.upload_texture(a,TextureFormat::bgra8,tex,16);
        draw.state.transform[12]=.5f;device.draw_indexed(draw);
        device.release(a);device.release(vb);device.release(ib);
        auto f=device.finish();
        check(device.resource_count()==0&&device.resource_bytes()==0&&f.vertices.size()==8&&f.indices.size()==18&&f.draws.size()==3,
              "reused geometry and resource release after enqueue");
        check(f.vertices[4].rgba==0x80332211&&f.indices[6]==4&&f.indices[7]==5&&f.indices[8]==6&&f.indices[9]==6&&f.indices[10]==5&&f.indices[11]==7,
              "BE ARGB vertex, U32 index rebase and strip winding");
        check(f.textures.size()==2&&f.textures[0]->rgba[0]==0xff0a14c8&&f.textures[1]->rgba[0]==0xfff01400&&
              f.draws[1].texture_slot==1&&f.draws[2].texture_slot==2,"texture replacement retains immutable draw snapshots");
        {
            Texture input{3,2,{0xff00ff00,0xff0000ff,0xffff0000,0xff112233,0xff445566,0xff778899}};
            std::vector<uint32_t> out(13*7,0xdeadbeef);
            scanout_point(input,out.data(),11,7,13);
            auto ref=reference_draw(texture_frame(input),11,7);
            for(unsigned y=0;y<7;++y){
                for(unsigned x=0;x<11;++x){
                    auto want=input.rgba[((2*y+1)*2/14)*3+(2*x+1)*3/22];
                    check(out[y*13+x]==want,"point scanout pixel-center mapping");
                    // Reference triangle interpolation may differ at an exact
                    // texel boundary by a float ulp; other centers agree.
                    if(((2*x+1)*3)%22&&((2*y+1)*2)%14)
                        check(out[y*13+x]==ref[y*11+x],"point scanout vs reference");
                }
                check(out[y*13+11]==0xdeadbeef&&out[y*13+12]==0xdeadbeef,"scanout pitch padding");
            }
        }
        {
            std::vector<uint32_t> source(8*5),out(13*9,0xdeadbeef),expected(13*9,0xdeadbeef);
            for(unsigned n=0;n<source.size();++n)source[n]=0x12345678u+n*0x09020301u;
            for(unsigned sw:{0x688u,0x60au,0xa88u,0xa0au,0x104u})
                for(unsigned w:{5u,11u})for(unsigned h:{3u,9u}){
                    std::fill(out.begin(),out.end(),0xdeadbeef);std::fill(expected.begin(),expected.end(),0xdeadbeef);
                    scanout_point_swizzled(source.data(),5,5,8,out.data(),w,h,13,uint16_t(sw));
                    for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x)
                        expected[y*13+x]=swizzle_rgba8(source[((2*y+1)*5/(2*h))*8+(2*x+1)*5/(2*w)],uint16_t(sw));
                    check(out==expected,"M59 fused scanout swizzle and padded layout");
                }
        }
        auto pixels=reference_draw(f,64,32);
        check((pixels[16*64+12]&255)==200&&(pixels[16*64+50]>>16&255)==240,"actual independent texture draws after resource destruction");
        rejects([&]{device.release(a);},"reject stale texture handle");
        device.begin();device.discard();rejects([&]{device.finish();},"discard clears frame state");
        // Independent homogeneous clipping, depth, filter, and culling checks.
        Frame p; p.vertices={{-2,.8f,.3f,0xff00ff00,0,0},{.8f,.8f,.3f,0xff00ff00,0,0},{.8f,-.8f,.3f,0xff00ff00,0,0}};
        p.indices={0,1,2};p.draws={{0,3,Material::color,Blend::opaque,true}};
        auto clipped=reference_draw(p,40,40);
        check(std::count(clipped.begin(),clipped.end(),0xff00ff00)>100,"homogeneous clipping retains visible part");
        p.draws[0].cull=Cull::clockwise;
        auto culled=reference_draw(p,40,40);
        check(std::count(culled.begin(),culled.end(),0xff00ff00)==0,"clockwise culling");
        p.draws[0].cull=Cull::none;p.draws[0].depth=Depth::never;
        check(reference_draw(p,40,40)==culled,"depth NEVER rejects fragments");
        p.draws[0].depth=Depth::always;p.draws[0].transform[15]=-1;
        check(reference_draw(p,40,40)==culled,"negative homogeneous W is clipped");
        GraphicsFixture fixture;
        auto scene=fixture.frame(.8f),next=fixture.frame(1.2f);
        check(scene.vertices.size()==8&&scene.draws.size()==3&&scene.textures.size()==2&&scene.textures[0]==next.textures[0]&&scene.textures[1]==next.textures[1],
              "resource fixture retains cache identity across frames");
        auto preview=reference_draw(scene);
        check(preview.size()==960*544&&preview[270*960+250]!=preview[270*960+700],"544p resource-backed reference frame");
        check(reference_draw(next)!=preview,"real matrix motion changes frame");
        if(argc==2){
            std::ofstream ppm(std::string(argv[1])+".graphics-device.ppm",std::ios::binary);
            ppm<<"P6\n960 544\n255\n";
            for(auto c:preview){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
            check(bool(ppm),"resource-backed reference image saved");
        }
    }
    // Actual PM4 command pipeline, using independently authored shaders and data.
    {
        using namespace render;
        Pm4Fixture fixture;
        auto frame=fixture.frame(.5f);
        check(frame.draws.size()==3&&frame.vertices.size()==12&&frame.indices.size()==18&&frame.textures.size()==1,
              "PM4 shader and fetch packets lower DMA and auto-index draws");
        check(frame.draws[1].transform[12]==-.43f&&frame.draws[2].transform[12]==.43f&&
              frame.draws[1].transform[3]!=0&&frame.draws[1].material==Material::texture,"DP4 shader matrix recovered from ALU constants");
        check(!frame.draws[1].tinted&&frame.draws[2].tinted&&frame.draws[2].tint==std::array<float,4>{1,.5f,.25f,1},
              "fragment MUL temporary specializes to native tint using PS c3");
        check(frame.vertices[5].u==2.f&&frame.vertices[6].v==2.f,"half-float UV fetch exact values");
        check(frame.textures[0]->rgba[0]==0xffe7d5a0&&frame.textures[0]->rgba[6*64+6]==0xff28685d&&
              frame.textures[0]->rgba[6*64+10]==0xffe58430,"tiled texture exact asymmetric color and orientation");
        rejects([&]{(void)fixture.frame(1.f);},"draw bridge requires retirement before next frame");
        fixture.retire();
        auto next=fixture.frame(1.2f);fixture.retire();
        check(frame.textures[0]==next.textures[0]&&fixture.shader_translations()==2&&fixture.texture_decodes()==1,
              "native specialization and texture snapshots cached across frames");
        auto pixels=reference_draw(frame);
        check(pixels.size()==960*544&&std::count(pixels.begin(),pixels.end(),0xffe7d5a0)>10000&&
              reference_draw(next)!=pixels,"PM4 command-driven 544p texture reference and matrix motion");
        check(std::count(pixels.begin(),pixels.end(),0xff3a6ba0)>1000,"tinted sample RGB channels verified");
        auto start=std::chrono::steady_clock::now();
        constexpr unsigned iterations=500;
        size_t count=0;
        for(unsigned i=0;i<iterations;++i){auto f=fixture.frame(float(i)*.01f);count+=f.draws.size();fixture.retire();}
        auto us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
        std::cout<<"BENCH PM4 "<<iterations<<" frames ("<<count<<" draw calls including clear): "<<us
                 <<" us, host command/fetch preparation only; excludes GPU/display/rasterization\n";
        check(count==iterations*3&&fixture.texture_decodes()==1&&fixture.shader_translations()==2,
              "warm PM4 command stream remains coherent through ring wraps");
        if(argc==2){
            std::ofstream ppm(std::string(argv[1])+".pm4-reference.ppm",std::ios::binary);
            ppm<<"P6\n960 544\n255\n";
            for(auto c:pixels){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
            check(bool(ppm),"PM4 reference image saved");
        }
        Pm4Fixture extended;
        auto math=extended.frame(.5f,true);extended.retire();
        check(math.draws[1].transform==frame.draws[1].transform&&math.draws[2].transform==frame.draws[2].transform,
              "cyclic DP4 swizzles preserve homogeneous matrix coefficients");
        check(math.vertices[4].u==.25f&&math.vertices[4].v==.125f&&
              math.vertices[5].u==.25f&&math.vertices[5].v==.625f&&
              math.vertices[6].u==1.25f&&math.vertices[6].v==.125f,
              "live MAD UV graph uses source swizzle and two runtime constants");
        check(math.draws[2].tint==std::array<float,4>{.5f,.25f,1,1},
              "fragment constant swizzle maps to native tint");
        if(argc==2){
            auto image=reference_draw(math);
            std::ofstream ppm(std::string(argv[1])+".m17-shader.ppm",std::ios::binary);
            ppm<<"P6\n960 544\n255\n";
            for(auto c:image){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
            check(bool(ppm),"M17 shader arithmetic reference saved");
        }
        // Public tiled address mapping: known offsets and bijection independent
        // of fixture packing. Covers pipe, bank, and macro boundaries.
        check(xenos_tiled_offset(0,0,64,4)==0&&xenos_tiled_offset(1,0,64,4)==4&&
              xenos_tiled_offset(0,1,64,4)==16&&xenos_tiled_offset(8,0,64,4)==64&&
              xenos_tiled_offset(0,16,64,4)==2048&&xenos_tiled_offset(32,0,64,4)==4096,
              "known tiled 2D pipe/bank/macro addresses");
        std::vector<bool> seen(4096);
        bool valid=true;
        for(unsigned y=0;y<64;++y)for(unsigned x=0;x<64;++x){auto at=xenos_tiled_offset(x,y,64,4)/4;
            if(at>=seen.size()||seen[at])valid=false;
            else seen[at]=true;}
        check(valid&&std::all_of(seen.begin(),seen.end(),[](bool v){return v;}),"64x64 tiled address bijection");
        // Independent per-pixel address oracle vs macro-tile block pack.
        Texture resolve_image{100,79,std::vector<uint32_t>(100*79)};
        for(size_t i=0;i<resolve_image.rgba.size();++i)resolve_image.rgba[i]=uint32_t(i*2654435761u+0x12345678u);
        Scissor resolve_rect{12,7,96,77};bool pack_exact=true;
        for(unsigned endian=0;endian<4;++endian)for(bool swap:{false,true}){
            std::vector<uint8_t> want(128*96*4,0xa5),got=want;
            for(unsigned y=resolve_rect.top;y<resolve_rect.bottom;++y)for(unsigned x=resolve_rect.left;x<resolve_rect.right;++x){
                auto p=resolve_image.rgba[y*100+x];
                auto offset=xenos_tiled_offset(x,y,128,4);
                if(swap)p=(p&0xff00ff00u)|((p&255)<<16)|((p>>16)&255);
                constexpr unsigned lanes[]={0,1,3,2};
                for(unsigned c=0;c<4;++c)want[offset+(c^lanes[endian])]=uint8_t(p>>(8*c));
            }
            pack_resolve_rgba8(got.data(),got.size(),resolve_image,128,resolve_rect,endian,swap);
            pack_exact&=want==got;
        }
        check(pack_exact,"M35 macro-tiled RGBA resolve preserves all byte orders, R/B swap and untouched padding");
        std::fill(resolve_image.rgba.begin(),resolve_image.rgba.end(),0x12a4cd7bu);
        bool solid_pack=true;
        for(unsigned endian=0;endian<4;++endian)for(bool swap:{false,true}){
            std::vector<uint8_t> want(128*96*4,0xa5),got=want;
            for(unsigned y=resolve_rect.top;y<resolve_rect.bottom;++y)for(unsigned x=resolve_rect.left;x<resolve_rect.right;++x){
                uint32_t p=0x12a4cd7bu;auto offset=xenos_tiled_offset(x,y,128,4);
                if(swap)p=(p&0xff00ff00u)|((p&255)<<16)|((p>>16)&255);
                constexpr unsigned lanes[]={0,1,3,2};
                for(unsigned c=0;c<4;++c)want[offset+(c^lanes[endian])]=uint8_t(p>>(8*c));
            }
            pack_resolve_rgba8(got.data(),got.size(),resolve_image,128,resolve_rect,endian,swap);
            solid_pack&=want==got;
        }
        check(solid_pack,"M48 bulk uniform resolve exactly preserves edge tiles, padding, swap and every endian");
        Texture large_resolve{640,480,std::vector<uint32_t>(640*480)};
        for(size_t i=0;i<large_resolve.rgba.size();++i)large_resolve.rgba[i]=uint32_t(i*2654435761u);
        std::vector<uint8_t> packed(640*480*4),oracle(packed.size());
        auto tick=std::chrono::steady_clock::now();
        for(unsigned y=0;y<480;++y)for(unsigned x=0;x<640;x+=4){
            uint32_t off=xenos_tiled_offset(x,y,640,4),block[4];
            for(unsigned k=0;k<4;++k)block[k]=__builtin_bswap32(large_resolve.rgba[y*640+x+k]);
            for(unsigned k=0;k<4;++k)for(unsigned c=0;c<4;++c)oracle[off+k*4+c]=uint8_t(block[k]>>(8*c));
        }
        auto old_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-tick).count();
        tick=std::chrono::steady_clock::now();pack_resolve_rgba8(packed.data(),packed.size(),large_resolve,640,{0,0,640,480},2,false);
        auto pack_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-tick).count();
        check(oracle==packed,"M35 640x480 full resolve matches old word packing");
        std::printf("BENCH 640x480 tiled writeback old=%lld us macro=%lld us\n",(long long)old_us,(long long)pack_us);

        VertexFetch raw{0,16,0};
        std::array<uint8_t,16> data{0,0x3c,0,0xc0,1,0,0,0x80,0xff,0xff,0,0x80,0xff,3,0,0xc0};
        auto h=read_vertex_fetch_bytes(data.data(),raw,0,8,0,32,0x688);
        check(h[0]==1&&h[1]==-2&&h[2]==std::ldexp(1.f,-24)&&h[3]==0&&std::signbit(h[3]),"half4 including subnormal and negative zero");
        auto n=read_vertex_fetch_bytes(data.data(),raw,0,4,8,25,0x688);
        check(n[0]==1&&n[1]==32768.f/65535.f,"UNORM16x2 exact normalization");
        auto q=read_vertex_fetch_bytes(data.data(),raw,0,4,12,7,0x688);
        check(q[0]==1&&q[1]==0&&q[2]==0&&q[3]==1,"packed 10/10/10/2 lane decoding");
        // All numerical conversions occur before the Xenos output swizzle.
        auto signed8=read_vertex_fetch_bytes(data.data(),raw,0,4,8,6,0x688,1);
        check(signed8[0]==-1.f/127&&signed8[1]==-1.f/127&&signed8[2]==0&&signed8[3]==-1,
              "SNORM8 negative extrema clamp to -1");
        auto alternate=read_vertex_fetch_bytes(data.data(),raw,0,4,8,6,0x688,5);
        check(alternate[0]==-.5f/127.5f&&alternate[2]==.5f/127.5f&&alternate[3]==-1,
              "alternate signed fraction has no zero representation");
        auto signed16=read_vertex_fetch_bytes(data.data(),raw,0,4,8,25,0x688,3,-1);
        check(signed16[0]==-.5f&&signed16[1]==-16384&&signed16[2]==0&&signed16[3]==0,
              "signed integer 16-bit fetch and exponent bias, missing lanes are zero");
        auto u32=read_vertex_fetch_bytes(data.data(),raw,0,4,8,33,0xa88,2);
        check(u32[0]==float(0x8000ffffu)&&u32[1]==0&&u32[3]==1,
              "UINT32 and literal-one output swizzle");
        auto p16=read_vertex_fetch_bytes(data.data(),raw,0,4,12,16,0x688,2);
        auto p17=read_vertex_fetch_bytes(data.data(),raw,0,4,12,17,0x688,2);
        check(p16[0]==1023&&p16[1]==0&&p16[2]==768&&p17[0]==1023&&p17[1]==0&&p17[2]==1536,
              "both packed 11/11/10 and 10/11/11 layouts");
        data[0]=0;data[1]=0x7c;
        rejects([&]{(void)read_vertex_fetch_bytes(data.data(),raw,0,4,0,31,0x688);},"nonfinite half is rejected");
        Draw bad=frame.draws[2];bad.tint[1]=-1;
        rejects([&]{validate_draw(bad);},"out-of-range native tint refused");
        bad=frame.draws[2];bad.material=Material::color;
        rejects([&]{validate_draw(bad);},"tint cannot attach to unrelated shader");
        auto invalid=std::make_shared<const std::vector<uint32_t>>(std::initializer_list<uint32_t>{0,0,0});
        check(!specialize_shader(invalid,invalid),"shader without EXEC_END is not rendered with substitute");
        auto noexport=std::make_shared<const std::vector<uint32_t>>(std::initializer_list<uint32_t>{
            0x00001001,0x00002000,0,0x000f803e,0,0});
        auto memexport=std::make_shared<const std::vector<uint32_t>>(std::initializer_list<uint32_t>{
            0x00001001,0x00002000,0,0x000f8021,0,0});
        check(shader_no_memory_export(noexport)&&!shader_no_memory_export(memexport)&&!shader_no_memory_export(invalid),
              "masked draw elimination requires proven memory-export-free shaders");
    }
    // Per-draw viewport and exact arbitrary scissors, with native
    // homogeneous geometry lowering compared to the independent raster.
    {
        using namespace render;
        auto f=clear_frame(0xffc7a432);
        f.draws[0].viewport=Viewport{20,32,-15,24,.5f,.25f};
        f.draws[0].scissor=Scissor{17,13,41,33};
        auto pixels=reference_draw(f,64,48);
        bool exact=true;
        for(unsigned y=0;y<48;++y)for(unsigned x=0;x<64;++x)
            exact&=pixels[y*64+x]==((x>=17&&x<41&&y>=13&&y<33)?0xffc7a432u:0xff000000u);
        check(exact,"viewport/scissor raster covers only exact half-open bounds");
        check(!fully_overwrites_target(f),"partial viewport/scissor cannot skip target restore");
        auto lowered=clip_scissors(f,64,48);
        check(!lowered.draws[0].scissor&&lowered.vertices.size()>f.vertices.size()&&
              reference_draw(lowered,64,48)==pixels,"homogeneous native scissor lowering matches independent raster");
        f.draws[0].scissor=Scissor{17,13,17,33};
        check(clip_scissors(f,64,48).draws.empty(),"empty scissor generates no native draws");
        f.draws[0].viewport->ys=10;
        rejects([&]{validate(f);},"unsupported viewport orientation refused");
        ReferenceTargetRenderer backend;
        EdramFixture fixture(backend);
        fixture.render(.5f,true);
        auto actual=backend.snapshot(EdramFixture::big_target);
        auto expected=texture_frame(fixture.resolved_texture());
        expected.draws[0].viewport=Viewport{200,342,-150,235,.5f,.25f};
        expected.draws[0].scissor=Scissor{167,113,477,352};
        check(actual.rgba==reference_draw(expected,960,544)&&fixture.bridge().target_count()==2,
              "PM4 window offset and non-tile scissor preserve target extent");
        if(argc==2){
            std::ofstream ppm(std::string(argv[1])+".scissor.ppm",std::ios::binary);
            ppm<<"P6\n"<<actual.width<<" "<<actual.height<<"\n255\n";
            for(auto c:actual.rgba){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
            check(bool(ppm),"viewport/scissor semantic reference saved");
        }
    }
    // Startup-like command contract: null copy, D3D9 reset scissor,
    // first-use EDRAM resolve/clear and independent color/depth operations.
    {
        using namespace render;
        auto mem=std::make_unique<GuestMemory>(512*1024);
        PhysicalArena physical(*mem);GpuRing ring(*mem,physical);
        struct AsyncFenceFixture : TargetRenderer {
            bool pending=true;unsigned waits=0;
            void submit(const TargetSpec&,const Frame&,bool) override{pending=true;}
            Texture snapshot(const TargetSpec&) override{return {};}
            bool gpu_idle()const noexcept override{return !pending;}
            void wait_gpu() override{if(pending){pending=false;++waits;}}
        } async;
        EdramBridge async_bridge(async);
        check(!async_bridge.complete()&&async_bridge.synchronize()&&async_bridge.complete()&&async.waits==1,
            "M35 guest fence drains queued native work even without pending PM4 draws");
        ReferenceTargetRenderer backend;EdramBridge bridge(backend);
        auto v=physical.allocate(0x10000,4,0,0xffffffff,4096),p=physical.physical_address(v);
        ring.initialize(p,9);ring.set_draw_sink(&bridge);uint32_t at=0;
        auto emit=[&](uint32_t word){mem->store<uint32_t>(v+4*(at++%1024),word);};
        auto packet=[&](uint32_t op,std::initializer_list<uint32_t> args){
            emit(0xc0000000u|((uint32_t(args.size())-1)<<16)|(op<<8));
            for(auto n:args)emit(n);
        };
        auto run=[&]{ring.submit(at%1024);auto r=ring.pump();
            if(r.state!=GpuRing::State::idle){std::cerr<<"M24 fixture rejected "<<ring.pending_packet()<<"\n";}
            return r.state==GpuRing::State::idle;};
        auto set=[&](uint32_t r,uint32_t val){if(!ring.write_register(r,val))throw std::runtime_error("fixture register");};
        auto fbits=[](float f){uint32_t b;std::memcpy(&b,&f,4);return b;};
        set(0x2208,6);set(0x2318,0x00300000);set(0x2319,0);
        emit(0xc0003601);emit(0x00030088);emit(0x00022080);emit(0);emit(0);emit(0x01e00280);
        check(run()&&bridge.submissions()==0&&bridge.target_count()==0&&bridge.presents()==0,
              "ordered predicated null resolve has no destination or fabricated rendering");
        constexpr TargetSpec spec{0,32,64,64,64};
        set(0x2000,64|(64u<<18));set(0x2001,0);set(0x2002,32);
        set(0x200e,0);set(0x200f,0x20002000);
        set(0x2080,0);set(0x2081,0);set(0x2082,64|(64u<<16));set(0x2205,0);set(0x2302,0);
        auto rectangle=[&](float x0,float y0,float x1,float y1){
            const float xy[]={x0-.5f,y0-.5f,x1-.5f,y0-.5f,x0-.5f,y1-.5f};
            for(unsigned i=0;i<6;++i)mem->store<uint32_t>(v+0x2000+i*4,fbits(xy[i]));
            set(0x4800,(p+0x2000)|3u);set(0x4801,6u<<2|2u);
        };
        rectangle(0,0,64,64);
        set(0x2318,0x00100360); // convert, clear both, sample selection ignored at 1x
        set(0x2319,p+0x4000);set(0x231a,64|(64u<<16));set(0x231b,6u<<7|2u);
        set(0x231d,0xffffff00);set(0x231e,0xff123456);set(0x231f,0xff123456);
        emit(0xc0003601);emit(0x00030088);
        check(run()&&bridge.resolves()==1&&bridge.target_count()==1&&bridge.submissions()==1&&
              backend.snapshot(spec).rgba[0]==0xff123456&&bridge.presents()==0,
              "first-use resolve clears real target under 8192 reset scissor and nonzero HiZ pitch");
        TextureFetch dst{};dst.physical=p+0x4000;dst.width=64;dst.height=64;dst.pitch=64;
        dst.endian=2;dst.tiled=true;dst.swizzle=0x688;
        auto copied=read_texture(ring,dst);
        check(std::all_of(copied.rgba.begin(),copied.rgba.end(),[](auto c){return c==0xff000000;}),
              "undefined initial EDRAM uses deterministic native opaque black before clear");
        // Clip a negative-origin rectangle and align to the 8px resolve
        // granularity. Other destination texels must remain unchanged.
        rectangle(-8,-8,25,25);set(0x2318,0);set(0x2081,9|(9u<<16));set(0x2082,25|(25u<<16));
        emit(0xc0003601);emit(0x00030088);check(run(),"signed clipped partial resolve under reset screen scissor");
        copied=read_texture(ring,dst);bool exact=true;
        for(unsigned y=0;y<64;++y)for(unsigned x=0;x<64;++x)
            exact&=copied.rgba[y*64+x]==((x>=8&&x<32&&y>=8&&y<32)?0xff123456:0xff000000);
        check(exact,"8-pixel expanded resolve writes only intended tiled region");
        // Synthetic straight-line VS: float3 fetch -> homogeneous position.
        const uint32_t vs[]={1u|(2u<<12)|(1u<<16),2u<<12,0,
            1u<<12|1u<<19,0xa88u|(57u<<16),3,
            62u|1u<<15|15u<<16|50u<<26,0,1u<<16|1u<<8|2u<<24|3u<<30};
        auto upload=[&](uint32_t stage,const uint32_t* code,size_t n){
            emit(0xc0002b00u|(uint32_t(n+1)<<16));emit(stage);emit(uint32_t(n));
            for(size_t i=0;i<n;++i)emit(code[i]);
        };
        upload(0,vs,sizeof(vs)/4);
        auto verts=[&](float z){
            const float xyz[]={-1,1,z,1,1,z,-1,-1,z};
            for(unsigned i=0;i<9;++i)mem->store<uint32_t>(v+0x2200+i*4,fbits(xyz[i]));
            set(0x4800,(p+0x2200)|3u);set(0x4801,9u<<2|2u);
        };
        verts(.25f);set(0x2081,0);set(0x2082,64|(64u<<16));
        set(0x210f,fbits(32));set(0x2110,fbits(32));set(0x2111,fbits(-32));
        set(0x2112,fbits(32));set(0x2113,fbits(1));set(0x2114,0);set(0x2206,0x3f);
        set(0x2208,5);set(0x2200,0x76);
        packet(0x36,{0x00030088});packet(0x26,{0});
        check(run()&&bridge.submissions()==2&&backend.snapshot(spec).rgba[17*64+41]==0xff123456,
              "depth-only rectangle expands and writes depth with no pixel shader or color output");
        const uint32_t ps[]={1u|(1u<<12),2u<<12,0,1u<<15|15u<<16|50u<<26,0,2u<<24};
        upload(1,ps,sizeof(ps)/4);set(0x2208,4);set(0x2200,0x12);set(0x2201,0x00010001);
        set(0x2202,7);set(0x2104,5);set(0x4400,fbits(1));set(0x4401,fbits(1));
        set(0x4402,fbits(1));set(0x4403,fbits(1));
        verts(.75f);packet(0x36,{0x00030088});packet(0x26,{0});
        check(run()&&backend.snapshot(spec).rgba[17*64+41]==0xff123456,"depth-only rectangle rejects later farther visible rectangle");
        verts(.1f);packet(0x36,{0x00030088});packet(0x26,{0});
        check(run()&&backend.snapshot(spec).rgba[17*64+41]==0xffff34ff&&backend.snapshot(spec).rgba[55*64+55]==0xffff34ff,
              "native rectangle fourth corner and independent R/B color mask");
        // A real GPU rejection includes the active register state rather
        // than only the packet's following words.
        set(0x2208,6);set(0x2318,0x00200000);packet(0x36,{0x00030088});ring.submit(at%1024);
        check(ring.pump().state==GpuRing::State::unsupported&&ring.pending_packet().find("GPU STATE")!=std::string::npos,
              "unsupported copy mode stops with useful current GPU register state");
        ReferenceSurface s;
        reference_submit(clear_frame(0x80402010),s,8,8,false);
        auto blended=clear_frame(0xff00ff80);blended.draws[0].blend_word=0x0b0a0b0a;blended.draws[0].color_mask=3;
        reference_submit(blended,s,8,8,true);
        check(s.color.rgba[0]==0x80409048&&!fully_overwrites_target(blended),
              "destination-alpha blend and channel mask preserve untouched blue/alpha");
        check(valid_blend_word(0x0b0a0b0a)&&!valid_blend_word(0x0001000c),
              "supported native factors vs separate unsupported constant-factor contract");
    }
    // M25: owner starter state, with independently authored shaders
    // and backing rather than copied title microcode or vertex data.
    {
        using namespace render;
        check(target_tiles({0,0x710,320,320,240,2})==240&&
              target_max_nonaliased_height(320,2,0,0x710)==240,
              "4x 320x240 EDRAM tile layout exactly fits before 0x710 depth ends");
        check(target_tiles({0,0x500,320,320,240,1})==120,"2x vertical sample tile extent");
        check(bounded_surface(1280,720)&&bounded_surface(1920,544)&&!bounded_surface(1920,1080)&&!bounded_surface(2049,1),
              "guest 720p intermediates bounded by 4 MiB decoded budget not a 1024 axis cap");
        validate_target({0,1024,1280,1280,720,0});
        rejects([]{validate_target({0,0x710,320,320,248,2});},"multisample tile overlap/wrap still rejected");
        auto mem=std::make_unique<GuestMemory>(1024*1024);
        PhysicalArena physical(*mem);GpuRing ring(*mem,physical);
        ReferenceTargetRenderer backend;EdramBridge bridge(backend);
        auto v=physical.allocate(0x80000,4,0,0xffffffff,4096),p=physical.physical_address(v);
        ring.initialize(p,9);ring.set_draw_sink(&bridge);uint32_t at=0;
        auto emit=[&](uint32_t word){mem->store<uint32_t>(v+4*(at++%1024),word);};
        auto packet=[&](uint32_t op,std::initializer_list<uint32_t> args){
            emit(0xc0000000u|((uint32_t(args.size())-1)<<16)|(op<<8));
            for(auto n:args)emit(n);
        };
        auto run=[&]{ring.submit(at%1024);auto r=ring.pump();
            if(r.state!=GpuRing::State::idle){std::cerr<<"M25 fixture rejected "<<ring.pending_packet()<<"\n";}
            return r.state==GpuRing::State::idle;};
        auto set=[&](uint32_t r,uint32_t val){if(!ring.write_register(r,val))throw std::runtime_error("fixture register");};
        auto bits=[](float f){uint32_t b;std::memcpy(&b,&f,4);return b;};
        // 27 dwords. Full pos fetch, mini color fetch with inherited
        // slot/stride, arithmetic position with explicit literal W,
        // multiple exports and an unwritten scheduled arithmetic slot.
        const uint32_t vs[]={
            2u|(6u<<12)|(5u<<16), (1u<<12)|((8u|(1u<<12))<<16), (2u<<28),
            0,0,0,
            (1u<<12)|(1u<<19),0xa88u|(57u<<16)|(1u<<13),7,
            (1u<<19),0x688u|(38u<<16)|(1u<<30),(3u<<8),
            3u|(7u<<16)|(50u<<26),0,(1u<<16)|(1u<<31),
            62u|(1u<<15)|(15u<<16)|(8u<<20)|(50u<<26),0,(3u<<16)|(3u<<8)|(2u<<24)|(3u<<30),
            4u|(15u<<16)|(50u<<26),0,(2u<<24)|(3u<<30),
            5u|(50u<<26),0,(2u<<24)|(3u<<30),
            (1u<<15)|(15u<<16)|(50u<<26),0,(4u<<16)|(4u<<8)|(2u<<24)|(3u<<30)
        };
        const uint32_t ps[]={
            1u|(2u<<12),2u<<12,0,
            1u|(15u<<16)|(50u<<26),0,(2u<<24)|(3u<<30),
            (1u<<15)|(15u<<16)|(50u<<26),0,(1u<<16)|(1u<<8)|(2u<<24)|(3u<<30)
        };
        auto upload=[&](uint32_t stage,const uint32_t* code,size_t n){
            emit(0xc0002b00u|(uint32_t(n+1)<<16));emit(stage);emit(uint32_t(n));
            for(size_t i=0;i<n;++i)emit(code[i]);
        };
        upload(0,vs,sizeof(vs)/4);upload(1,ps,sizeof(ps)/4);
        // Shader and vertices are synthetic. Register values reproduce
        // the live state (except explicit stencil mask + mapped address).
        set(0x2000,0x05020140);set(0x2001,0);set(0x2002,0x710);set(0x200e,0);set(0x200f,0x20002000);
        set(0x2080,0);set(0x2081,0);set(0x2082,0x20002000);set(0x2104,0xffff);
        set(0x210f,0x43a00000);set(0x2110,0x43a00000);set(0x2111,0xc3700000);set(0x2112,0x43700000);
        set(0x2113,0x3f800000);set(0x2114,0);set(0x2200,0x8777);set(0x2201,0x10001);set(0x2202,0);
        set(0x2205,0x10000);set(0x2206,0x300);set(0x2208,4);set(0x2293,0);set(0x2302,4);
        set(0x210d,0x00ffff3a);
        for(unsigned i=0;i<4;++i)set(0x4000+i,0);
        auto rect=[&](float r,float g,float b,float z){
            const float xyz[]={-.5f,-.5f,z,319.5f,-.5f,z,-.5f,239.5f,z};
            for(unsigned j=0;j<3;++j){
                const float a[]={xyz[3*j],xyz[3*j+1],xyz[3*j+2],r,g,b,1};
                for(unsigned i=0;i<7;++i)mem->store<uint32_t>(v+0x2000+j*28+i*4,bits(a[i]));
            }
            set(0x4800,(p+0x2000)|3);set(0x4801,0x10000056);
            emit(0xc0003601);emit(0x00030088);packet(0x26,{0});
        };
        constexpr TargetSpec spec{0,0x710,320,320,240,2};
        rect(1,0,0,.25f);
        check(run()&&bridge.submissions()==1&&backend.snapshot(spec).rgba[0]==0xff0000ff&&
              backend.snapshot(spec).rgba[319+239*320]==0xff0000ff&&bridge.presents()==0,
              "owner-state 4x rectangle, mini fetch overwrites r0, unwritten ALU, stencil replace");
        set(0x2200,0x277);set(0x210d,0x00ffff3b);
        rect(0,1,0,.1f);
        check(run()&&backend.snapshot(spec).rgba[100+120*320]==0xff0000ff,
              "persistent native stencil compare rejects mismatched reference");
        set(0x210d,0x00ffff3a);rect(0,1,0,.1f);
        check(run()&&backend.snapshot(spec).rgba[100+120*320]==0xff00ff00,
              "persistent stencil permits matching reference");
        // Surface clear preserves color, updates both depth and stencil.
        backend.clear_depth(spec,.9f,0x75);set(0x210d,0x00ffff75);rect(0,0,1,.2f);
        check(run()&&backend.snapshot(spec).rgba[100+120*320]==0xffff0000,
              "depth-stencil clear initializes nonzero stencil and preserves color");
        // Multisample logical EDRAM resolves to one native pixel (AA quality
        // fallback). Existing target is reused under reset scissor.
        set(0x2208,6);set(0x2318,0x00100060);set(0x2319,p+0x10000);
        set(0x231a,320|(240u<<16));set(0x231b,6u<<7|2u);
        const float xy[]={-.5f,-.5f,319.5f,-.5f,-.5f,239.5f};
        for(unsigned i=0;i<6;++i)mem->store<uint32_t>(v+0x2100+i*4,bits(xy[i]));
        set(0x4800,(p+0x2100)|3);set(0x4801,24|2);
        emit(0xc0003601);emit(0x00030088);
        TextureFetch dst{};dst.physical=p+0x10000;dst.width=320;dst.height=240;dst.pitch=320;
        dst.endian=2;dst.tiled=true;dst.swizzle=0x688;
        check(run()&&bridge.resolves()==1&&read_texture(ring,dst).rgba[239*320+319]==0xffff0000,
              "4x guest all-sample resolve reads single-sample native color at correct extent");
        // Produce optional screenshot of the real host reference fixture.
        if(argc>1){
            auto img=backend.snapshot(spec);
            std::ofstream ppm(std::string(argv[1])+".m25-stencil.ppm",std::ios::binary);
            ppm<<"P6\n"<<img.width<<" "<<img.height<<"\n255\n";
            for(auto c:img.rgba){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
        }
        // New surface overlaps both previous planes. Its full draw replaces
        // contents without transferring tile bytes, but the resolved image
        // and never-represented old mappings retain their identity rules.
        auto captured=backend.capture(spec);
        constexpr TargetSpec alias{8,0x710,320,320,240,2};
        set(0x2208,4);set(0x2001,8);set(0x2200,0x8777);set(0x210d,0x00ffff12);
        rect(1,1,0,.3f);
        check(run()&&bridge.target_count()==1&&bridge.target_replacements()==1&&
              backend.snapshot(alias).rgba[0]==0xff00ffff&&captured->rgba[0]==0xffff0000&&
              read_texture(ring,dst).rgba[0]==0xffff0000,
              "full color/depth/stencil overwrite rebinds aliased tiles and retains immutable resolved pixels");
        rejects([&]{(void)backend.snapshot(spec);},"discarded native mapping is no longer a live target");
        // Exceed a native draw batch without changing the target. The
        // repeated rectangle is deterministic, but the guest cursor
        // still advances only after the individual draw is accepted.
        GpuRing::DrawPacket direct{};direct.primitive=8;direct.source=2;direct.count=3;direct.index_bytes=2;
        // Shrink the scissor to keep software rasterization cheap.
        set(0x2082,1|(1u<<16));
        size_t old_submits=bridge.submissions();bool accepted=true;
        for(unsigned i=0;i<max_draws+1;++i)accepted&=bridge.draw(ring,direct);
        check(accepted&&bridge.submissions()==old_submits+1&&!bridge.complete()&&bridge.synchronize()&&bridge.complete(),
              "draw-count budget retires a partial scene and retries exactly once");
        set(0x2001,0);set(0x2082,0x20002000);set(0x2200,0x277); // no stencil overwrite
        check(!bridge.draw(ring,direct)&&bridge.complete()&&bridge.target_replacements()==1&&
              std::string(bridge.failure_detail()).find("preserved planes")!=std::string::npos,
              "previously used mapping refuses partial or depth-tested alias rebind");
        set(0x2208,6);set(0x4800,(p+0x2100)|3);set(0x4801,24|2);
        check(!bridge.draw(ring,direct)&&std::string(bridge.failure_detail()).find("previously used")!=std::string::npos,
              "stale resolve cannot manufacture never-written black tiles");
        set(0x2208,4);set(0x2200,0x8777);set(0x4800,(p+0x2000)|3);set(0x4801,0x10000056);
        check(bridge.draw(ring,direct)&&bridge.synchronize()&&bridge.target_replacements()==2&&
              backend.snapshot(spec).rgba[0]==0xff00ffff,
              "discarded mapping can be rebound after a new full-plane overwrite");
        // Same physical sample grid: 4x 320x240 -> 1x 640x480.
        // A partial depth/stencil-tested draw must keep the clear from
        // the earlier mapping. It cannot replace all of EDRAM.
        constexpr TargetSpec expanded{0,0x710,640,640,480,0};
        set(0x2000,640);set(0x2082,640|(480u<<16));set(0x2200,0x277);
        set(0x210d,0x00ffff34); // mismatch the uniform stencil 0x12
        const auto before=bridge.submissions();
        check(bridge.draw(ring,direct)&&bridge.synchronize()&&bridge.target_replacements()==3&&
              bridge.submissions()==before+3&&backend.snapshot(expanded).rgba[639+479*640]==0xff00ffff&&
              backend.snapshot(expanded).rgba[0]==0xff00ffff,
              "4x clear transfers constant color, depth and stencil to larger 1x sample-grid binding");
        // Once geometry changes the clear, preserved sample contents are
        // unknown. No arbitrary 1x->4x reinterpretation is accepted.
        set(0x2000,0x05020140);set(0x2082,0x20002000);
        check(!bridge.draw(ring,direct)&&bridge.complete()&&bridge.target_replacements()==3,
              "sample-grid reinterpretation with nonuniform/unknown planes fails closed");

        // AOT physical tile backend: same ring and independently authored
        // shader/vertex layout, but nonuniform content rebinds rather than
        // throwing. This includes the exact M28 target and draw registers.
        ReferenceTargetRenderer backed(true);EdramBridge transfer(backed,true);
        ring.set_draw_sink(&transfer);
        set(0x2000,0x05020140);set(0x2001,0);set(0x2002,0x710);
        set(0x2204,0x90000);set(0x2206,0x300);set(0x2205,0x10000);
        set(0x2200,0x8777);set(0x210d,0x00ffff3a);set(0x2302,4);set(0x2082,0x20002000);
        rect(1,0,0,.3f);check(run(),"tile-backed PM4 first 4x draw");
        set(0x2082,160|(120u<<16));rect(0,1,0,.2f);
        check(run()&&backed.snapshot(spec).rgba[0]==0xff00ff00&&backed.snapshot(spec).rgba[319+239*320]==0xff0000ff,
              "tile-backed 4x target holds nonuniform color/depth");
        set(0x2000,0x0a000280);set(0x2082,640|(480u<<16));set(0x2204,0x80000);
        set(0x2206,0x43f);set(0x2205,0x18000);set(0x2302,5);
        set(0x2200,0x00708737);set(0x2201,0x01010706);set(0x2202,0x87000007);set(0x210d,0x00ffff01);
        const float clip_xyz[]={-1,1,.9f,1,1,.9f,-1,-1,.9f};
        for(unsigned j=0;j<3;++j){
            float a[]={clip_xyz[3*j],clip_xyz[3*j+1],clip_xyz[3*j+2],0,0,1,1};
            for(unsigned i=0;i<7;++i)mem->store<uint32_t>(v+0x2000+j*28+i*4,bits(a[i]));
        }
        set(0x4800,(p+0x2000)|3);set(0x4801,0x10000056);
        emit(0xc0003601);emit(0x00030088);packet(0x26,{0});
        check(run()&&transfer.target_replacements()==1&&backed.snapshot(expanded).rgba[0]==0xff00ff00&&
              backed.snapshot(expanded).rgba[639+479*640]==0xff0000ff,
              "M28 target alias draw retires and depth-tests against nonuniform archived planes");
        // Stale resolve of the discarded 4x mapping, including a clear
        // of a small region. Copy must see previous data before clearing.
        set(0x2000,0x05020140);set(0x2082,320|(240u<<16));set(0x2208,6);set(0x2205,0);set(0x2302,4);
        set(0x4800,(p+0x2100)|3);set(0x4801,24|2);
        const float small_rect[]={-.5f,-.5f,15.5f,-.5f,-.5f,15.5f};
        for(unsigned i=0;i<6;++i)mem->store<uint32_t>(v+0x2100+i*4,bits(small_rect[i]));
        set(0x2318,0x100364);set(0x2319,p+0x10000);set(0x231a,320|(240u<<16));set(0x231b,(6u<<7)|(2u<<13)|2);
        set(0x231d,0x80000071);set(0x231e,0xffeeddcc);set(0x231f,0xffeeddcc);
        emit(0xc0003601);emit(0x00030088);
        constexpr TargetSpec part{0,0x710,320,320,16,2};
        check(run()&&transfer.target_replacements()==2&&transfer.resolves()==1&&
              read_texture(ring,dst).rgba[0]==0x3333333au&&
              backed.snapshot(part).rgba[0]==0xffeeddcc&&backed.snapshot(part).rgba[16]==0xff00ff00,
              "aliased D24S8 resolve copies before independent partial color/depth clear");
        auto depth_after=backed.resolve_samples(part,0,true);
        check(depth_after->rgba[0]==0x80000071u&&depth_after->rgba[16]==0x3333333au,
              "partial depth-stencil clear preserves pixels beyond rectangle");
        // More than four distinct, nonoverlapping logical targets: LRU
        // eviction must not lose content or stop future draws.
        set(0x2208,4);set(0x2204,0x90000);set(0x2206,0x300);set(0x2205,0);
        set(0x2000,32);set(0x2082,32|(32u<<16));set(0x2200,0);set(0x2201,0x10001);
        bool many=true;
        for(unsigned j=0;j<6;++j){
            set(0x2001,400+j*8);set(0x2002,800+j*8);
            rect(j?0:1,j?1:0,0,.2f);many&=run();
        }
        check(many&&transfer.target_count()==max_targets,"more than four render targets retire through bounded LRU");
        set(0x2001,400);set(0x2002,800);set(0x2208,6);set(0x2318,0x100000);
        set(0x231a,32|(32u<<16));set(0x231b,(6u<<7)|2);
        const float full32[]={-.5f,-.5f,31.5f,-.5f,-.5f,31.5f};
        for(unsigned i=0;i<6;++i)mem->store<uint32_t>(v+0x2100+i*4,bits(full32[i]));
        set(0x4800,(p+0x2100)|3);set(0x4801,24|2);
        emit(0xc0003601);emit(0x00030088);
        TextureFetch dest32=dst;dest32.width=dest32.height=dest32.pitch=32;
        check(run()&&read_texture(ring,dest32).rgba[0]==0xff0000ff&&transfer.target_count()==max_targets,
              "evicted nonoverlapping target resolves from persistent tile archive");

    }
    // Canonical EDRAM family independent tests: arbitrary pitch, raw
    // color/depth reinterpretation and nonuniform 1x/2x/4x transitions.
    {
        using namespace render;
        constexpr TargetSpec ms{0,512,160,160,128,2},flat{0,512,320,320,256,0};
        bool mapping=true;
        for(unsigned y=0;y<ms.height;y+=7)for(unsigned x=0;x<ms.width;x+=11)
            for(unsigned k=0;k<4;++k)for(bool depth:{false,true})
                mapping&=edram_sample_address(ms,depth,x,y,k)==
                    edram_sample_address(flat,depth,x*2+(k>>1),y*2+(k&1));
        check(mapping&&edram_sample_address(flat,false,79,15)==1279&&
            edram_sample_address(flat,false,80,0)==1280&&
            edram_sample_address(flat,true,0,0)==512u*1280+40,
            "physical tiled color/depth sample address and 40-column half swap");

        // Constant color snapshots are immutable and reused, with exact
        // invalidation after a partial write and reestablishment on clear.
        {
            ReferenceTargetRenderer uniform(true);
            uniform.prepare_native(flat,false);
            uniform.clear_region(flat,{0,0,flat.width,flat.height},0xff112233,{});
            auto a=uniform.capture(flat);
            uniform.clear_region(flat,{0,0,flat.width,flat.height},0xff112233,{});
            auto b=uniform.capture(flat);
            check(a==b&&uniform.uniform_color(flat)==0xff112233,"M46 same clear reuses immutable uniform snapshot");
            uniform.clear_region(flat,{0,0,1,1},0xff445566,{});
            auto c=uniform.capture(flat);
            check(!uniform.uniform_color(flat)&&c->rgba.front()==0xff445566&&a->rgba.front()==0xff112233,
                "M46 partial write invalidates uniform proof without changing prior snapshot");
            uniform.clear_region(flat,{0,0,flat.width,flat.height},0xff112233,{});
            check(uniform.capture(flat)==a,"M46 restored uniform plane reuses exact prior generation");
        }
        ReferenceTargetRenderer b(true);
        // Independent per-pixel color/depth words, including all four
        // distinct sample-grid positions.
        Texture pattern{flat.width,flat.height,std::vector<uint32_t>(size_t(flat.width)*flat.height)};
        for(unsigned y=0;y<flat.height;++y)for(unsigned x=0;x<flat.width;++x)
            pattern.rgba[size_t(y)*flat.width+x]=0xff000000u|(x&255u)|((y&255u)<<8)|(((x*3+y*5)&255u)<<16);
        auto saved=pattern.rgba;
        b.submit(flat,texture_frame(pattern),false);
        b.clear_region(flat,{0,0,flat.width,flat.height},{},std::make_pair(.25f,uint8_t(0x37)));
        b.clear_region(flat,{0,0,flat.width/2,flat.height/2},{},std::make_pair(.75f,uint8_t(0x5a)));
        b.discard(flat);b.restore_edram_target(ms);
        auto sample_zero=b.resolve_samples(ms,0,false),sample_three=b.resolve_samples(ms,3,false),avg=b.resolve_samples(ms,6,false);
        bool exact=true;
        for(unsigned y=0;y<ms.height;++y)for(unsigned x=0;x<ms.width;++x){
            auto i=size_t(y)*ms.width+x;auto p=size_t(y*2)*flat.width+x*2;
            exact&=sample_zero->rgba[i]==saved[p]&&sample_three->rgba[i]==saved[p+flat.width+1];
            uint32_t expected=0;for(unsigned ch=0;ch<4;++ch){
                unsigned a=0;for(unsigned j=0;j<2;++j)for(unsigned k=0;k<2;++k)a+=(saved[p+j*flat.width+k]>>(ch*8))&255;
                expected|=((a+2)/4)<<(ch*8);
            }
            exact&=avg->rgba[i]==expected;
        }
        check(exact,"nonuniform raw 1x to 4x transfer preserves individual sample resolves and average");
        // Narrow masked write in 4x. Its raster approximation updates
        // only red, not the other three channels or untouched samples.
        auto partial=clear_frame(0xff0000cc);partial.draws[0].color_mask=1;
        partial.draws[0].scissor=Scissor{10,15,22,25};
        ReferenceTargetRenderer hybrid_ms(true);
        hybrid_ms.submit(flat,texture_frame(pattern),false);hybrid_ms.discard(flat);hybrid_ms.restore_edram_target(ms);
        hybrid_ms.defer_metadata(ms,partial);
        check(hybrid_ms.deferred_metadata_count()==1&&hybrid_ms.metadata_replayed()==0,"M35 MSAA coverage deferred until nonzero sample consumer");
        b.submit(ms,partial,true);
        hybrid_ms.adopt_native_color(ms,b.snapshot(ms));
        bool hybrid_exact=!hybrid_ms.all_color_samples_written(ms);
        for(uint8_t select:{0,1,2,3,4,5,6})
            hybrid_exact&=hybrid_ms.resolve_samples(ms,select,false)->rgba==b.resolve_samples(ms,select,false)->rgba;
        check(hybrid_ms.deferred_metadata_count()==0&&hybrid_ms.metadata_replayed()==1,"M35 MSAA sample consumer replays exactly once");
        hybrid_ms.discard(ms);hybrid_ms.restore_edram_target(flat);
        b.discard(ms);b.restore_edram_target(flat);
        check(hybrid_exact&&hybrid_ms.snapshot(flat).rgba==b.snapshot(flat).rgba,
              "M34 hybrid MSAA tracks masked color coverage through every sample resolve and raw alias");
        hybrid_ms.discard(flat);hybrid_ms.restore_edram_target(ms);
        hybrid_ms.update_metadata(ms,clear_frame(0xff123456));
        check(hybrid_ms.all_color_samples_written(ms),"M34 full coverage MSAA shortcut proves all color lanes");
        // Native depth writes remain journaled until CPU depth tests,
        // raw depth resolve, archive, or reset. Compare with eager replay.
        TargetSpec deferred_spec{0,512,640,640,480,0};
        ReferenceTargetRenderer deferred(true),eager(true);
        auto depth_quad=clear_frame(0xff112233);
        depth_quad.draws[0].depth_write=true;depth_quad.draws[0].color_mask=0;
        depth_quad.draws[0].scissor=Scissor{13,17,627,459};
        for(auto& v:depth_quad.vertices)v.z=.3f;
        deferred.prepare_native(deferred_spec,false);eager.prepare_native(deferred_spec,false);
        deferred.defer_metadata(deferred_spec,depth_quad);eager.update_metadata(deferred_spec,depth_quad);
        check(deferred.deferred_metadata_count()==1&&deferred.snapshot(deferred_spec).rgba==eager.snapshot(deferred_spec).rgba,
            "M35 color snapshot does not replay depth-only coverage");
        check(deferred.resolve_samples(deferred_spec,0,true)->rgba==eager.resolve_samples(deferred_spec,0,true)->rgba&&
            deferred.metadata_replayed()==1,"M35 depth resolve materializes pending writes");
        deferred.defer_metadata(deferred_spec,depth_quad);eager.update_metadata(deferred_spec,depth_quad);
        auto overlay=clear_frame(0xff993377);overlay.draws[0].depth=Depth::less;
        for(auto& v:overlay.vertices)v.z=.5f;
        deferred.submit(deferred_spec,overlay,true);eager.submit(deferred_spec,overlay,true);
        check(deferred.snapshot(deferred_spec).rgba==eager.snapshot(deferred_spec).rgba&&deferred.metadata_replayed()==2,
            "M35 CPU fallback sees deferred native depth");
        auto start=std::chrono::steady_clock::now();
        for(unsigned i=0;i<8;++i){eager.update_metadata(deferred_spec,depth_quad);eager.clear_depth(deferred_spec,1.f,7);}
        auto eager_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
        start=std::chrono::steady_clock::now();
        for(unsigned i=0;i<8;++i){deferred.defer_metadata(deferred_spec,depth_quad);deferred.clear_depth(deferred_spec,1.f,7);}
        auto deferred_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
        check(deferred.deferred_metadata_count()==0&&deferred.metadata_dropped()==8&&
            deferred.resolve_samples(deferred_spec,0,true)->rgba==eager.resolve_samples(deferred_spec,0,true)->rgba,
            "M35 full depth/stencil clear discards superseded metadata with exact depth");
        std::printf("BENCH 8 x 640x480 depth metadata eager=%lld us deferred-clear=%lld us\n",(long long)eager_us,(long long)deferred_us);
        deferred.defer_metadata(deferred_spec,depth_quad);eager.update_metadata(deferred_spec,depth_quad);
        auto replacement=depth_quad;auto& rd=replacement.draws.front();rd.scissor.reset();
        rd.stencil_front.pass=rd.stencil_back.pass=StencilOp::replace;
        rd.stencil_front.write_mask=rd.stencil_back.write_mask=255;
        rd.stencil_front.reference=rd.stencil_back.reference=19;
        for(auto& v:replacement.vertices)v.z=.625f;
        deferred.defer_metadata(deferred_spec,replacement);eager.update_metadata(deferred_spec,replacement);
        check(deferred.deferred_metadata_count()==0&&deferred.metadata_dropped()==9&&deferred.uniform_depth_fast()==1&&
            deferred.resolve_samples(deferred_spec,0,true)->rgba==eager.resolve_samples(deferred_spec,0,true)->rgba,
            "M35 full native depth/stencil overwrite drops previous journal without requiring color writes");

        // An archived color/depth plane in an unrelated tile range
        // must not seed the new cold target.
        ReferenceTargetRenderer cold(true);
        const TargetSpec first_target{0,8,32,32,32,0},second_target{64,72,32,32,32,0};
        cold.submit(first_target,clear_frame(0xffbb6611),false);cold.discard(first_target);
        check(cold.backing_bytes()!=0,"M37 prior EDRAM backing allocated");
        cold.restore_edram_target(second_target);
        const auto cold_color=cold.snapshot(second_target);
        const auto cold_depth=cold.resolve_samples(second_target,0,true);
        check(std::all_of(cold_color.rgba.begin(),cold_color.rgba.end(),[](uint32_t c){return c==0xff000000;})&&
            std::all_of(cold_depth->rgba.begin(),cold_depth->rgba.end(),[](uint32_t c){return c==0xffffff00;}),
            "M37 unrelated archived tiles preserve cold color/depth defaults");

        // A CPU color overlay does not need native depth materialized.
        // Confirm later depth consumption sees the same journal as eager.
        deferred.defer_metadata(deferred_spec,depth_quad);eager.update_metadata(deferred_spec,depth_quad);
        auto overlay_color=overlay;overlay_color.draws[0].depth=Depth::always;
        auto replays=deferred.metadata_replayed();
        deferred.submit(deferred_spec,overlay_color,true);eager.submit(deferred_spec,overlay_color,true);
        check(deferred.deferred_metadata_count()==1&&deferred.metadata_replayed()==replays&&
              deferred.snapshot(deferred_spec).rgba==eager.snapshot(deferred_spec).rgba,
              "M37 CPU color-only draw preserves pending native depth journal");
        check(deferred.resolve_samples(deferred_spec,0,true)->rgba==eager.resolve_samples(deferred_spec,0,true)->rgba,
              "M37 deferred depth still exact after CPU color-only overlay");

        {
            // Cross-check exact composed point/grid views for every
            // source/destination sample profile, independent of GXM.
            unsigned compared=0;bool ok=true;
            for(unsigned src=0;src<3;++src)for(unsigned dst=0;dst<3;++dst)for(unsigned k:{2u,4u,8u}){
                auto make=[](unsigned log){return TargetSpec{0,1024,320u>>(log==2),320u>>(log==2),256u>>(log!=0),uint8_t(log)};};
                auto a=make(src),b=make(dst);
                auto root=std::make_shared<Texture>(a.width/k,a.height/k,RenderPixels(size_t(a.width/k)*(a.height/k)));
                for(unsigned y=0;y<root->height;++y)for(unsigned x=0;x<root->width;++x)
                    root->rgba[size_t(y)*root->width+x]=0xff000000u|((x*13+y*29)&255u)|(((x*35+y*17)&255u)<<8)|(((x*3+y*11)&255u)<<16);
                auto logical=point_scaled_texture(root,a.width,a.height);
                EdramBacking backing;bool all=false;
                if(!backing.publish_color(a,logical)){ok=false;continue;}
                auto view=backing.prepare_color(b,&all);
                if(!view){ok=false;continue;}
                ok&=!logical->cpu_resident()&&all==(dst<=src);
                const auto& got=view->pixels();
                for(unsigned y=0;y<b.height;y+=3)for(unsigned x=0;x<b.width;x+=3){
                    const unsigned sx=(x<<(dst==2))>>(src==2),sy=(y<<(dst!=0))>>(src!=0);
                    ok&=got[size_t(y)*b.width+x]==root->rgba[size_t(sy/k)*root->width+sx/k];++compared;
                }
            }
            check(ok&&compared>100000,"M79 27 composed sample-grid/point-scale cases agree with independent physical indexing");
        }
        {
            EdramBacking backing;
            const auto tile=EdramBacking::tile_words;
            backing.fill_run(0,tile,0x11223344);
            backing.fill_run(tile,tile,0x11223344);
            check(backing.solid_tiles()==2&&backing.dense_tiles()==0&&backing.uniform_tiles(0,2,0)==0x11223344,
                "M49 full EDRAM tiles stay compressed with exact uniform proof");
            backing.write(9,0x000000ab,0xff,0);
            check(backing.dense_tiles()==1&&backing.solid_tiles()==1&&!backing.uniform_tiles(0,2,0)&&
                backing.read(9,0)==0x112233ab&&backing.read(8,0)==0x11223344,
                "M49 first masked write materializes only touched dense tile");
            backing.fill_run(0,tile,0xfedcba98);
            backing.fill_run(tile,tile,0xfedcba98);
            check(backing.dense_tiles()==0&&backing.uniform_tiles(0,2,0)==0xfedcba98,
                "M49 full overwrite recompresses tile");
            backing.fill_run(0,tile,0x55000000,0xff000000,0);
            backing.fill_run(2*tile,tile,0x00000099,0xff,0x12345678);
            check(backing.read(17,0)==0x55dcba98&&backing.read(2*tile+2,0)==0x12345699&&
                backing.solid_tiles()==3&&backing.dense_tiles()==0,
                "M49 exact masked full-tile merges preserve untouched bits and initial defaults");
            backing.fill_run(4*tile+21,5,0xdeadbeef);
            check(backing.read(4*tile+20,0x7)==7&&backing.read(4*tile+21,0x7)==0xdeadbeef&&backing.read(4*tile+26,0x7)==7,
                "M49 edge writes preserve uninitialized physical words");
            const TargetSpec t{0,64,80,80,32,1};
            ReferenceTargetRenderer fast(true),eager(true);
            const auto color=0xff123456u;
            fast.prepare_native(t,false);eager.prepare_native(t,false);
            auto quad=clear_frame(color);
            fast.submit(t,quad,true);eager.submit(t,quad,true);
            quad.draws[0].color_mask=0;quad.draws[0].depth_write=true;
            for(auto& v:quad.vertices)v.z=.625f;
            check(fast.try_uniform_depth_only(t,quad),"M49 pure uniform depth packet elides native scene");
            eager.update_metadata(t,quad);
            check(fast.snapshot(t).rgba==eager.snapshot(t).rgba&&fast.resolve_samples(t,1,true)->rgba==eager.resolve_samples(t,1,true)->rgba,
                "M49 depth-only elision preserves color and exact sample resolve");
            quad.draws[0].scissor=Scissor{1,1,79,31};
            check(!fast.try_uniform_depth_only(t,quad),"M49 nonuniform depth coverage not elided");
            fast.discard(t);eager.discard(t);
            fast.restore_edram_target(t);eager.restore_edram_target(t);
            check(fast.backing_solid_tiles()>0&&fast.resolve_samples(t,1,true)->rgba==eager.resolve_samples(t,1,true)->rgba&&
                fast.snapshot(t).rgba==eager.snapshot(t).rgba,
                "M49 compressed physical archive rebind preserves masks and sample lanes");
        }

        // M48: full uniform metadata is a packet certificate, not a
        // heuristic. Compare retained D24S8 generations against eager replay.
        {
            const TargetSpec t{0,128,96,96,40,2};
            ReferenceTargetRenderer fast(true),slow(true);
            fast.prepare_native(t,false);slow.prepare_native(t,false);
            auto full=clear_frame(0xff000000);auto& d=full.draws.front();
            d.color_mask=0;d.depth_write=true;
            for(auto& v:full.vertices)v.z=.25f;
            fast.mark_full_native_color(t);slow.mark_full_native_color(t);
            fast.defer_metadata(t,full);slow.update_metadata(t,full);
            auto first=fast.resolve_samples(t,0,true);
            check(fast.uniform_depth_fast()==1&&fast.deferred_metadata_count()==0&&first->rgba==slow.resolve_samples(t,0,true)->rgba,
                "M48 depth rectangle bypasses coverage replay with exact D24S8");
            check(fast.resolve_samples(t,3,true)==first,"M48 all physical sample lanes reuse immutable uniform depth");
            full.draws.front().stencil_front.pass=StencilOp::replace;
            full.draws.front().stencil_front.reference=0x5a;
            full.draws.front().stencil_front.write_mask=0x0f;
            full.draws.front().stencil_back=full.draws.front().stencil_front;
            fast.defer_metadata(t,full);slow.update_metadata(t,full);
            check(fast.resolve_samples(t,2,true)->rgba==slow.resolve_samples(t,2,true)->rgba&&first->rgba.front()==0x40000000u,
                "M48 masked stencil replacement preserves prior immutable resolve");
            full.draws.front().scissor=Scissor{5,7,85,35};
            for(auto& v:full.vertices)v.z=.75f;
            fast.defer_metadata(t,full);slow.update_metadata(t,full);
            check(fast.deferred_metadata_count()==1&&fast.resolve_samples(t,1,true)->rgba==slow.resolve_samples(t,1,true)->rgba,
                "M48 partial depth invalidates certificate; exact raster fallback");
            fast.clear_depth(t,.125f,0xab);slow.clear_depth(t,.125f,0xab);
            auto a=fast.resolve_samples(t,3,true);
            fast.discard(t);slow.discard(t);
            fast.restore_edram_target(t);slow.restore_edram_target(t);
            check(fast.resolve_samples(t,3,true)->rgba==a->rgba&&fast.resolve_samples(t,0,true)->rgba==slow.resolve_samples(t,0,true)->rgba,
                "M48 bulk uniform EDRAM archive survives 4x depth half-swizzle and partial tile boundaries");
        }

        auto roundtrip=b.snapshot(flat);
        exact=true;
        for(unsigned y=0;y<flat.height;++y)for(unsigned x=0;x<flat.width;++x){
            auto i=size_t(y)*flat.width+x;auto expected=saved[i];
            if(x>=20&&x<44&&y>=30&&y<50)expected=(expected&~255u)|0xccu;
            exact&=roundtrip.rgba[i]==expected;
        }
        check(exact,"1x to 4x to 1x round trip keeps untouched samples and masked channels");
        auto raw=b.resolve_samples(flat,0,true);
        check(raw->rgba[0]==0xbfffff5au&&raw->rgba.back()==0x40000037u,
              "depth and stencil survive sample-grid roundtrip at full D24 precision");
        b.discard(flat);
        // Rebind same physical tiles as other planes. The depth half-tile
        // swap is invertible, including the raw color bytes becoming D24S8.
        constexpr TargetSpec reversed{512,0,320,320,256,0};
        b.restore_edram_target(reversed);
        auto depth_as_color=b.snapshot(reversed);auto color_as_depth=b.resolve_samples(reversed,0,true);
        bool cross=true;
        for(unsigned y=0;y<flat.height;++y)for(unsigned x=0;x<flat.width;++x){
            unsigned flip=(x/80)*80+(x%80+40)%80;
            auto i=size_t(y)*flat.width+x,source=size_t(y)*flat.width+flip;
            cross&=depth_as_color.rgba[i]==raw->rgba[source]&&color_as_depth->rgba[i]==roundtrip.rgba[source];
        }
        check(cross,"raw depth/color alias handles swapped 40-sample tile halves");
        b.discard(reversed);b.restore_edram_target(flat);
        check(b.snapshot(flat).rgba==roundtrip.rgba&&b.resolve_samples(flat,0,true)->rgba==raw->rgba,
              "read-only aliases do not overwrite archived physical words");
        b.discard(flat);
        constexpr TargetSpec two{0,512,320,320,128,1};
        b.restore_edram_target(two);
        auto s1=b.resolve_samples(two,1,false);bool two_exact=true;
        for(unsigned y=0;y<two.height;++y)for(unsigned x=0;x<two.width;++x)
            two_exact&=s1->rgba[size_t(y)*two.width+x]==roundtrip.rgba[size_t(2*y+1)*flat.width+x];
        check(two_exact,"1x to vertical 2x transfer selects guest sample one");
        b.discard(two);
        constexpr TargetSpec repitch{0,512,160,160,512,0};
        b.restore_edram_target(repitch);auto moved=b.snapshot(repitch);bool pitch_exact=true;
        for(unsigned y=0;y<repitch.height;++y)for(unsigned x=0;x<repitch.width;++x){
            unsigned tile=(y/16)*2+x/80;
            unsigned sx=(tile%4)*80+x%80,sy=(tile/4)*16+y%16;
            pitch_exact&=moved.rgba[size_t(y)*repitch.width+x]==roundtrip.rgba[size_t(sy)*flat.width+sx];
        }
        check(pitch_exact,"changed pitch reinterprets physical tile row ordering");
        b.discard(repitch);b.restore_edram_target(flat);

        check(b.backing_bytes()<=2048u*(5120u+160u)&&b.backing_bytes()>0,
              "sparse physical EDRAM archive has bounded storage");
        if(argc==2){
            std::ofstream ppm(std::string(argv[1])+".m29-transfer.ppm",std::ios::binary);
            ppm<<"P6\n"<<roundtrip.width<<" "<<roundtrip.height<<"\n255\n";
            for(auto c:roundtrip.rgba){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
            check(bool(ppm),"physical EDRAM roundtrip reference image");
        }
    }
    // Persistent EDRAM targets plus actual rectangle resolve packets.
    {
        using namespace render;
        check(target_tiles(EdramFixture::small_target)==12&&target_tiles(EdramFixture::big_target)==408&&
              !targets_overlap(EdramFixture::small_target,EdramFixture::big_target),
              "32bpp single-sample EDRAM tile extents");
        rejects([]{validate_target({0,1,128,128,96});},"overlapping color/depth tiles refused");
        rejects([]{validate_target({2000,64,960,960,544});},"EDRAM end wrapping refused");
        check(targets_overlap(EdramFixture::small_target,TargetSpec{10,100,128,128,96}),
              "cross-target color/depth alias detection");
        auto clear=clear_frame(0xff402010);
        check(fully_overwrites_target(clear)&&!fully_overwrites_planes(clear),"full color overwrite is weaker than full-plane overwrite");
        auto all=clear;all.draws[0].depth_write=true;
        all.draws[0].stencil_front.write_mask=all.draws[0].stencil_back.write_mask=255;
        all.draws[0].stencil_front.pass=all.draws[0].stencil_back.pass=StencilOp::replace;
        check(fully_overwrites_planes(all),"full-plane proof requires independent stencil replace and depth write");
        auto init=uniform_plane_clear(all);
        check(init&&init->rgba==0xff402010&&init->depth==1.f&&init->stencil==0,
              "uniform clear metadata after full plane initialization");
        auto depth_only=all;
        depth_only.draws[0].color_mask=0;
        depth_only.draws[0].stencil_front.write_mask=depth_only.draws[0].stencil_back.write_mask=0;
        for(auto& v:depth_only.vertices)v.z=.375f;
        auto updated=uniform_plane_clear(depth_only,init);
        check(updated&&updated->depth==.375f&&updated->rgba==init->rgba&&updated->stencil==init->stencil,
              "separate depth-only clear retains proven color and stencil across scenes");
        all.draws[0].stencil_back.write_mask=0x7f;
        check(!fully_overwrites_planes(all),"partial stencil mask cannot permit EDRAM ownership replacement");
        auto partial=clear;partial.draws[0].transform[0]=.99f;
        check(!fully_overwrites_target(partial),"partial quad must preserve prior color");
        partial=clear;partial.draws[0].depth=Depth::less;
        check(!fully_overwrites_target(partial),"depth-tested full quad may not overwrite");
        partial=clear;partial.indices[5]=0;
        check(!fully_overwrites_target(partial),"degenerate second triangle must preserve color");
        ReferenceSurface surface;
        auto near=clear;for(auto& v:near.vertices)v.z=.2f;near.draws[0].depth_write=true;
        reference_submit(near,surface,32,32,false);
        auto far=clear_frame(0xff00ff00);for(auto& v:far.vertices)v.z=.8f;far.draws[0].depth=Depth::less;
        reference_submit(far,surface,32,32,true);
        check(std::all_of(surface.color.rgba.begin(),surface.color.rgba.end(),[](uint32_t v){return v==0xff402010;}),
              "partial scene retirement retains depth and prior color");
        reference_submit(far,surface,32,32,false);
        check(surface.color.rgba[16*32+16]==0xff00ff00,"new scene clear resets depth");
        ReferenceTargetRenderer clear_backend;
        constexpr TargetSpec clear_spec{0,16,32,32,32};
        clear_backend.submit(clear_spec,near,false);
        clear_backend.submit(clear_spec,clear_frame(0xff654321),true);
        clear_backend.submit(clear_spec,far,true);
        check(clear_backend.snapshot(clear_spec).rgba[0]==0xff654321,
              "color-only clear preserves previous depth");
        clear_backend.clear_depth(clear_spec,.9f);
        check(clear_backend.snapshot(clear_spec).rgba[0]==0xff654321,
              "depth-only clear preserves previous color");
        clear_backend.submit(clear_spec,far,true);
        check(clear_backend.snapshot(clear_spec).rgba[0]==0xff00ff00,
              "independent nondefault depth clear changes following depth test");
        using Slot=ColorSlot;
        check(choose_color_slot({Slot::reusable,Slot::reusable,Slot::vacant},0,false)==0,
              "full overwrite reuses unpinned current color slot");
        check(choose_color_slot({Slot::reusable,Slot::reusable,Slot::vacant},0,true)==1,
              "restore excludes source color slot");
        check(choose_color_slot({Slot::pinned,Slot::reusable,Slot::vacant},1,true)==2,
              "restore with captured prior image uses lazy spare");
        check(choose_color_slot({Slot::pinned,Slot::pinned,Slot::pinned},2,true)==0,
              "all pinned color slots trigger copy-on-write without replacing restore source");
        check(choose_color_slot({Slot::pinned,Slot::reusable,Slot::reusable},0,false)==1,
              "clear after capture selects unpinned alternate");
        rejects([]{(void)choose_color_slot({Slot::vacant,Slot::reusable,Slot::pinned},0,false);},
                "vacant current color slot refused");
        struct CaptureBackend final:TargetRenderer {
            ReferenceTargetRenderer target;
            std::weak_ptr<const Texture> current;
            size_t captures=0,captured_draws=0;
            void submit(const TargetSpec& spec,const Frame& f,bool preserve)override{
                auto image=current.lock();
                if(image&&std::find(f.textures.begin(),f.textures.end(),image)!=f.textures.end())++captured_draws;
                target.submit(spec,f,preserve);
            }
            Texture snapshot(const TargetSpec& spec)override{return target.snapshot(spec);}
            std::shared_ptr<const Texture> capture(const TargetSpec& spec)override{
                auto image=std::make_shared<const Texture>(target.snapshot(spec));
                current=image;++captures;return image;
            }
            size_t submissions()const{return target.submissions();}
        } backend;
        EdramFixture fixture(backend);
        auto image=fixture.frame(.5f),resolved=fixture.resolved_texture();
        check(image.width==960&&image.height==544&&resolved.width==128&&resolved.height==96,
              "PM4 offscreen and composition target sizes");
        check(fixture.bridge().target_count()==2&&fixture.bridge().submissions()==4&&
              fixture.bridge().resolves()==1&&fixture.bridge().complete()&&fixture.fence_value()==0x6070a0b0,
              "wait and memory event retire actual scenes, resolve and clear");
        check(image.rgba==reference_draw(texture_frame(resolved)),
              "resolved guest tiled memory sampled into second target pixel-for-pixel");
        check(resolved.rgba[0]==0xff000000&&resolved.rgba[48*128+64]==0xffc98037,
              "near textured plane survives farther draw across WAIT_FOR_IDLE");
        auto cleared=backend.snapshot(EdramFixture::small_target);
        check(std::all_of(cleared.rgba.begin(),cleared.rgba.end(),[](uint32_t v){return v==0xff211b16;}),
              "copy completes before full color/depth clear");
        auto next=fixture.frame(1.4f);
        check(next.rgba!=image.rgba&&fixture.resolved_texture().rgba[0]==0xff211b16&&
              fixture.bridge().shader_translations()==2&&fixture.bridge().resolves()==2,
              "target persistence, animation and shader plan reuse");
        // Exercise repeated ring wrap and multiple targets without relying
        // on a visually plausible image alone.
        for(unsigned i=0;i<8;++i)fixture.render(float(i)*.12f);
        check(fixture.bridge().resolves()==10&&fixture.bridge().submissions()==40&&
              backend.submissions()==40&&fixture.bridge().complete(),
              "multipass retirement and resolve remain coherent across ring wraps");
        check(fixture.bridge().texture_decodes()==1&&fixture.bridge().resolved_texture_hits()==10&&
              backend.captures==10&&backend.captured_draws==10,
              "ten full identity resolves bypass texture decode; patterned input cached once");
        auto unchanged=fixture.resample_resolve(false);
        check(unchanged.rgba==reference_draw(texture_frame(fixture.resolved_texture()))&&
              fixture.bridge().resolved_texture_hits()==11&&fixture.bridge().texture_decodes()==1&&backend.captured_draws==11,
              "unchanged resolve sampled again from identical immutable image");
        auto changed=fixture.resample_resolve(true);
        check(changed.rgba[0]==0xffc0ffeeu&&changed.rgba==reference_draw(texture_frame(fixture.resolved_texture()))&&
              fixture.bridge().resolved_texture_hits()==11&&fixture.bridge().texture_decodes()==2&&backend.captured_draws==11,
              "guest write through C alias invalidates cached resolve and forces decode");
        check(fixture.resample_resolve(false).rgba==changed.rgba&&fixture.bridge().texture_decodes()==2,
              "modified guest texture caches its new content");
        auto patch=fixture.partial_resolve();
        bool exact=true;
        for(unsigned y=0;y<96;++y)for(unsigned x=0;x<128;++x)
            exact&=patch.rgba[y*128+x]==((x>=8&&x<48&&y>=8&&y<32)?0xff161b21:0xa5a5a5a5);
        check(exact&&backend.captures==10,"partial raw resolve uses fallback and preserves surrounding bytes");
        check(fixture.reject_overlapping_resolve(),"resolve to live command ring rejected at draw cursor");
        if(argc==2){
            auto write=[&](const char* suffix,const Texture& src){
                std::ofstream ppm(std::string(argv[1])+suffix,std::ios::binary);
                ppm<<"P6\n"<<src.width<<" "<<src.height<<"\n255\n";
                for(auto c:src.rgba){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
                check(bool(ppm),"EDRAM semantic reference saved");
            };
            write(".edram-target.ppm",resolved);write(".edram-composite.ppm",image);
        }
    }
    {
        // Replay the *shape* of the observed blocked 34/67 primary ring.
        // The indirect command words are synthetic, not captured title data.
        auto mem=std::make_unique<GuestMemory>(1024*1024);
        KernelAbi kernel(*mem);XexLayout l{};l.stack_size=8192;l.tls_slots=64;kernel.bootstrap(l);
        auto call=[&](uint16_t id,KernelArgs args){
            KernelAbi::Result result{};
            if(!kernel.invoke(id,args,result))throw std::runtime_error("nested CP fixture");
            return result.value;
        };
        struct OrderedSink final:GpuRing::DrawSink{
            bool ready=true;
            bool draw(const GpuRing&,const GpuRing::DrawPacket&)override{return false;}
            bool complete()const noexcept override{return ready;}
        } sink;
        auto v=call(0xba,{0,8192,4,0,0xffffffff,4096}),p=call(0xbe,{v});
        auto& ring=kernel.gpu();ring.set_draw_sink(&sink);
        call(0x1c3,{p,6});call(0x1b6,{p+0x1000,6});
        for(unsigned i=0;i<67;++i)mem->store<uint32_t>(v+4*i,0x80000000u);
        const uint32_t child[]={
            0x000101dc,1,p+0x1100,0x00000578,0x12345678,
            0xc0043c00,0x13,(p+0x1100)|2,0x12345678,0xffffffff,0,
            0x00020a2f,32,p+0x1100,0x02000000,
            0xc0043c00,3,0xa31,0,0x80000000,0,
            0xc0043c00,3,0x1951,1,1,0,
            0xc0025800,0x80000003,(p+0x1104)|2,0
        };
        mem->store<uint32_t>(v+34*4,0xc0013f00u);
        mem->store<uint32_t>(v+35*4,p+0x800);
        mem->store<uint32_t>(v+36*4,sizeof(child)/sizeof(child[0]));
        for(unsigned i=0;i<sizeof(child)/sizeof(child[0]);++i)mem->store<uint32_t>(v+0x800+4*i,child[i]);
        sink.ready=false;ring.submit(67);
        check(ring.pump().state==GpuRing::State::blocked&&ring.read_pointer()==34&&ring.write_pointer()==67&&
            mem->load<uint32_t>(v+0x1000)==34&&mem->load<uint32_t>(v+0x1100)==0,
            "34/67 parent wait retains indirect command before scratch retirement");
        sink.ready=true;
        check(ring.pump().state==GpuRing::State::blocked&&ring.read_pointer()==34&&
            ring.wait_status().address==0x1951&&mem->load<uint32_t>(v+0x1100)==0x12345678,
            "nested scratch and coherence complete but parent waits for vblank");
        ring.set_vblank(true);
        check(ring.pump().state==GpuRing::State::idle&&ring.read_pointer()==67&&
            mem->load<uint32_t>(v+0x1000)==67&&mem->load<uint32_t>(v+0x1104)==1,
            "vblank releases nested wait, counter and parent retire exactly once");
        ring.set_vblank(false);
    }
    {
        using namespace render;
        // Independently exercise the actual kernel VdSwap ABI (including
        // PPC64 stack arguments), BE emission, virtual-to-physical alias
        // translation, ordered PM4 retirement and guest pixel presentation.
        auto mem=std::make_unique<GuestMemory>(1024*1024);
        KernelAbi kernel(*mem);XexLayout layout{};layout.stack_size=8192;layout.tls_slots=64;
        auto thread=kernel.bootstrap(layout);
        auto call=[&](uint16_t id,KernelArgs a){
            KernelAbi::Result r{};if(!kernel.invoke(id,a,r))throw std::runtime_error("video ABI missing");
            return r.value;
        };
        auto v=call(0xba,{0,0x8000,4,0,0xffffffff,4096}),p=call(0xbe,{v});
        ReferenceTargetRenderer backend;EdramBridge bridge(backend);
        auto& ring=kernel.gpu();
        check(call(0x1c2,{})==0,"engine init requires actual graphics backend");
        ring.set_draw_sink(&bridge);
        check(call(0x1c2,{})==1,"engine init accepts registered graphics backend");
        call(0x1c3,{p,6});call(0x1b6,{p+0x1000,2});
        call(0x1ba,{v+0x1100});
        check(mem->load<uint16_t>(v+0x1100)==960&&mem->load<uint16_t>(v+0x1102)==544&&
              mem->load<uint32_t>(v+0x114c)==0x42700000,"native display info reports 960x544 progressive 60 Hz");
        call(0x1b9,{v+0x1160,v+0x1164});
        check(mem->load<uint32_t>(v+0x1160)==0&&mem->load<uint32_t>(v+0x1164)==0x3f800000,
              "display gamma reflects linear output");
        call(0x1bd,{v+0x1200,v+0x1300});
        check(mem->load<uint32_t>(v+0x1200)==0xbeef0000&&mem->load<uint32_t>(v+0x1300)==0xbeef0001,
              "system command buffer tokens written");
        auto wh=32u|(32u<<16);
        check(call(0x1c5,{0,wh,0,wh,wh,1,0,1,0,v+0x1400,8})==8&&
              mem->load<uint32_t>(v+0x1400)==0xc0056500&&
              mem->load<uint32_t>(v+0x141c)==0x80000000&&!ring.scaler().active(),
              "scaler emits ordered local command and pads to original word count");
        check(call(0x1c5,{1,wh,0,wh,wh,1,0,1,0,v+0x1400,8})==0,
              "out of bounds scaler source rectangle rejected");
        const std::array<uint32_t,6> fetch{2u|(1u<<22)|(1u<<31),(v+0x2000)|6u|(2u<<6),
            31u|(31u<<13),0x688u<<1,0,1u<<9};
        for(unsigned i=0;i<6;++i)mem->store<uint32_t>(v+0x1500+4*i,fetch[i]);
        std::vector<uint32_t> expected(1024);
        for(unsigned y=0;y<32;++y)for(unsigned x=0;x<32;++x){
            auto c=0xff000000u|(x*7)|(y*7<<8)|((x+y)*3<<16);
            expected[y*32+x]=c;mem->store<uint32_t>(v+0x2000+xenos_tiled_offset(x,y,32,4),c);
        }
        auto params=v+0x1600;
        for(unsigned i=0;i<5;++i)mem->store<uint32_t>(params+4*i,std::array<uint32_t,5>{v+0x2000,6,0,32,32}[i]);
        Context c{};c.r1.u64=thread.stack.sp;c.r3.u64=v;c.r4.u64=v+0x1500;
        c.r8.u64=params;c.r9.u64=params+4;c.r10.u64=params+8;
        // The actual ABI has 64-byte reserved stack area; allocate it
        // inside the mapped guest stack before writing arguments.
        auto sp=thread.stack.sp-128;c.r1.u64=sp;
        mem->store<uint32_t>(sp+0x54,params+12);mem->store<uint32_t>(sp+0x5c,params+16);
        check(kernel.dispatch(0x25b,c)&&mem->load<uint32_t>(v)==0x00054800u&&
              (mem->load<uint32_t>(v+8)&0xfffff000u)==p+0x2000&&
              mem->load<uint32_t>(v+28)==0xc0036400u&&mem->load<uint32_t>(v+32)==GpuRing::swap_signature&&
              mem->load<uint32_t>(v+252)==0x80000000u,"VdSwap encodes exact 64-word packet using stack width/height");
        ring.submit(64);
        check(ring.pump().state==GpuRing::State::idle&&ring.presented_frames()==1&&backend.presents()==1&&
              backend.last_presented()->rgba==expected&&mem->load<uint32_t>(v+0x1000)==64,
              "actual guest scanout pixels presented before readback completion");
        auto old=backend.last_presented();
        // A guest write via the C alias must invalidate immutable scanout.
        mem->store<uint32_t>(0xc0000000u+p+0x2000,0xff112233u);
        c.r3.u64=v+256;kernel.dispatch(0x25b,c);ring.submit(0);
        check(ring.pump().state==GpuRing::State::idle&&backend.last_presented()!=old&&
              backend.last_presented()->rgba[0]==0xff112233u&&old->rgba[0]==expected[0],
              "scanout cache invalidates changed physical-alias bytes");
        // GPU events are delivered on a dedicated serialized guest worker,
        // not reentrantly while the PM4 parser holds the scheduler lock.
        std::vector<uint32_t> irq_sources;
        bool irq_context_ok=true;
        kernel.thread_runner([](uint32_t address){return address==0x82001000;},
            [&](uint32_t routine,const std::array<uint32_t,4>& a){
                irq_context_ok&=routine==0x82001000&&a[1]==0x12345678&&
                    kernel.thread().kthread!=thread.kthread&&mem->load<uint8_t>(kernel.thread().pcr+0x18)==2;
                irq_sources.push_back(a[0]);return 0u;
            });
        call(0x1d5,{0x82001000,0x12345678});
        mem->store<uint32_t>(v,0xc0005400);mem->store<uint32_t>(v+4,5);
        ring.submit(2);
        check(ring.pump().state==GpuRing::State::idle&&irq_sources.empty(),
              "PM4 interrupt queued rather than run inside ring pump");
        auto completed=kernel.scheduler().wait([&]()->std::optional<uint32_t>{
            return std::count(irq_sources.begin(),irq_sources.end(),1)==2&&
                   std::find(irq_sources.begin(),irq_sources.end(),0)!=irq_sources.end()?std::optional<uint32_t>(0):std::nullopt;
        },GuestScheduler::Clock::now()+std::chrono::milliseconds(250));
        check(completed==0&&irq_context_ok,"two ordered PM4 IRQs and virtual vblank delivered at guest IRQL2");
        call(0x1d5,{0,0});kernel.scheduler().yield();
        auto sentinel=mem->load<uint32_t>(v);
        mem->store<uint32_t>(params+12,31);
        c.r3.u64=v;rejects([&]{kernel.dispatch(0x25b,c);},"reject swap with mismatched dimensions");
        check(mem->load<uint32_t>(v)==sentinel&&backend.presents()==2,
              "invalid VdSwap leaves output commands and presentation untouched");
        // Nonidentity scaler is an actual ordered native scanout transform.
        const uint32_t source_xy=8|(8u<<16),source_wh=16|(16u<<16);
        const uint32_t output_xy=120|(80u<<16),output_wh=480|(320u<<16);
        check(call(0x1c5,{source_xy,source_wh,output_xy,output_wh,wh,1,0,1,0,v+0x1400,8})==8&&
              !ring.scaler().active(),"nonidentity scaler emits ordered source crop and destination rectangle");
        auto at=ring.write_pointer();
        auto push=[&](uint32_t word){mem->store<uint32_t>(v+at*4,word);at=(at+1)%128;};
        for(unsigned i=0;i<8;++i)push(mem->load<uint32_t>(v+0x1400+4*i));
        auto swap=ring.swap_commands(fetch,v+0x2000,6,0,32,32);
        for(auto word:swap)push(word);
        ring.submit(at);
        check(ring.pump().state==GpuRing::State::idle&&ring.scaler().active()&&backend.presents()==3&&
              backend.last_presented()->width==width&&backend.last_presented()->height==height,
              "scaler and swap retire in command order at native 544p");
        auto scaled=backend.last_presented();
        auto pixel=[&](unsigned x,unsigned y){return scaled->rgba[size_t(y)*width+x];};
        auto center=pixel(360,240);
        check(pixel(0,0)==0xff000000u&&pixel(700,400)==0xff000000u&&
              (center&255)>90&&(center&255)<130&&((center>>8)&255)>90&&((center>>8)&255)<130,
              "scaler crop and destination preserve real guest pixels with black outside");
        if(argc==2){
            std::ofstream ppm(std::string(argv[1])+".m30-scaler.ppm",std::ios::binary);
            ppm<<"P6\n"<<width<<" "<<height<<"\n255\n";
            for(auto c:scaled->rgba){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
            check(bool(ppm),"native scaler reference image");
        }
        call(0x1dc,{});
        check(!ring.active(),"shutdown removes completed ring transport");
        // Full 544p render -> guest tiled resolve -> ordered swap, with
        // the exact captured image retained through the native interface.
        ReferenceTargetRenderer full_backend;EdramFixture fixture(full_backend);
        for(unsigned n=0;n<4;++n){fixture.render(n*.3f,true);fixture.present();}
        auto final=full_backend.snapshot(EdramFixture::big_target);
        check(fixture.bridge().presents()==4&&full_backend.presents()==4&&
              full_backend.last_presented()->rgba==final.rgba&&fixture.frontbuffer().rgba==final.rgba,
              "full 544p PM4 resolve and swap preserves composite across ring wraps");
        check(fixture.bridge().texture_decodes()==1&&fixture.bridge().resolved_texture_hits()==8,
              "full 544p scanout reuses captured texture without decode");
        if(argc==2){
            auto frame=texture_frame(full_backend.last_presented());
            auto pixels=reference_draw(frame);
            std::ofstream ppm(std::string(argv[1])+".swap.ppm",std::ios::binary);
            ppm<<"P6\n960 544\n255\n";
            for(auto p:pixels){char rgb[]={char(p),char(p>>8),char(p>>16)};ppm.write(rgb,3);}
            check(bool(ppm)&&pixels==final.rgba,"presented 544p image saved and matches guest scanout");
        }
    }
    {
        // M31: table-driven CP conformance. Independent register-bank
        // oracle, no game command lists, no title-dependent patches.
        auto mem=std::make_unique<GuestMemory>(256*1024);
        PhysicalArena physical(*mem);GpuRing ring(*mem,physical);
        uint32_t v=physical.allocate(0x10000,4,0,0xffffffff,4096),p=physical.physical_address(v);
        ring.initialize(p,5);ring.enable_writeback(p+0x1000,2);
        uint32_t at=0;
        auto emit=[&](std::initializer_list<uint32_t> words){
            for(auto word:words){mem->store<uint32_t>(v+4*at,word);at=(at+1)%64;}
            ring.submit(at);
        };
        auto r=[&](uint32_t reg){
            uint64_t data=0;
            if(!ring.mmio_read(GpuRing::mmio_base+4*reg,4,data))throw std::runtime_error("CP read");
            return uint32_t(data);
        };
        auto drain=[&]{return ring.pump().state==GpuRing::State::idle&&ring.read_pointer()==at&&mem->load<uint32_t>(v+0x1000)==at;};
        // Display-controller startup shape from the failure, but finish the
        // truncated log with an independently authored lock operation.
        emit({0xc0022100,0x1841,0xfffff8ff,0,
              0x00001930,0,0x00001844,0x1fcc0000,
              0x00001838,1});
        check(drain()&&r(0x1841)==0&&r(0x1930)==0&&r(0x1844)==0x1fcc0000&&r(0x1838)==1,
              "M31 display-control sequence retires on reset register bank");
        uint32_t uninitialized=0;
        check(!ring.read_register(0x1842,uninitialized)&&r(0x1842)==0,
              "M31 CP register reset is distinct from explicit renderer state");
        ring.initialize(p,5);ring.enable_writeback(p+0x1000,2);at=0;
        // Sweep every ordinary 13-bit REG_RMW destination and every
        // immediate/register source combination; side-effect registers
        // and dynamic status are covered separately by focused tests.
        constexpr uint32_t maskreg=0x17fe,orreg=0x17ff;
        constexpr uint32_t and_mask=0xa55a3cc3,or_mask=0x12004801;
        emit({maskreg,and_mask,orreg,or_mask});bool rmw_ok=drain();uint32_t cases=0;
        for(uint32_t reg=0;reg<0x2000;++reg){
            if((reg>=0x1c0&&reg<=0x1c7)||reg==0x1dc||reg==0x1dd||
               (reg>=0x578&&reg<=0x57f)||reg==0xa31||reg==0x44b||
               reg==0xf00||reg==0xf01||reg==0x194c||reg==0x1951||reg==0x1961||
               reg==maskreg||reg==orreg)continue;
            // Reset-only RMW must succeed before a type-0 write.
            emit({0xc0022100,reg,0xffffffff,0x31415926});
            rmw_ok &= drain()&&r(reg)==0x31415926;++cases;
            for(uint32_t flags=0;flags<4;++flags){
                uint32_t initial=0xcafebabeu^(reg*0x10203u+flags*0x10001u);
                // Single-register type-0 header 0x8000 is nonzero even
                // for register index 0, unlike literal zero padding.
                emit({0x8000u|reg,initial,
                      0xc0022100,reg|(flags<<30),flags&2?maskreg:and_mask,flags&1?orreg:or_mask});
                rmw_ok &= drain()&&r(reg)==((initial&and_mask)|or_mask);++cases;
            }
        }
        std::cout<<"M31 register-bank differential cases="<<cases<<"\n";
        check(rmw_ok&&cases>40000,"M31 exhaustive reset and four-source RMW differential matrix");
        // Zero-filled command padding in all positions, including wrap.
        ring.initialize(p,5);ring.enable_writeback(p+0x1000,2);at=0;
        for(unsigned i=0;i<62;++i){emit({0});rmw_ok&=drain();}
        emit({0,0,0x00001844,0x12345000,0,0x80000000});
        check(rmw_ok&&drain()&&r(0x1844)==0x12345000,"M31 zero header padding never swallows next packet across wrap");
        // Compare all eight predicate functions against an independent
        // boolean oracle, multiple values, four endian encodings.
        bool comparisons=true;uint32_t compare_cases=0;
        constexpr uint32_t testword=0x12345678;
        constexpr uint32_t bigendian[]={0x78563412,0x56781234,0x12345678,0x34127856};
        for(unsigned endian=0;endian<4;++endian){
            auto address=(p+0x2000)|endian;
            emit({0xc0013d00,address,testword});
            comparisons &= drain()&&mem->load<uint32_t>(v+0x2000)==bigendian[endian];
            for(uint32_t ref:{0x12345677u,0x12345678u,0x12345679u}){
                const bool expected[]={false,testword<ref,testword<=ref,testword==ref,testword!=ref,testword>=ref,testword>ref,true};
                for(unsigned cmp=0;cmp<8;++cmp){
                    emit({0x00001850,0,
                          0xc0054500,0x10u|cmp,address,ref,0xffffffff,0x1850,0xabcdef});
                    comparisons &= drain()&&r(0x1850)==(expected[cmp]?0xabcdefu:0u);++compare_cases;
                }
            }
            // WAIT reads the identical endian-decoded value.
            emit({0xc0043c00,0x13,address,testword,0xffffffff,0});
            comparisons &= drain();
        }
        std::cout<<"M31 compare/endianness cases="<<compare_cases<<"\n";
        check(comparisons&&compare_cases==96,"M31 conditional write and WAIT all memory endian modes and comparisons");
        // Fresh register-backed operand reads in REG_TO_MEM / COND_WRITE.
        emit({0xc0013e00,0x1860,(p+0x2100)|2,
              0xc0054500,3,0x1861,0,0xffffffff,0x1862,123,
              0xc0043c00,3,0x1863,0,0xffffffff,0});
        check(drain()&&mem->load<uint32_t>(v+0x2100)==0&&r(0x1862)==123,
              "M31 all register-reading packet families handle reset operands");
        struct Sink final:GpuRing::DrawSink{
            bool done=false;
            bool draw(const GpuRing&,const GpuRing::DrawPacket&)override{return false;}
            bool complete()const noexcept override{return done;}
        } sink;
        ring.set_draw_sink(&sink);
        bool barriers=true;
        for(uint32_t event:{2u,3u,4u,20u,27u}){
            sink.done=false;uint32_t start=at;
            mem->store<uint32_t>(v+0x2200,0);
            emit({0xc0025800,event,(p+0x2200)|2,0xaabb0000|event});
            barriers &= ring.pump().state==GpuRing::State::blocked&&ring.read_pointer()==start&&mem->load<uint32_t>(v+0x2200)==0;
            sink.done=true;
            barriers &= drain()&&r(0x21f9)==event&&mem->load<uint32_t>(v+0x2200)==(0xaabb0000|event);
        }
        check(barriers,"M31 all documented shader/cache/fetch timestamp events retire in order");
        sink.done=false;uint32_t start=at;
        emit({0xc0013d00,(p+0x2204)|2,0x87654321,0xc0002600,0x12345678});
        check(ring.pump().state==GpuRing::State::blocked&&ring.read_pointer()==start&&mem->load<uint32_t>(v+0x2204)==0,
              "M31 memory fence cannot publish ahead of pending renderer work");
        sink.done=true;
        check(drain()&&mem->load<uint32_t>(v+0x2204)==0x87654321,
              "M31 WAIT_FOR_IDLE accepts opaque control word and retires");
        // Fake monotonic clock, no guest interrupt callback. A real
        // producer-independent hardware wait must release at the blank.
        uint64_t microseconds=100000;
        ring.set_display_clock([&]{return microseconds;});
        emit({0xc0043c00,3,0x1951,1,1,0,
              0xc0025800,0x80000004,(p+0x2208)|2,0});
        start=ring.read_pointer();
        check(ring.pump().state==GpuRing::State::blocked&&ring.read_pointer()==start&&r(0x1951)==0,
              "M31 display wait genuinely blocks before monotonic vblank");
        microseconds+=16667;
        check(drain()&&r(0x1951)==1&&mem->load<uint32_t>(v+0x2208)==1,
              "M31 independent 60Hz clock releases display WAIT without guest IRQ");
        // ISR assertion does not introduce duplicate clock increments.
        ring.set_vblank(true);ring.set_vblank(false);
        microseconds+=16667*3+2000;
        emit({0xc0025800,0x80000014,(p+0x2208)|2,0});
        check(drain()&&r(0x1951)==0&&mem->load<uint32_t>(v+0x2208)==4,
              "M31 vblank counter advances with elapsed time, not scheduler activity");
        start=at;emit({0xc0022100,0x1c5,0,1});
        check(ring.pump().state==GpuRing::State::unsupported&&ring.read_pointer()==start,
              "M31 RMW cannot mutate ring transport pointer");
    }
    {
        using namespace render;
        auto mem=std::make_unique<GuestMemory>(256*1024);
        PhysicalArena physical(*mem);GpuRing ring(*mem,physical);
        uint32_t v=physical.allocate(0x10000,4,0,0xffffffff,4096),p=physical.physical_address(v);
        ring.initialize(p,5); // 64 dwords
        ring.enable_writeback(p+0x1000,2);
        uint32_t at=0;
        auto packet=[&](uint32_t op,std::initializer_list<uint32_t> args){
            mem->store<uint32_t>(v+4*(at++%64),0xc0000000u|((uint32_t(args.size())-1)<<16)|(op<<8));
            for(auto n:args)mem->store<uint32_t>(v+4*(at++%64),n);
            ring.submit(at%64);
        };
        auto read=[&](unsigned n){uint32_t value=0;if(!ring.read_register(n,value))throw std::runtime_error("GPU register missing");return value;};
        packet(0x2d,{0,0x12345678,0x88776655});
        packet(0x55,{0x2300,0x11223344});packet(0x56,{0x2301,0x99});
        mem->store<uint32_t>(v+0x2000,0x55aa1234);
        packet(0x2f,{p+0x2000,2u<<16,1});
        check(ring.pump().state==GpuRing::State::idle&&read(0x4000)==0x12345678&&read(0x4001)==0x88776655&&
              read(0x2300)==0x11223344&&read(0x2301)==0x99&&read(0x4900)==0x55aa1234,"typed, direct and memory-backed GPU constant writes");
        std::array<uint32_t,5> bulk{};
        ring.copy_shader_registers(0x4000,bulk.size(),bulk.data());
        check(bulk==std::array<uint32_t,5>{0x12345678,0x88776655,0,0,0},"M46 bulk shader registers preserve exact bits and reset values");
        rejects([&]{ring.copy_shader_registers(0x47ff,2,bulk.data());},"M46 bulk snapshot cannot cross shader register banks");
        packet(0x45,{3,0x2300,0x11223344,0xffffffff,0x2302,0xabcd});
        packet(0x45,{0x113,(p+0x2000)|2,0x55aa1234,0xffffffff,(p+0x2004)|2,0xface});
        check(ring.pump().state==GpuRing::State::idle&&read(0x2302)==0xabcd&&mem->load<uint32_t>(v+0x2004)==0xface,
              "conditional memory and register writes");
        packet(0x2b,{0,3,0x11,0x22,0x33});
        packet(0x2b,{1,3,0x44,0x55,0x66});
        check(ring.pump().state==GpuRing::State::idle&&ring.shader(0)->at(1)==0x22&&ring.shader(1)->at(2)==0x66,"immutable sequencer instruction memory");
        auto old=ring.shader(0);packet(0x2b,{0,3,0x11,0x22,0x33});ring.pump();
        check(ring.shader(0)==old,"identical shader upload preserves identity");
        packet(0x2b,{0,3,0x11,0x22,0x99});ring.pump();
        check(ring.shader(0)!=old&&old->at(2)==0x33,"changed shader upload retains old immutable snapshot");
        packet(0x2b,{0,3,0x11,0x22,0x33});ring.pump();
        check(ring.shader(0)==old,"A/B/A instruction upload reuses original immutable shader");
        // Ring cache is bounded; externally held snapshots remain valid.
        for(uint32_t i=0;i<33;++i){packet(0x2b,{0,3,0x11,0x22,0x100+i});ring.pump();}
        packet(0x2b,{0,3,0x11,0x22,0x33});ring.pump();
        check(ring.shader(0)!=old&&*ring.shader(0)==*old,"eviction preserves held snapshot and correct re-upload");
        struct Sink final:GpuRing::DrawSink{
            bool done=true;std::vector<uint32_t> data;
            bool present(const GpuRing&,uint32_t,uint32_t,uint32_t)override{return false;}
            bool draw(const GpuRing& r,const GpuRing::DrawPacket& d)override{data=r.indices(d);done=false;return true;}
            bool complete()const noexcept override{return done;}
        } sink;
        ring.set_draw_sink(&sink);
        // Replay the startup bin programming sequence from a real failure.
        // Then exercise both halves, combined writes, and predication across
        // ring wrap, budget yields and nested command lists.
        auto pred=[&](uint32_t op,std::initializer_list<uint32_t> args){
            const auto start=at%64;packet(op,args);
            auto h=mem->load<uint32_t>(v+4*start);
            mem->store<uint32_t>(v+4*start,h|1);
        };
        packet(0x60,{0xffffffff});packet(0x62,{0xffffffff});
        packet(0x61,{0});packet(0x63,{0});
        mem->store<uint32_t>(v+4*(at++%64),0x00022080);
        for(auto value:{0u,0x100010u,0x200020u})mem->store<uint32_t>(v+4*(at++%64),value);
        ring.submit(at%64);
        check(ring.pump().state==GpuRing::State::idle&&read(0x2080)==0&&read(0x2081)==0x100010&&read(0x2082)==0x200020,
              "startup four bin packets and subsequent type-0 register write");
        pred(0x55,{0x2303,0x5555});
        check(ring.pump().state==GpuRing::State::idle&&read(0x2303)==0x5555,"matching low bin executes predicated command");
        packet(0x60,{0});packet(0x61,{0x80000000});packet(0x63,{0x40000000});
        pred(0x55,{0x2303,0x9999});pred(0x7f,{0xdeadbeef});
        check(ring.pump().state==GpuRing::State::idle&&read(0x2303)==0x5555,
              "disjoint high/low bits suppress writes and unsupported predicated opcode");
        packet(0x63,{0x80000000});pred(0x55,{0x2303,0xaaaa});
        check(ring.pump().state==GpuRing::State::idle&&read(0x2303)==0xaaaa,"bit 63 selects a predicated command");
        packet(0x50,{0,1});packet(0x51,{1,0});pred(0x55,{0x2303,0xbbbb});
        check(ring.pump().state==GpuRing::State::idle&&read(0x2303)==0xaaaa,"combined bin words are high then low");
        packet(0x51,{0,1});pred(0x55,{0x2303,0xcccc});
        check(ring.pump(3).state==GpuRing::State::budget&&read(0x2303)==0xaaaa&&
              ring.pump().state==GpuRing::State::idle&&read(0x2303)==0xcccc,"bin state survives pump budget");
        // Child list changes predicate state; following parent packets see it.
        const uint32_t child[]={0xc0006200,0,0xc0015501,0x2303,0xdddd};
        for(size_t i=0;i<sizeof(child)/sizeof(child[0]);++i)mem->store<uint32_t>(v+0x2400+uint32_t(i)*4,child[i]);
        packet(0x3f,{p+0x2400,5});pred(0x55,{0x2303,0xeeee});
        check(ring.pump().state==GpuRing::State::idle&&read(0x2303)==0xcccc,"nested indirect state and false predicate persist into parent");
        packet(0x62,{1});pred(0x64,{GpuRing::swap_signature,p+0x4000,32,32});
        check(ring.pump().state==GpuRing::State::idle&&ring.presented_frames()==0,"predicated swap never acknowledges a fake presentation");
        auto bad=at%64;packet(0x60,{1,2});
        check(ring.pump().state==GpuRing::State::unsupported&&ring.read_pointer()==bad,"malformed bin count remains unconsumed");
        mem->store<uint32_t>(v+4*bad,0xc0011000);ring.pump();
        // State-only packets may retire while actual GPU work remains
        // pending, but the next completion event must still block.
        sink.done=false;packet(0x5e,{0});packet(0x3b,{0xffffffff});
        check(ring.pump().state==GpuRing::State::idle&&!sink.done,
              "context/invalidation do not drain immutable native snapshots");
        auto event_start=at%64;packet(0x46,{6});packet(0x5e,{0});
        check(ring.pump().state==GpuRing::State::blocked&&ring.read_pointer()==event_start,"cache flush waits for true retirement");
        sink.done=true;
        check(ring.pump().state==GpuRing::State::idle&&read(0x21f9)==6,"cache flush completes and context update retires");
        bad=at%64;packet(0x46,{21});
        check(ring.pump().state==GpuRing::State::unsupported&&ring.read_pointer()==bad&&read(0x21f9)==6,
              "sample-count event cannot fabricate query result");
        mem->store<uint32_t>(v+4*bad,0xc0001000);ring.pump();
        struct SnapshotSink final:GpuRing::DrawSink{
            bool ready=false;unsigned events=0,swaps=0,coherences=0;
            bool draw(const GpuRing&,const GpuRing::DrawPacket&)override{return false;}
            bool complete()const noexcept override{return ready;}
            bool address_free_event(uint32_t)override{++events;return true;}
            bool coherence_event()override{++coherences;return true;}
            bool prepare_present()override{++swaps;return true;}
            bool present(const GpuRing&,uint32_t,uint32_t,uint32_t)override{return true;}
        } snapshots;
        ring.set_draw_sink(&snapshots);
        packet(0x46,{6});packet(0x46,{22});
        check(ring.pump().state==GpuRing::State::idle&&snapshots.events==2&&!snapshots.ready&&read(0x21f9)==22,
              "snapshot sink batches address-free events without fake completion");
        packet(0x21,{0xa31,0xffffffff,0});packet(0x3c,{3,0xa31,0,0x80000000,0});
        check(ring.pump().state==GpuRing::State::idle&&snapshots.coherences==1&&!snapshots.ready,
              "snapshot cache coherence requires logical order, not unrelated GPU completion");
        packet(0x64,{GpuRing::swap_signature,p+0x4000,32,32});
        check(ring.pump().state==GpuRing::State::idle&&snapshots.swaps==1&&!snapshots.ready,
              "source-scoped swap retires logical presentation without unrelated GPU completion");
        const auto fence=at%64;packet(0x26,{0});
        check(ring.pump().state==GpuRing::State::blocked&&ring.read_pointer()==fence,
              "explicit wait remains a real fence after address-free events");
        snapshots.ready=true;
        check(ring.pump().state==GpuRing::State::idle,"explicit fence retires only on completion");
        ring.set_draw_sink(&sink);
        ring.initialize(p,5);at=0;ring.enable_writeback(p+0x1000,2);
        pred(0x55,{0x2303,0x1234});
        check(ring.pump().state==GpuRing::State::idle&&read(0x2303)==0x1234,"reset restores default low-bit bin state");
        // Re-upload shaders after resetting the ring.
        packet(0x2b,{0,3,0x11,0x22,0x33});packet(0x2b,{1,3,0x44,0x55,0x66});ring.pump();
        mem->store<uint32_t>(v+0x2200,0x00020001);
        mem->store<uint32_t>(v+0x2204,0x00040003);
        packet(0x22,{0,(4u<<16)|6u,p+0x2200,4u|(2u<<30)});
        check(ring.pump().state==GpuRing::State::idle&&sink.data==std::vector<uint32_t>({1,2,3,4}),
              "DMA U16 8-in-32 byte exchange and draw sink dispatch");
        rejects([&]{ring.initialize(p,5);},"ring reset cannot discard accepted unretired work");
        // M63: model draw reproducer, odd-sized BE16 triangle strip,
        // base at the upper halfword, exactly at a mapped page end.
        sink.done=true;
        std::vector<uint32_t> strip;
        for(unsigned i=0;i<473;++i){
            uint16_t index=uint16_t((i*19+7)%311);strip.push_back(index);
            mem->store<uint16_t>(v+0x3000-946+i*2,index);
        }
        packet(0x22,{0,(473u<<16)|6u,p+0x3000-946,473u|(1u<<30)});
        check(ring.pump().state==GpuRing::State::idle&&sink.data==strip,
              "M63 odd U16 upper-halfword mesh DMA exact index strip");
        auto rptr=ring.read_pointer();
        packet(0x58,{3,(p+0x2008)|2,0xabcdef12});
        check(ring.pump().state==GpuRing::State::blocked&&ring.read_pointer()==rptr&&mem->load<uint32_t>(v+0x2008)==0,
              "shader completion event cannot acknowledge unretired draw");
        sink.done=true;
        check(ring.pump().state==GpuRing::State::idle&&mem->load<uint32_t>(v+0x2008)==0xabcdef12&&read(0x21f9)==3,
              "retired draw publishes real shader event writeback");
        sink.done=false;rptr=ring.read_pointer();const auto prior_frames=ring.presented_frames();
        packet(0x64,{GpuRing::swap_signature,p+0x4000,32,32});
        check(ring.pump().state==GpuRing::State::blocked&&ring.read_pointer()==rptr&&ring.presented_frames()==prior_frames,
              "swap cannot retire before prior work completes");
        sink.done=true;
        check(ring.pump().state==GpuRing::State::unsupported&&ring.read_pointer()==rptr&&ring.presented_frames()==prior_frames,
              "backend refusal never acknowledges swap or increments presented frames");
        // Replace the unconsumed rejected command in the synthetic fixture.
        mem->store<uint32_t>(v+4*rptr,0xc0031000);
        check(ring.pump().state==GpuRing::State::idle,"ring resumes after rejected fixture packet is replaced");
        // BC1 tiled base level (5x5 spans four blocks). R5G6B5 raw
        // interpretation and descriptor swizzle verified independently.
        TextureFetch f{};f.physical=p+0x4000;f.width=5;f.height=5;f.pitch=32;f.format=TextureFormat::bc1;f.tiled=true;f.swizzle=0x688;
        for(unsigned y=0;y<2;++y)for(unsigned x=0;x<2;++x){
            uint8_t block[8]={0x00,0xf8,0,0,0,0,0,0};
            mem->write(v+0x4000+xenos_tiled_offset(x,y,32,8),block,8);
        }
        auto tex=read_texture(ring,f);
        check(tex.rgba.size()==25&&std::all_of(tex.rgba.begin(),tex.rgba.end(),[](uint32_t c){return c==0xff0000ff;}),
              "tiled BC1 decode handles partial terminal blocks");
        f.format=TextureFormat::rgb565_be;f.tiled=false;f.width=2;f.height=1;f.pitch=32;f.swizzle=0xa88;
        uint8_t red[4]={0x1f,0,0x00,0xf8};mem->write(v+0x4000,red,4);
        auto rgb=read_texture(ring,f);
        check(rgb.rgba[0]==0xff0000ff&&rgb.rgba[1]==0xffff0000,"Xenos RGB565 low red and constant-one swizzle");
        // Fast RGBA8 path must preserve partial 4-pixel tails and macro
        // boundaries under every GPU byte permutation and both layouts.
        bool rgba_exact=true;
        f.format=TextureFormat::rgba8;f.width=37;f.height=35;f.pitch=64;f.swizzle=0x688;
        constexpr unsigned lanes[]={0,1,3,2};
        std::vector<uint32_t> expected_rgba(size_t(f.width)*f.height);
        for(unsigned y=0;y<f.height;++y)for(unsigned x=0;x<f.width;++x)
            expected_rgba[y*f.width+x]=0x80000000u|((x*7+y*3)&255)|(((y*11+x)&255)<<8)|(((x*13+y*5)&255)<<16);
        for(bool tiled:{false,true})for(unsigned endian=0;endian<4;++endian){
            f.tiled=tiled;f.endian=endian;
            std::vector<uint8_t> storage(texture_extent(f),0xa5);
            for(unsigned y=0;y<f.height;++y)for(unsigned x=0;x<f.width;++x){
                uint32_t offset=tiled?xenos_tiled_offset(x,y,64,4):y*256+x*4;
                auto color=expected_rgba[y*f.width+x];
                for(unsigned c=0;c<4;++c)storage[(offset+c)^lanes[endian]]=uint8_t(color>>(8*c));
            }
            mem->write(v+0x4000,storage.data(),storage.size());
            rgba_exact&=read_texture(ring,f).rgba==expected_rgba;
            for(unsigned swizzle:{0x60au,0xa88u,0xa0au,0x104u}){
                f.swizzle=swizzle;auto got=read_texture(ring,f);
                for(size_t n=0;n<got.rgba.size();++n)rgba_exact&=got.rgba[n]==swizzle_rgba8(expected_rgba[n],uint16_t(swizzle));
            }
            f.swizzle=0x688;
        }
        check(rgba_exact,"direct RGBA8 decode all endian modes, odd tails, linear/tiled macro boundaries");
        // Nonuniform R8/RG8 across odd tails, macro boundaries and
        // endian permutations, including arbitrary descriptor swizzles.
        bool planes_exact=true;
        for(auto fmt:{TextureFormat::r8,TextureFormat::rg8})for(bool tiled:{false,true})
        for(unsigned endian=0;endian<4;++endian)for(unsigned swizzle:{0x688u,0xb20u,0x104u}){
            f.format=fmt;f.width=37;f.height=35;f.pitch=64;f.tiled=tiled;f.endian=endian;f.swizzle=swizzle;
            auto unit=texture_unit(fmt);
            std::vector<uint8_t> storage(texture_extent(f),0x35);
            std::vector<uint32_t> want(size_t(f.width)*f.height);
            for(unsigned y=0;y<f.height;++y)for(unsigned x=0;x<f.width;++x){
                const auto a=(7*x+3*y)&255,b=unit==1?a:(19*x+11*y)&255;
                uint32_t at=tiled?xenos_tiled_offset(x,y,64,unit):y*256+x*unit;
                storage[at^lanes[endian]]=uint8_t(a);
                if(unit==2)storage[(at+1)^lanes[endian]]=uint8_t(b);
                unsigned channel[]={a,b,b,b,0,255};uint32_t value=0;
                for(unsigned c=0;c<4;++c)value|=channel[(swizzle>>(c*3))&7]<<(c*8);
                want[y*f.width+x]=value;
            }
            mem->write(v+0x4000,storage.data(),storage.size());
            planes_exact&=read_texture(ring,f).rgba==want;
        }
        check(planes_exact,"M46 fused R8/RG8 plane decode matches independent lane mapping");
        // Compact ingestion must retain exact pixels without expanding
        // a plane or BC stream until the CPU explicitly reads it.
        bool compact_exact=true,padding_exact=true;
        certify_compact_profiles((1u<<unsigned(CompactProfile::count))-1);
        for(auto fmt:{TextureFormat::r8,TextureFormat::rg8,TextureFormat::bc1,TextureFormat::bc2,TextureFormat::bc3})
        for(bool tiled:{false,true})for(unsigned endian=0;endian<4;++endian)
        for(bool packed:{false,true}){
            f.format=fmt;f.width=fmt>=TextureFormat::bc1?32:37;f.height=fmt>=TextureFormat::bc1?16:15;
            f.pitch=64;f.tiled=tiled;f.endian=endian;f.packed=packed;f.force_bc_alpha=false;
            f.swizzle=0x688u;
            // RG00: 0,1,4,4.
            if(fmt==TextureFormat::rg8)f.swizzle=0x908u;
            std::vector<uint8_t> storage(texture_extent(f));
            for(unsigned n=0;n<storage.size();++n)storage[n]=uint8_t((n*131u+n/7u)^0x5a);
            mem->write(v+0x4000,storage.data(),storage.size());
            auto image=read_texture_for_gpu(ring,f);auto payload=compact_texture(*image);
            compact_exact&=bool(payload)&&!image->cpu_resident();
            if(payload)compact_exact&=payload->bytes.size()<image->pixel_count()*4;
            NativeTextureViews views;auto view=views.get(image,0x60a);
            compact_exact&=view&&!view->cpu_resident()&&!image->cpu_resident();
            auto eager=read_texture(ring,f);compact_exact&=image->pixels()==eager.rgba&&image->cpu_resident();
            // A renderer must pin payload bytes across asynchronous GPU
            // consumption, independently of the image's lazy callback.
            compact_exact&=payload&&!payload->bytes.empty()&&!compact_texture(*image);
            if(view)for(size_t n=0;n<eager.rgba.size();++n)compact_exact&=view->pixels()[n]==swizzle_rgba8(eager.rgba[n],0x60a);
            auto copy=storage;copy[copy.size()-1]^=0xff;
            // Compare to the independently decoded image, not merely the raw bytes.
            mem->write(v+0x4000,copy.data(),copy.size());
            auto other=read_texture(ring,f);
            padding_exact&=texture_bytes_equal(f,storage.data(),copy.data(),copy.size())==(other.rgba==eager.rgba);
        }
        // Verify all representable component permutations, including
        // rejection of unsupported physical formats.
        certify_compact_profiles(0);
        check(compact_exact,"M59 compact plane/BC endian/tile/packed parity and lazy ownership");
        check(padding_exact,"M59 padding-only cache comparison");
        // Packed base-level offsets in pixels (RGBA) or 4x4 blocks
        // (BC2). Unused bytes deliberately contain a distinct color.
        bool packed_base=true;
        for(bool tiled:{false,true})for(bool wide:{false,true})for(auto format:{TextureFormat::rgba8,TextureFormat::bc2}){
            f.format=format;f.packed=true;f.force_bc_alpha=false;
            f.width=wide?33:8;f.height=wide?8:13;f.pitch=64;f.tiled=tiled;f.endian=0;f.swizzle=0x688;
            const unsigned bw=format==TextureFormat::bc2?4:1,unit=texture_unit(format);
            const unsigned ox=wide?0:16/bw,oy=wide?16/bw:0;
            const unsigned pitch=wide&&bw==1?64:(bw==1?64:32),row=pitch*unit;
            std::vector<uint8_t> src(texture_extent(f),0);
            for(unsigned y=0;y<(f.height+bw-1)/bw;++y)for(unsigned x=0;x<(f.width+bw-1)/bw;++x){
                auto at=tiled?xenos_tiled_offset(x+ox,y+oy,pitch,unit):(y+oy)*row+(x+ox)*unit;
                if(format==TextureFormat::rgba8){src[at]=0xff;src[at+3]=0xff;}
                else {for(unsigned k=0;k<8;++k)src[at+k]=0x77;src[at+9]=0xf8;}
            }
            mem->write(v+0x4000,src.data(),src.size());
            const auto px=read_texture(ring,f);
            const uint32_t expected=format==TextureFormat::rgba8?0xff0000ff:0x770000ff;
            packed_base&=std::all_of(px.rgba.begin(),px.rgba.end(),[&](uint32_t c){return c==expected;});
            if(format==TextureFormat::bc2){
                f.force_bc_alpha=true;auto forced=read_texture(ring,f);
                packed_base&=std::all_of(forced.rgba.begin(),forced.rgba.end(),[](uint32_t c){return c==0xff0000ff;});
            }
        }
        check(packed_base,"packed base mip offsets, BC2 linear block pitch and forced alpha");
        // Visually distinct BC2 blocks at their packed-tail position.
        // An unoffset or incorrect-pitch decoder reads the poisoned
        // unused region and fails the complete expected-pixel comparison.
        f.format=TextureFormat::bc2;f.packed=true;f.force_bc_alpha=false;
        f.width=f.height=16;f.pitch=32;f.tiled=false;f.endian=0;f.swizzle=0x688;
        std::vector<uint8_t> packed_pixels(texture_extent(f),0);
        constexpr uint16_t endpoints[]={0xf800,0x07e0,0x001f,0xffff};
        constexpr uint32_t expected_pixels[]={0xff0000ff,0xff00ff00,0xffff0000,0xffffffff};
        for(unsigned y=0;y<4;++y)for(unsigned x=0;x<4;++x){
            auto at=y*512+(x+4)*16;
            std::fill_n(packed_pixels.data()+at,8,uint8_t(0xff));
            auto color=endpoints[(x+y)%4];
            packed_pixels[at+8]=uint8_t(color);packed_pixels[at+9]=uint8_t(color>>8);
        }
        mem->write(v+0x4000,packed_pixels.data(),packed_pixels.size());
        auto pattern=read_texture(ring,f);bool pattern_ok=true;
        for(unsigned y=0;y<16;++y)for(unsigned x=0;x<16;++x)
            pattern_ok&=pattern.rgba[y*16+x]==expected_pixels[(x/4+y/4)%4];
        check(pattern_ok,"packed BC2 base reads all four distinct colors with corrected block pitch");
        if(argc==2){
            auto image=reference_draw(texture_frame(std::move(pattern)),320,320);
            std::ofstream ppm(std::string(argv[1])+".m32-packed-bc2.ppm",std::ios::binary);
            ppm<<"P6\n320 320\n255\n";
            for(auto c:image){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
            check(bool(ppm),"M32 packed BC2 reference image");
        }
        f.packed=false;f.force_bc_alpha=false;
        // Packed texel formats, with independently specified color endpoints.
        struct PackedCase {TextureFormat format;uint32_t raw,rgba;};
        constexpr PackedCase formats[]={
            {TextureFormat::r8,0x71,0x71717171},{TextureFormat::rg8,0x4281,0x42424281},
            {TextureFormat::rgba1555,0x801f,0xff0000ff},{TextureFormat::rgba4444,0x593e,0x559933ee},
            {TextureFormat::rgb10a2,0x800003ff,0xaa0000ff}};
        for(const auto& c:formats){
            f.format=c.format;f.width=37;f.height=35;f.pitch=64;f.swizzle=0x688;
            bool exact=true;auto unit=texture_unit(f.format);
            for(bool tiled:{false,true})for(unsigned endian=0;endian<4;++endian){
                f.tiled=tiled;f.endian=endian;std::vector<uint8_t> src(texture_extent(f),0);
                for(unsigned y=0;y<f.height;++y)for(unsigned x=0;x<f.width;++x){
                    uint32_t at=tiled?xenos_tiled_offset(x,y,64,unit):y*256+x*unit;
                    for(unsigned j=0;j<unit;++j)src[(at+j)^lanes[endian]]=uint8_t(c.raw>>(8*j));
                }
                mem->write(v+0x4000,src.data(),src.size());
                auto dst=read_texture(ring,f);
                exact&=std::all_of(dst.rgba.begin(),dst.rgba.end(),[&](uint32_t px){return px==c.rgba;});
            }
            check(exact,"packed texture channels and all endian/tile layouts");
        }
        rejects([&]{(void)ring.physical_write(p+0x1000,4);},"GPU resolve writeback overlap refused");
        rejects([&]{(void)ring.physical_write(p,4);},"GPU resolve primary ring overlap refused");
        rptr=ring.read_pointer();packet(0x2d,{(2u<<16)|7u,1,2});
        check(ring.pump().state==GpuRing::State::unsupported&&ring.read_pointer()==rptr,"constant write crossing register bank is rejected atomically");
    }
    {
        using namespace render;
        auto f=clear_frame(0xff178ac1);
        f.draws[0].viewport=Viewport{160,160,-120,120,1,0};
        f.draws[0].scissor=Scissor{0,0,320,240};
        check(fully_overwrites_target(f,320,240),"M38 explicit full viewport/scissor proves full native coverage");
        f.draws[0].viewport=Viewport{100,160.5f,-80,120.5f,1,0};
        f.draws[0].scissor=Scissor{40,35,220,190};
        ReferenceSurface fast,oracle;
        reference_submit(clear_frame(0xff165432),fast,320,240,false,true);
        fast.writes.assign(fast.writes.size(),0);oracle=fast;
        reference_submit(f,fast,320,240,true,true);
        auto triangles=f;
        Draw second=triangles.draws[0];triangles.draws[0].count=3;second.first=3;second.count=3;
        triangles.draws.push_back(second);
        reference_submit(triangles,oracle,320,240,true,true);
        check(fast.color.rgba==oracle.color.rgba&&fast.writes==oracle.writes,"M38 half-pixel rectangular fill matches triangle coverage");
        f.draws[0].material=Material::texture;f.texture={1,1,{0xffffffff}};f.draws[0].depth_write=true;
        f.draws[0].stencil_front=f.draws[0].stencil_back={Depth::always,StencilOp::keep,StencilOp::keep,StencilOp::replace,0x5a,255,0xf0};
        triangles=f;second=triangles.draws[0];triangles.draws[0].count=3;second.first=3;second.count=3;triangles.draws.push_back(second);
        reference_submit(clear_frame(0xff165432),fast,320,240,false,true);
        fast.writes.assign(fast.writes.size(),0);oracle=fast;
        reference_submit(f,fast,320,240,true,true,true,true);reference_submit(triangles,oracle,320,240,true,true,true,true);
        float error=0;for(size_t i=0;i<fast.depth.size();++i)error=std::max(error,std::abs(fast.depth[i]-oracle.depth[i]));
        check(error<=1e-6f&&fast.stencil==oracle.stencil&&fast.writes==oracle.writes,"M38 bulk rectangular metadata preserves depth and stencil coverage");
    }
    {
        using namespace render;
        Draw d{0,6,Material::color,Blend::opaque,true};d.depth=Depth::always;
        check(native_writes_depth(d)&&!native_reads_depth(d)&&native_needs_depth(d),"M40 unconditional depth write cannot consume old depth");
        d.stencil_front.test=Depth::equal;
        check(native_reads_depth(d),"M40 stencil comparison still requires preserved depth/stencil");
        Texture tex{32,32,std::vector<uint32_t>(1024)};
        for(unsigned i=0;i<tex.rgba.size();++i)tex.rgba[i]=0xff000000u|(i*0x1723u&0xffffffu);
        auto frame=texture_frame(tex);frame.textures.push_back(std::make_shared<const Texture>(tex));
        auto& draw=frame.draws[0];draw.clip_position=true;draw.texture_combine=TextureCombine::multiply;
        draw.second_texture_slot=1;draw.filter=draw.second_filter=Filter::linear;
        for(auto& v:frame.vertices)v.float_rgba={v.u,v.v,v.u,v.v};
        auto point=draw;
        check(native_point_lattice(frame,point,32,32)&&point.filter==Filter::point&&point.second_filter==Filter::point,
            "M40 texel-center lattice replaces two truly aligned bilinear queries with native point queries");
        Frame converted=frame;converted.draws[0]=point;
        auto want=reference_draw(frame,32,32),got=reference_draw(converted,32,32);
        bool same=true;for(size_t i=0;i<want.size();++i)for(unsigned c=0;c<4;++c)
            same&=std::abs(int((want[i]>>(8*c))&255)-int((got[i]>>(8*c))&255))<=1;
        check(same,"M40 center-aligned filtering parity");
        for(auto& v:frame.vertices)v.float_rgba[2]+=.25f/32;
        point=draw;
        check(!native_point_lattice(frame,point,32,32)&&point.filter==Filter::linear,
            "M40 fractional-phase linear query retains exact fallback");
        frame.vertices[2].w=2;
        check(!native_point_lattice(frame,point,32,32),"M40 varying-W lattice declined");
    }
    // Generic programmable pipeline: independently authored shaders exercising
    // paired ALU and scalar predicate, two interpolators, multiple samplers,
    // immutable vertex and texture data, clip W, and alpha rejection.
    {
        using namespace render;
        auto shader=[](std::initializer_list<uint32_t> words){
            return std::make_shared<const std::vector<uint32_t>>(words);
        };
        constexpr uint32_t retain=50u<<26,mask=15u<<16,write_export=1u<<15,maxv=2u<<24;
        // Three EXEC clauses: add and set predicate; execute multiply
        // only if predicate false; export. No title shader words.
        auto ps=shader({
            2u|(1u<<12),0x1000u|((3u|(1u<<12))<<16),0x50000000u,
            4u|(1u<<12),0x2000u,0,
            2u|mask|(27u<<26),0,(1u<<8)|(1u<<31),
            2u|mask|retain,0,(2u<<16)|(1u<<8)|(1u<<24)|(3u<<30),
            write_export|mask|retain,0,(2u<<16)|(2u<<8)|maxv|(3u<<30)});
        std::string error;
        auto program=decode_program(ps,false,error);
        check(program&&program->ops.size()==3&&program->clauses.size()==3,"generic ALU/control flow decoder");
        auto constant_program=decode_program(shader({1u|(1u<<12),0x2000u,0,
            write_export|mask|retain,0,maxv}),false,error);
        auto varying_program=decode_program(shader({1u|(1u<<12),0x2000u,0,
            write_export|mask|retain,0,maxv|(3u<<30)}),false,error);
        check(constant_program&&constant_program->input_read_mask==0&&varying_program&&
              varying_program->input_read_mask==1,"pixel register dependency analysis distinguishes constant/varying exports");
        // Predicated fetch and dynamic predicated clause: both preserve
        // the prior destination and must not invoke a disabled resource.
        for(bool clause_guard:{false,true}){
            ShaderProgram guard;guard.input_read_mask=1;guard.texture_mask=1;
            guard.ops={{2u|mask|retain,0,maxv,false},
                {29u<<26,0,1u<<29,false},
                {1u|(2u<<12)|(1u<<19)|(1u<<28),0x0002f688u|(clause_guard?0u:1u<<31),
                    0x4000u|(clause_guard?0u:1u<<31),true},
                {write_export|mask|retain,0,(2u<<16)|(2u<<8)|maxv|(3u<<30),false}};
            if(clause_guard)guard.clauses={{0,2,0,0,false},{2,1,0,6,false},{3,1,0,0,true}};
            else guard.clauses={{0,4,0,0,true}};
            ShaderUniforms uniforms{};uniforms.values[0]={.2f,.3f,.4f,.5f};
            auto plan=prepare_fragment(guard,uniforms);
            check(plan&&plan->fetches.size()==1&&plan->fetches[0].guard!=UINT16_MAX,"M39 dynamic predicate/conditional clause compiles to a guarded fetch");
            if(plan){
                unsigned calls=0;
                ShaderBindings bindings{&uniforms,&calls,nullptr,[](const void* ctx,unsigned,float,float,int,int,bool,float,float){
                    ++*const_cast<unsigned*>(static_cast<const unsigned*>(ctx));return ShaderVec{.6f,.7f,.8f,.9f};}};
                ShaderVaryings input{};std::vector<float> scratch;
                for(float w:{-1.f,1.f}){
                    input[0][3]=w;calls=0;auto want=execute_program(guard,bindings,0,&input);
                    unsigned expected=calls;calls=0;
                    auto got=plan->evaluate(bindings,input,scratch);
                    check(got==want.color&&calls==expected&&calls==unsigned(w>0),"M39 disabled dynamic fetch skipped; prior lane and output preserved");
                }
            }
        }
        // A conditional end with an initially undefined export and a
        // guarded subsequent texture read: both control-flow paths must
        // export and only the surviving path may access the resource.
        {
            ShaderProgram guard;guard.input_read_mask=1;guard.texture_mask=1;
            guard.ops={{29u<<26,0,1u<<29,false},
                {write_export|mask|retain,0,maxv,false},
                {1u|(2u<<12)|(1u<<19)|(1u<<28),0x0002f688u,0x4000u,true},
                {write_export|mask|retain,0,(2u<<16)|(2u<<8)|maxv|(3u<<30),false}};
            guard.clauses={{0,1,0,0,false},{1,1,0,6,true},{2,2,0,0,true}};
            ShaderUniforms uniforms{};uniforms.values[0]={.2f,.3f,.4f,.5f};
            auto plan=prepare_fragment(guard,uniforms);
            check(plan&&plan->color_mask==15&&plan->possible_color_mask==15,
                "M40 complementary conditional exports are guaranteed");
            unsigned calls=0;
            ShaderBindings bindings{&uniforms,&calls,nullptr,[](const void* ctx,unsigned,float,float,int,int,bool,float,float){
                ++*const_cast<unsigned*>(static_cast<const unsigned*>(ctx));return ShaderVec{.6f,.7f,.8f,.9f};}};
            std::vector<float> scratch;ShaderVaryings in{};
            if(plan)for(float w:{-1.f,1.f}){
                in[0][3]=w;calls=0;auto want=execute_program(guard,bindings,0,&in);
                unsigned expected=calls;calls=0;uint8_t exported=0;
                auto got=plan->evaluate(bindings,in,scratch,nullptr,&exported);
                check(got==want.color&&exported==want.color_mask&&expected==calls&&calls==unsigned(w<0),
                    "M40 conditional end preserves exports and skips later fetches");
            }
            guard.clauses.pop_back();
            plan=prepare_fragment(guard,uniforms);
            check(plan&&plan->color_mask==0&&plan->possible_color_mask==15,
                "M40 conditional-only output retains dynamic export mask");
            if(plan)for(float w:{-1.f,1.f}){
                in[0][3]=w;auto want=execute_program(guard,bindings,0,&in);
                uint8_t exported=0;auto got=plan->evaluate(bindings,in,scratch,nullptr,&exported);
                check(got==want.color&&exported==want.color_mask,"M40 conditional export mask matches scalar oracle");
            }
        }
        {
            ShaderProgram branches;branches.texture_mask=7;
            branches.ops={{1u|(0u<<20),0,0,true},{1u|(1u<<20),0,0,true},{1u|(2u<<20),0,0,true}};
            branches.clauses={{0,1,0,5,true},{1,1,0,2,false},{2,1,0,0,true}};
            ShaderUniforms u{};
            check(active_texture_mask(branches,u)==6,"M41 untaken uniform branch needs no texture; dynamic branch retained");
            u.booleans[0]=1;
            check(active_texture_mask(branches,u)==1,"M41 uniform conditional end excludes unreachable texture descriptors");
        }
        if(varying_program){
            auto f=clear_frame(0xff191919);auto p=std::make_shared<ProgrammableDraw>();
            p->pixel=varying_program;p->varying_mask=1;p->first_vertex=uint32_t(f.vertices.size());
            const ShaderVec positions[]={{-1,1,.3f,1},{1,1,.3f,1},{2,-2,.6f,2},{-1,-1,.3f,1}};
            const ShaderVec colors[]={{.13f,.81f,.29f,1.f},{.93f,.19f,.4f,.74f},{.31f,.46f,.89f,.61f},{.22f,.67f,.39f,.84f}};
            for(unsigned j=0;j<4;++j){ShaderVertex v{positions[j],{}};v.varying[0]=colors[j];p->vertices.push_back(v);f.vertices.emplace_back();}
            Draw d{uint32_t(f.indices.size()),6,Material::color,Blend::opaque,false};d.programmable=p;d.depth=Depth::always;
            for(unsigned j:{0,1,2,0,2,3})f.indices.push_back(uint16_t(p->first_vertex+j));
            f.draws.push_back(d);Frame native=f;Draw lowered;
            auto verified=prepare_draw_fragment(*p);
            check(verified&&validate_draw_fragment(*p,*verified).scalar&&validate_draw_fragment(*p,*verified).simd,
                "M41 real-draw scalar/SIMD validation agrees with independent oracle");
            if(verified){
                auto corrupt=*verified;
                corrupt.color[0]=corrupt.color[1];
                check(!validate_draw_fragment(*p,corrupt).scalar,"M41 altered graph is rejected against live vertex inputs");
            }

            check(lower_native_draw(f,d,native,lowered)==NativeLower::unsupported,"M35 incompatible float color profile stays on interpreter");
            auto plan=lower_native_draw(f,d,native,lowered,{true,true,true,true});
            check(plan==NativeLower::supported&&lowered.float_color&&lowered.clip_position&&native.vertices[p->first_vertex+2].w==2,
                "M35 floating varying COLOR preserved with homogeneous W");
            if(plan==NativeLower::supported){
                native.draws.back()=lowered;
                auto want=reference_draw(f,96,64),got=reference_draw(native,96,64);
                bool close=true;
                for(size_t i=0;i<want.size();++i)for(unsigned lane=0;lane<4;++lane)
                    close&=std::abs(int((want[i]>>(lane*8))&255)-int((got[i]>>(lane*8))&255))<=1;
                check(close,"M35 float color lowering matches reference to one U8 unit");
                native.draws.back().scissor=Scissor{10,11,79,53};
                auto clipping=clip_scissors(native,96,64);
                want=reference_draw(native,96,64);got=reference_draw(clipping,96,64);close=true;
                for(size_t i=0;i<want.size();++i)for(unsigned lane=0;lane<4;++lane)
                    close&=std::abs(int((want[i]>>(lane*8))&255)-int((got[i]>>(lane*8))&255))<=1;
                check(close,"M35 float varying color survives exact scissor clip");
                if(argc==2){
                    auto image=reference_draw(native,96,64);
                    std::ofstream ppm(std::string(argv[1])+".m35-float-color.ppm",std::ios::binary);
                    ppm<<"P6\n96 64\n255\n";for(auto c:image){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
                    check(bool(ppm),"M35 float color synthetic image");
                }
            }
        }
        if(constant_program){
            Frame f=clear_frame(0xff101010);
            auto p=std::make_shared<ProgrammableDraw>();p->pixel=constant_program;
            p->uniforms.values[0]={.2f,.4f,.6f,1};p->varying_mask=1;
            p->first_vertex=uint32_t(f.vertices.size());
            for(auto pos:{ShaderVec{-1,1,.3f,1},ShaderVec{1,1,.3f,1},ShaderVec{-1,-1,.3f,1},ShaderVec{1,-1,.3f,1}}){
                ShaderVertex v{pos,{}};v.varying[0]={.9f,.9f,.9f,.9f};p->vertices.push_back(v);
                f.vertices.push_back({0,0,0,0xffffffff,0,0});
            }
            Draw d{uint32_t(f.indices.size()),6,Material::color,Blend::opaque,false};d.programmable=p;d.depth=Depth::always;
            for(unsigned k:{0,1,2,2,1,3})f.indices.push_back(uint16_t(p->first_vertex+k));
            f.draws.push_back(d);
            ReferenceSurface fast,slow;
            auto begin=std::chrono::steady_clock::now();reference_submit(f,fast,640,480,false,true);
            auto fast_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-begin).count();
            auto general=std::make_shared<ShaderProgram>(*constant_program);general->input_read_mask=0xffff;
            p->pixel=general;
            p->vertices.back().varying[0][0]=.8f; // force varying interpreter without changing this constant program
            begin=std::chrono::steady_clock::now();reference_submit(f,slow,640,480,false,true,false,false,false);
            auto slow_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-begin).count();
            check(fast.color.rgba==slow.color.rgba&&fast.depth==slow.depth&&fast.stencil==slow.stencil&&
                  fast.writes==slow.writes&&fast.color.rgba.front()==0xff996633,"constant PS hoist matches per-fragment execution on all planes");
            std::printf("BENCH 640x480 constant pixel shader fast=%lld us baseline=%lld us\n",(long long)fast_us,(long long)slow_us);
        }
        ShaderUniforms u{};u.values[0][3]=1;u.values[1]={.1f,.1f,.1f,.1f};
        ShaderVaryings input{};input[0]={.2f,.3f,.4f,.5f};input[1]={.5f,.5f,.5f,.5f};
        ShaderBindings binding{&u};
        auto equal=[](float a,float b){return std::abs(a-b)<1e-5;};
        if(program){
            auto yes=execute_program(*program,binding,0,&input);
            u.values[0][3]=0;
            auto no=execute_program(*program,binding,0,&input);
            check(yes.color_mask==15&&equal(yes.color[0],.15f)&&equal(yes.color[3],.3f)&&
                  equal(no.color[0],.3f)&&equal(no.color[3],.6f),"generic co-issued predicate branches and varyings");
        }
        // Independently authored one-sampler shader: fetch varying UV,
        // export exact sampled RGBA. Native lowering is shader-agnostic.
        auto single=decode_program(shader({
            1u|(2u<<12)|(1u<<16),0x2000u,0,
            1u|(2u<<12)|(1u<<19)|(1u<<28),0x0002f688u,0x4000u,
            write_export|mask|retain,0,(2u<<16)|(2u<<8)|maxv|(3u<<30)}),false,error);
        if(single){
            Frame f=clear_frame(0xff191919);
            auto t=std::make_shared<const Texture>(Texture{2,2,{0xff2030f0,0xff20d040,0xffe04030,0xffb040d0}});
            f.textures.push_back(t);
            auto p=std::make_shared<ProgrammableDraw>();p->pixel=single;p->varying_mask=1;
            p->first_vertex=uint32_t(f.vertices.size());p->samplers[0].texture=t;
            for(unsigned k=0;k<4;++k){
                ShaderVertex v{ShaderVec{(k&1)?1.f:-1.f,(k&2)?-1.f:1.f,.25f,1.f},{}};
                v.varying[0]={float(k&1),float(k>>1),0,0};p->vertices.push_back(v);
                f.vertices.push_back({0,0,0,0xffffffff,0,0});
            }
            Draw d{uint32_t(f.indices.size()),6,Material::color,Blend::opaque,true};d.depth=Depth::always;d.programmable=p;
            d.stencil_front.pass=d.stencil_back.pass=StencilOp::replace;
            d.stencil_front.reference=d.stencil_back.reference=27;
            for(unsigned k:{0,1,2,2,1,3})f.indices.push_back(uint16_t(p->first_vertex+k));
            f.draws.push_back(d);
            Frame lowered=f;Draw native;
            auto result=lower_native_draw(f,d,lowered,native);
            check(result==NativeLower::supported&&native.material==Material::texture&&!native.programmable,
                  "M33 portable affine sampling lowers to GXM texture pipeline");
            if(result==NativeLower::supported){
                lowered.draws.back()=native;
                ReferenceSurface a,b,meta;reference_submit(f,a,64,64,false,true);reference_submit(lowered,b,64,64,false,true);
                check(a.color.rgba==b.color.rgba&&a.depth==b.depth&&a.stencil==b.stencil,"M33 native lowering preserves reference color/depth/stencil");
                reference_submit(clear_frame(0xff191919),meta,64,64,false,true);
                reference_submit(lowered,meta,64,64,true,true,true);
                check(meta.depth==b.depth&&meta.stencil==b.stencil&&meta.color.rgba.front()==0xff191919,
                      "M33 metadata-only shadow preserves depth and stencil without fragment evaluation");
                TargetSpec spec{0,100,64,64,64,0};ReferenceTargetRenderer hybrid(true);
                hybrid.prepare_native(spec,false);hybrid.update_metadata(spec,lowered);
                hybrid.adopt_native_color(spec,b.color);hybrid.discard(spec);hybrid.restore_edram_target(spec);
                check(hybrid.snapshot(spec).rgba==b.color.rgba,"M33 native color handoff survives EDRAM retirement");
                if(argc==2){
                    auto image=reference_draw(lowered,320,180);
                    std::ofstream ppm(std::string(argv[1])+".m33-native-lowering.ppm",std::ios::binary);
                    ppm<<"P6\n320 180\n255\n";
                    for(auto c:image){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
                    check(bool(ppm),"M33 synthetic native-lowering reference image");
                }
            }
            // Shader executes only for observably written color or discard.
            // Depth and stencil survive lowering even for varying W.
            for(auto& v:p->vertices){const float w=1.f+v.varying[0][0];for(unsigned i=0;i<4;++i)v.position[i]*=w;}
            Draw depth_draw=d;depth_draw.color_mask=0;f.draws.back()=depth_draw;lowered=f;
            auto depth_plan=lower_native_draw(f,depth_draw,lowered,native);
            check(depth_plan==NativeLower::supported&&!native.programmable&&native.color_mask==0,"M63 depth-only shader eliminated for perspective geometry");
            if(depth_plan==NativeLower::supported){
                lowered.draws.back()=native;ReferenceSurface a,b;
                reference_submit(f,a,64,64,false,true);reference_submit(lowered,b,64,64,false,true);
                bool depth_equal=std::equal(a.depth.begin(),a.depth.end(),b.depth.begin(),[](float x,float y){return std::abs(x-y)<2e-6f;});
                check(a.color.rgba==b.color.rgba&&depth_equal&&a.stencil==b.stencil&&a.writes==b.writes,
                      "M63 depth-only lowering matches every color/depth/stencil/write plane");
            }
            for(auto& v:p->vertices){float w=v.position[3];for(auto& x:v.position)x/=w;}
            f.draws.back()=d;
            auto partial=decode_program(shader({
                1u|(2u<<12)|(1u<<16),0x2000u,0,
                1u|(2u<<12)|(1u<<19)|(1u<<28),0x0002f688u,0x4000u,
                write_export|(7u<<16)|retain,0,(2u<<16)|(2u<<8)|maxv|(3u<<30)}),false,error);
            if(partial){
                p->pixel=partial;Draw masked=d;masked.color_mask=7;masked.blend_word=0x00010101;
                f.draws.back()=masked;lowered=f;
                const auto mr=lower_native_draw(f,masked,lowered,native,{},nullptr);
                check(mr==NativeLower::supported,"M63 partial RGB export with independent additive blend lowers without alpha");
                if(mr==NativeLower::supported){lowered.draws.back()=native;
                    check(reference_draw(f,64,64)==reference_draw(lowered,64,64),"M63 masked partial export preserves destination alpha and RGB");}
                masked.blend_word=0x00010706;
                check(lower_native_draw(f,masked,lowered,native,{},nullptr)==NativeLower::unsupported,
                    "M63 partial RGB export cannot bypass source-alpha dependency");
                p->pixel=single;f.draws.back()=d;
            }else check(false,"M63 partial RGB fixture decodes");
            p->vertices.back().position[3]=2;
            check(lower_native_draw(f,d,lowered,native)==NativeLower::unsupported,"M33 varying W cannot lower to stock shader");
            HybridValidity planes{true,true,false};
            planes.cpu_written(true,false);
            check(planes.depth_valid&&!planes.native_color_valid&&planes.shadow_color_valid,
                "M34 CPU color fallback retains native depth ownership");
            planes.native_written(false);
            check(planes.depth_valid&&planes.native_color_valid&&!planes.shadow_color_valid,
                "M34 native resumes after color-only CPU fallback without depth seed");
            planes.cpu_written(false,true);
            check(!planes.depth_valid&&planes.native_color_valid&&!planes.shadow_color_valid,
                "M34 deferred depth clear leaves native color authoritative");
            planes.native_written(true);
            check(planes.depth_valid&&planes.native_color_valid,"M34 native depth seed restores validity");
            NativeTextureViews views;NativeCapabilities profiles{true,true,true};
            // W=2 at one corner preserves genuine perspective interpolation;
            // output is not simply the old affine texture quad.
            p->vertices.back().position={2,-2,.5f,2};
            lowered=f;
            auto clip_result=lower_native_draw(f,d,lowered,native,profiles,&views);
            check(clip_result==NativeLower::supported&&native.clip_position&&lowered.vertices.back().w==2,
                "M34 float4 clip/UV profile preserves variable W");
            if(clip_result==NativeLower::supported){
                lowered.draws.back()=native;
                ReferenceSurface a,b;reference_submit(f,a,64,64,false,true);reference_submit(lowered,b,64,64,false,true);
                check(a.color.rgba==b.color.rgba&&a.depth==b.depth&&a.stencil==b.stencil,
                    "M34 homogeneous native texture matches perspective reference");
                auto sc=lowered;sc.draws.back().scissor=Scissor{7,9,53,51};
                auto clipped=clip_scissors(sc,64,64);
                auto sc_pixels=reference_draw(sc,64,64),clip_pixels=reference_draw(clipped,64,64);
                unsigned differences=0;bool edges_only=true;
                for(size_t k=0;k<sc_pixels.size();++k)if(sc_pixels[k]!=clip_pixels[k]){
                    ++differences;const size_t x=k%64,y=k/64;
                    // Retriangulation can move a point-filter transition
                    // by a subpixel, but must never change coverage or
                    // introduce a texel not present at the adjacent edge.
                    edges_only&=x>=7&&x<53&&y>=9&&y<51&&
                        (clip_pixels[k]==sc_pixels[k-1]||clip_pixels[k]==sc_pixels[k+1]||
                         clip_pixels[k]==sc_pixels[k-64]||clip_pixels[k]==sc_pixels[k+64]);
                }
                check(edges_only&&differences<=8,"M34 homogeneous scissor preserves coverage and UV except subpixel texture transitions");
            }
            // Base-level sample swizzle BGR1. The immutable view must
            // reorder channels exactly and survive multiple draw batches.
            auto swizzle=decode_program(shader({
                1u|(2u<<12)|(1u<<16),0x2000u,0,
                1u|(2u<<12)|(1u<<19)|(1u<<28),0x0002fa0au,0x4000u,
                write_export|mask|retain,0,(2u<<16)|(2u<<8)|maxv|(3u<<30)}),false,error);
            p->pixel=swizzle;lowered=f;
            auto sw=swizzle?lower_native_draw(f,d,lowered,native,profiles,&views):NativeLower::unsupported;
            check(sw==NativeLower::supported&&native.texture_slot>1,"M34 texture swizzle/constant alpha lowered via immutable view");
            if(sw==NativeLower::supported){
                lowered.draws.back()=native;
                auto copy=lowered.textures.at(native.texture_slot-1);
                Frame again=f;Draw nd;
                check(lower_native_draw(f,d,again,nd,profiles,&views)==NativeLower::supported&&
                    again.textures.at(nd.texture_slot-1)==copy&&views.count()==1,"M34 channel remap cache retains stable texture identity");
                check(reference_draw(f,64,64)==reference_draw(lowered,64,64),"M34 BGR1 shader output matches remapped draw");
                auto pixels=copy->rgba;views.trim();
                check(views.count()==0&&copy->rgba==pixels,"M42 cache reclaim preserves already-recorded immutable image");
                Frame recreated=f;
                check(lower_native_draw(f,d,recreated,nd,profiles,&views)==NativeLower::supported&&
                    recreated.textures.at(nd.texture_slot-1)->rgba==pixels,"M42 reclaim reconstructs exact remapped image");
            }
            auto alpha_texture=std::make_shared<const Texture>(Texture{2,2,{0x002030f0,0xff20d040,0xffe04030,0x20b040d0}});
            f.textures[0]=alpha_texture;p->samplers[0].texture=alpha_texture;p->pixel=single;
            d.alpha_test=Depth::greater_equal;d.alpha_ref=.5f;
            d.stencil_front.write_mask=d.stencil_back.write_mask=255;
            f.draws.back()=d;lowered=f;
            auto alpha=lower_native_draw(f,d,lowered,native,profiles,&views);
            check(alpha==NativeLower::supported&&native.clip_position&&native.alpha_test==Depth::greater_equal&&native.tinted,
                "M34 alpha rejected texture shader lowers to GXM kill profile");
            if(alpha==NativeLower::supported){
                lowered.draws.back()=native;
                ReferenceSurface a,b,meta;reference_submit(f,a,64,64,false,true);reference_submit(lowered,b,64,64,false,true);
                reference_submit(clear_frame(0xff191919),meta,64,64,false,true);
                reference_submit(lowered,meta,64,64,true,true,true,true);
                check(a.color.rgba==b.color.rgba&&a.depth==b.depth&&a.stencil==b.stencil&&
                    meta.depth==b.depth&&meta.stencil==b.stencil,"M34 alpha rejection preserves depth/stencil shadow");
                auto start=std::chrono::steady_clock::now();ReferenceSurface slow,fast;
                reference_submit(f,slow,640,480,false);
                auto slow_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
                start=std::chrono::steady_clock::now();reference_submit(lowered,fast,640,480,false);
                auto fast_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
                check(slow.color.rgba==fast.color.rgba,"M34 640x480 lowered-alpha reference parity");
                std::printf("BENCH 640x480 alpha interpreter=%lld us lowered=%lld us\n",(long long)slow_us,(long long)fast_us);
                if(argc==2){
                    auto image=reference_draw(lowered,320,180);
                    std::ofstream ppm(std::string(argv[1])+".m34-alpha-clip.ppm",std::ios::binary);
                    ppm<<"P6\n320 180\n255\n";
                    for(auto c:image){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
                    check(bool(ppm),"M34 homogeneous alpha-cut synthetic image");
                }
            }
            // Scalar KILL_EQ on sample alpha before exporting the texture.
            // Raw instructions exercise the same decoder as normal shaders.
            auto kill=decode_program(shader({
                1u|(3u<<12)|(1u<<16),0x2000u,0,
                1u|(2u<<12)|(1u<<19)|(1u<<28),0x0002f688u,0x4000u,
                35u<<26,0,2u|(1u<<29),
                write_export|mask|retain,0,(2u<<16)|(2u<<8)|maxv|(3u<<30)}),false,error);
            p->pixel=kill;d.alpha_test.reset();f.draws.back()=d;lowered=f;
            auto kr=kill?lower_native_draw(f,d,lowered,native,profiles,&views):NativeLower::unsupported;
            check(kr==NativeLower::supported&&native.alpha_test==Depth::greater&&native.alpha_ref==0,
                "M34 scalar shader KILL_EQ alpha converts to native discard");
            if(kr==NativeLower::supported){
                lowered.draws.back()=native;
                check(reference_draw(f,64,64)==reference_draw(lowered,64,64),"M34 inline shader kill agrees with native alpha cutoff");
                auto plan=prepare_fragment(*kill,p->uniforms);ReferenceSurface scalar,compiled;
                reference_submit(f,scalar,320,240,false,true,false,false,false,1);
                reference_submit(f,compiled,320,240,false,true);
                check(plan&&plan->may_discard&&scalar.color.rgba==compiled.color.rgba&&scalar.depth==compiled.depth&&scalar.stencil==compiled.stencil&&scalar.writes==compiled.writes,
                    "M38 compiled discard preserves color, depth, stencil and masks");
            }

            // Independent one-sampler scale+bias arithmetic, including
            // negative scale (inversion) with the normalized output range
            // proven by endpoint analysis.
            auto affine=decode_program(shader({
                1u|(3u<<12)|(1u<<16),0x2000u,0,
                1u|(2u<<12)|(1u<<19)|(1u<<28),0x0002f688u,0x4000u,
                2u|mask|retain,0,(2u<<16)|(1u<<8)|(1u<<24)|(1u<<31),
                write_export|mask|retain,0,(2u<<16)|(2u<<8)|(1u<<31)}),false,error);
            p->uniforms.values[1]={-.5f,.5f,.25f,.75f};p->uniforms.values[2]={.75f,.25f,.5f,.125f};
            p->pixel=affine;d.alpha_test.reset();d.stencil_front=d.stencil_back={};f.draws.back()=d;lowered=f;
            auto af=affine?lower_native_draw(f,d,lowered,native,{true,true,true,true,true,true},&views):NativeLower::unsupported;
            check(af==NativeLower::supported&&native.affine_texture&&native.clip_position&&native.texture_bias==p->uniforms.values[2],
                "M35 texture affine/inversion expression lowers to GPU scale+bias");
            if(af==NativeLower::supported){
                lowered.draws.back()=native;
                auto want=reference_draw(f,64,64),got=reference_draw(lowered,64,64);bool close=true;
                for(size_t i=0;i<want.size();++i)for(unsigned lane=0;lane<4;++lane)
                    close&=std::abs(int((want[i]>>(lane*8))&255)-int((got[i]>>(lane*8))&255))<=1;
                check(close,"M35 texture affine output agrees with guest programmable reference");
            }
            lowered=f;auto baked_affine=affine?lower_native_draw(f,d,lowered,native,{true,true,true,true},&views):NativeLower::unsupported;
            check(baked_affine==NativeLower::supported&&!native.affine_texture,
                "M36 unavailable affine hardware profile can use exact point-baked texture");
            p->uniforms.values[2][0]=1.f;
            p->uniforms.values[1][0]=1.f;
            lowered=f;auto saturated=affine?lower_native_draw(f,d,lowered,native,{true,true,true,true,true,true},&views):NativeLower::unsupported;
            check(saturated==NativeLower::supported&&!native.affine_texture,
                "M36 opaque point-baked output clamps out-of-range affine expression");
            NativeCapabilities widecaps{true,true,true,true,true,true,0,true,true};
            p->samplers[0].filter=Filter::linear;lowered=f;
            auto wide=lower_native_draw(f,d,lowered,native,widecaps,&views);
            check(wide==NativeLower::supported&&native.affine_texture,"M38 saturated opaque affine shader lowers without texel bake");
            if(wide==NativeLower::supported){
                lowered.draws.back()=native;auto a=reference_draw(f,160,96),b=reference_draw(lowered,160,96);
                bool close=true;for(size_t i=0;i<a.size();++i)for(unsigned k=0;k<4;++k)
                    close&=std::abs(int((a[i]>>(8*k))&255)-int((b[i]>>(8*k))&255))<=1;
                check(close,"M38 wide affine results match oracle");
            }
            d.blend=Blend::alpha;lowered=f;
            check(lower_native_draw(f,d,lowered,native,{true,true,true,true,true,true},&views)==NativeLower::unsupported,
                "M36 out-of-range affine blending remains fail-closed");
        }else check(false,"M33 single texture shader decodes");
        auto multi=shader({
            1u|(3u<<12)|(5u<<16),0x2000u,0,
            1u|(2u<<12)|(1u<<19),0x0002f688u,0x4000u,
            1u|(3u<<12)|(1u<<19)|(1u<<20),0x0002f688u,0x4000u,
            write_export|mask|retain,0,(2u<<16)|(3u<<8)|(1u<<24)|(3u<<30)});
        auto textures=decode_program(multi,false,error);
        check(textures&&textures->texture_mask==3,"generic shader discovers all sampler slots");
        if(textures){
            ShaderBindings b{&u,nullptr,nullptr,[](const void*,unsigned slot,float,float,int,int,bool,float,float){
                return slot==0?ShaderVec{.2f,.4f,.6f,.8f}:ShaderVec{.5f,.5f,.5f,.5f};
            }};
            auto res=execute_program(*textures,b,0,&input);
            check(res.color_mask==15&&equal(res.color[0],.1f)&&equal(res.color[3],.4f),"two sampler values reach actual shader arithmetic");
        }

        // Prepared DAG compares exact finite float outputs and callback
        // ordering with the independent bitfield interpreter.
        if(textures){
            auto prepared=prepare_fragment(*textures,u);
            check(bool(prepared)&&prepared->fetches.size()==2,"M36 compile general two-sample fragment DAG");
            std::vector<float> scratch;bool parity=bool(prepared);
            ShaderBindings b{&u,nullptr,nullptr,[](const void*,unsigned slot,float x,float y,int,int,bool,float,float){
                return ShaderVec{std::abs(x)*.8f,std::abs(y)*.7f,float(slot)*.2f+.3f,.8f};
            }};
            auto local_input=input;
            for(unsigned k=0;k<1024&&prepared;++k){
                local_input[0]={float(k%127)/127.f,float(k%89)/89.f,0,0};
                auto want=execute_program(*textures,b,0,&local_input);
                auto got=prepared->evaluate(b,local_input,scratch);
                parity&=want.color==got&&want.color_mask==prepared->color_mask;
            }
            check(parity,"M36 multi-sampler DAG exactly matches original evaluator");
            bool predicate_exact=bool(program);
            for(float flag:{0.f,1.f}){
                u.values[0][3]=flag;auto control=prepare_fragment(*program,u);
                auto oracle=execute_program(*program,ShaderBindings{&u},0,&input);
                predicate_exact&=control&&control->evaluate(ShaderBindings{&u},input,scratch)==oracle.color&&control->color_mask==oracle.color_mask;
            }
            check(predicate_exact,"M38 compile constant-resolved predicate clauses with exact exports");
            auto dynamic=decode_program(shader({
                1u|(3u<<12),0x2000u,0,
                write_export|mask|retain,0,maxv,
                29u<<26,0,1u<<29,
                write_export|mask|retain,(1u<<28)|(1u<<27),maxv|(3u<<30)}),false,error);
            auto dynamic_plan=dynamic?prepare_fragment(*dynamic,u):std::optional<FragmentPlan>{};
            bool dynamic_exact=bool(dynamic_plan),both_paths=false;
            ShaderVec first_color{};
            for(unsigned k=0;k<256&&dynamic_plan;++k){
                auto in=input;in[0]={.25f,.75f,.5f,k<128?-1.f:1.f};
                const auto oracle=execute_program(*dynamic,ShaderBindings{&u},0,&in);
                auto actual=dynamic_plan->evaluate(ShaderBindings{&u},in,scratch);
                dynamic_exact&=actual==oracle.color&&dynamic_plan->color_mask==oracle.color_mask;
                if(!k)first_color=oracle.color;
                else if(k>=128&&oracle.color!=first_color)both_paths=true;
            }
            check(dynamic_exact&&both_paths,"M38 dynamic predicated export merges exactly on both branches");
            // Nonlinear color expression, samples squared, can use an
            // immutable texture transformation at point sample time only.
            auto squared=decode_program(shader({
                1u|(2u<<12)|(1u<<16),0x2000u,0,
                1u|(2u<<12)|(1u<<19)|(1u<<28),0x0002f688u,0x4000u,
                write_export|mask|retain,0,(2u<<16)|(2u<<8)|(1u<<24)|(3u<<30)}),false,error);
            Frame f=clear_frame(0xff101010);
            auto t=std::make_shared<const Texture>(Texture{4,4,{0xff204080,0xffc8c080,0xff65aaef,0xfff0c040,
                0xffdc8a50,0xfff03080,0xff609040,0xffc01080,0xfff0b080,0xff6060e0,0xfffc01ff,0xff0033f0,
                0xffaabbaa,0xff1010aa,0xff55aa33,0xfff055aa}});
            f.textures.push_back(t);auto p=std::make_shared<ProgrammableDraw>();p->pixel=squared;
            p->varying_mask=1;p->first_vertex=f.vertices.size();p->samplers[0].texture=t;
            for(unsigned k=0;k<4;++k){
                ShaderVertex v{ShaderVec{(k&1)?1.f:-1.f,(k&2)?-1.f:1.f,.25f,1.f},{}};
                v.varying[0]={float(k&1),float(k>>1),0,0};p->vertices.push_back(v);
                f.vertices.push_back({0,0,0,0xffffffff,0,0});
            }
            Draw d{uint32_t(f.indices.size()),6,Material::color,Blend::opaque,false};d.programmable=p;d.depth=Depth::always;
            for(unsigned k:{0,1,2,2,1,3})f.indices.push_back(uint16_t(p->first_vertex+k));
            f.draws.push_back(d);
            NativeTextureViews views;Frame native=f;Draw lower;
            auto result=squared?lower_native_draw(f,d,native,lower,{},&views):NativeLower::unsupported;
            check(result==NativeLower::supported&&views.bake_count()==1&&lower.material==Material::texture&&!lower.programmable,
                "M36 nonlinear point shader moves to native texture sampling");
            if(result==NativeLower::supported){
                native.draws.back()=lower;ReferenceSurface ref,compiled,parallel,baked;
                auto begin=std::chrono::steady_clock::now();reference_submit(f,ref,640,480,false,true,false,false,false);
                auto baseline=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-begin).count();
                begin=std::chrono::steady_clock::now();reference_submit(f,compiled,640,480,false,true,false,false,true,1);
                auto fast=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-begin).count();
                begin=std::chrono::steady_clock::now();reference_submit(f,parallel,640,480,false,true);
                auto parallel_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-begin).count();
                check(parallel.color.rgba==ref.color.rgba&&parallel.depth==ref.depth&&parallel.stencil==ref.stencil&&parallel.writes==ref.writes,
                    "M36 three-worker bands preserve exact image and all metadata planes");
                begin=std::chrono::steady_clock::now();reference_submit(native,baked,640,480,false,true);
                auto bake=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-begin).count();
                check(ref.color.rgba==compiled.color.rgba&&ref.writes==compiled.writes,"M36 compiled nonlinear shader matches interpreter");
                check(ref.color.rgba==baked.color.rgba&&ref.depth==baked.depth&&ref.stencil==baked.stencil&&ref.writes==baked.writes,
                    "M36 baked texture preserves all reference planes");
                std::printf("BENCH M36 640x480 nonlinear shader oracle=%lld us compiled=%lld us parallel=%lld us baked=%lld us\n",
                    (long long)baseline,(long long)fast,(long long)parallel_us,(long long)bake);
                Frame second=f;Draw reused;
                check(lower_native_draw(f,d,second,reused,{},&views)==NativeLower::supported&&views.bake_hits()==1&&
                    second.textures.back()==native.textures.back(),"M36 exact baked texture identity reused");
                const auto preview=reference_draw(native,96,64);
                if(argc>1){
                    std::ofstream ppm(std::string(argv[1])+".m36-baked.ppm",std::ios::binary);
                    ppm<<"P6\n96 64\n255\n";
                    for(auto c:preview){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
                    check(bool(ppm),"M36 synthetic baked texture screenshot");
                }
            }
            p->samplers[0].filter=Filter::linear;native=f;
            check(lower_native_draw(f,d,native,lower,{},&views)==NativeLower::unsupported,"M36 nonlinear linear-filtered shader must not bake");
            p->samplers[0].filter=Filter::point;d.blend=Blend::alpha;native=f;
            check(lower_native_draw(f,d,native,lower,{},&views)==NativeLower::unsupported,"M36 nonlinear blending retains unquantized fallback");
        }
        // Native two-sample shader profiles: compare the lowering with
        // independently decoded microcode and the uncompiled oracle.
        if(textures){
            const auto a=std::make_shared<const Texture>(Texture{4,4,{0xffab3321,0x80da9900,0xffaabbcc,0x55bb80ed,
                0x99ef0000,0xffffaa88,0xffc9df17,0x11e2b578,0xffcc1188,0x80808080,0xff11aaee,0xff7281a1,
                0xff20abef,0xfffae183,0xff204050,0xff338811}});
            const auto b=std::make_shared<const Texture>(Texture{2,2,{0xff3070dd,0x8090d030,0xff0060b0,0x60c0f040}});
            Frame f=clear_frame(0xff142033);f.textures={a,b};
            auto p=std::make_shared<ProgrammableDraw>();p->pixel=textures;p->varying_mask=3;p->first_vertex=uint32_t(f.vertices.size());
            p->samplers[0]={a,Filter::linear,Address::clamp,Address::clamp};
            p->samplers[1]={b,Filter::linear,Address::repeat,Address::mirror};
            for(unsigned k=0;k<4;++k){
                float w=k==2?2.f:1.f;
                ShaderVertex v{ShaderVec{(k&1)?w:-w,(k&2)?-w:w,.25f*w,w},{}};
                v.varying[0]={float(k&1),float(k>>1),0,0};
                v.varying[1]={.25f+float(k&1),.1f+float(k>>1),0,0};
                p->vertices.push_back(v);f.vertices.emplace_back();
            }
            Draw d{uint32_t(f.indices.size()),6,Material::color,Blend::opaque,true};d.depth=Depth::always;d.programmable=p;
            for(unsigned k:{0,1,2,2,1,3})f.indices.push_back(uint16_t(p->first_vertex+k));
            f.draws.push_back(d);
            // First fetch uses varying 0, second uses varying 1. Explicitly
            // choose descriptor filtering instead of the fixed point code.
            auto words=std::make_shared<std::vector<uint32_t>>(*multi);
            (*words)[4]|=(3u<<12)|(3u<<14);(*words)[7]|=(3u<<12)|(3u<<14);
            (*words)[6]|=1u<<5;
            NativeTextureViews views;NativeCapabilities profiles{};profiles.texture_combine_mask=14;
            auto matches=[](const ReferenceSurface& a,const ReferenceSurface& b){
                if(a.depth!=b.depth||a.stencil!=b.stencil||a.writes!=b.writes)return false;
                for(size_t i=0;i<a.color.rgba.size();++i)for(unsigned j=0;j<4;++j)
                    if(std::abs(int((a.color.rgba[i]>>(8*j))&255)-int((b.color.rgba[i]>>(8*j))&255))>1)return false;
                return true;
            };
            for(unsigned i=1;i<=3;++i){
                // MUL, MIN, MAX export; all remain within normalized range.
                const unsigned vop=i==1?1:i==2?3:2;
                (*words)[11]=((*words)[11]&~(31u<<24))|(vop<<24);
                p->pixel=decode_program(words,false,error);
                Frame native=f;Draw lowered;
                auto plan=p->pixel?lower_native_draw(f,d,native,lowered,profiles,&views):NativeLower::unsupported;
                check(plan==NativeLower::supported&&lowered.texture_combine==TextureCombine(i)&&
                      lowered.filter==Filter::linear&&lowered.second_filter==Filter::linear&&
                      lowered.second_u==Address::repeat&&native.vertices[p->first_vertex+2].w==2,
                      "M37 native dual-sample dataflow/filter/address profile");
                if(plan!=NativeLower::supported)continue;
                native.draws.back()=lowered;
                ReferenceSurface oracle,fast,serial;
                auto begin=std::chrono::steady_clock::now();
                reference_submit(f,oracle,640,480,false,true,false,false,false,1);
                auto slow=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-begin).count();
                begin=std::chrono::steady_clock::now();
                reference_submit(native,fast,640,480,false,true);
                auto quicker=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-begin).count();
                reference_submit(native,serial,640,480,false,true,false,false,true,1);
                check(matches(oracle,fast)&&matches(serial,fast),"M37 dual-sample native packet matches oracle and parallel reference planes");
                std::printf("BENCH M37 dual operation %u oracle=%lld us lowered=%lld us\n",i,(long long)slow,(long long)quicker);
                if(i==1){
                    // Independent scissor clipping preserves both float2 coordinates.
                    native.draws.back().scissor=Scissor{8,7,84,53};
                    auto clipped=clip_scissors(native,96,64);ReferenceSurface sc1,sc2;
                    reference_submit(native,sc1,96,64,false,true);reference_submit(clipped,sc2,96,64,false,true);
                    unsigned color_diff=0,depth_diff=0,stencil_diff=0,write_diff=0;float max_depth=0;
                    for(size_t n=0;n<sc1.color.rgba.size();++n){
                        for(unsigned k=0;k<4;++k)if(std::abs(int((sc1.color.rgba[n]>>(8*k))&255)-int((sc2.color.rgba[n]>>(8*k))&255))>1)++color_diff;
                        if(sc1.depth[n]!=sc2.depth[n])++depth_diff;
                        max_depth=std::max(max_depth,std::abs(sc1.depth[n]-sc2.depth[n]));
                        stencil_diff+=sc1.stencil[n]!=sc2.stencil[n];write_diff+=sc1.writes[n]!=sc2.writes[n];
                    }
                    std::printf("M37 scissor parity color_diff=%u depth_diff=%u max_depth=%g stencil_diff=%u write_diff=%u\n",
                        color_diff,depth_diff,double(max_depth),stencil_diff,write_diff);
                    check(!color_diff&&max_depth<=1e-6f&&!stencil_diff&&!write_diff,"M37 dual UV homogeneous scissor parity");
                    auto bad=clipped;bad.vertices[bad.indices[bad.draws.back().first]].float_rgba[0]+=1;
                    rejects([&]{validate(bad);},"M37 inconsistent dual stream coordinates rejected");
                    Frame absent=f;Draw fallback;
                    check(lower_native_draw(f,d,absent,fallback,{},&views)==NativeLower::unsupported,
                          "M37 unavailable dual profile stays on interpreter");
                    if(argc>1){
                        auto image=reference_draw(native,96,64);
                        std::ofstream ppm(std::string(argv[1])+".m37-dual.ppm",std::ios::binary);
                        ppm<<"P6\n96 64\n255\n";for(auto c:image){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
                        check(bool(ppm),"M37 synthetic dual-sample reference image");
                    }
                }
            }
            // A uniform texture is independent of UV under supported
            // non-border address modes; a two-source shader then becomes
            // one native sample plus a constant multiplier.
            (*words)[11]=((*words)[11]&~(31u<<24))|(1u<<24);
            p->pixel=decode_program(words,false,error);
            auto uniform=std::make_shared<const Texture>(Texture{2,2,std::vector<uint32_t>(4,0xff4080c0)});
            p->samplers[1].texture=uniform;f.textures.push_back(uniform);
            Frame collapsed=f;Draw collapsed_draw;
            NativeCapabilities single_profile{true,true,true,true,true,true};
            auto collapse=lower_native_draw(f,d,collapsed,collapsed_draw,single_profile,&views);
            check(collapse==NativeLower::supported&&collapsed_draw.texture_combine==TextureCombine::none&&collapsed_draw.tinted,
                  "M38 uniform second sampler collapses to one native texture");
            if(collapse==NativeLower::supported){
                collapsed.draws.back()=collapsed_draw;ReferenceSurface oracle,fast;
                reference_submit(f,oracle,96,64,false,true,false,false,false);
                reference_submit(collapsed,fast,96,64,false,true);
                check(matches(oracle,fast),"M38 collapsed uniform texture agrees with oracle");
            }
            p->samplers[1].texture=b;f.textures.pop_back();
            NativeCapabilities flat_profile{};flat_profile.texture_combine_flat_mask=2;
            Frame flat=f;Draw flat_draw;
            check(lower_native_draw(f,d,flat,flat_draw,flat_profile,&views)==NativeLower::unsupported,
                "M38 flat-only dual profile cannot accept varying W");
            auto previous=p->vertices;
            for(auto& vertex:p->vertices){const auto w=vertex.position[3];for(auto& lane:vertex.position)lane/=w;}
            flat=f;
            auto flat_lower=lower_native_draw(f,d,flat,flat_draw,flat_profile,&views);
            check(flat_lower==NativeLower::supported&&flat_draw.texture_combine==TextureCombine::multiply,
                "M38 independently probed flat-only dual profile accepts constant W");
            if(flat_lower==NativeLower::supported){
                flat.draws.back()=flat_draw;ReferenceSurface oracle,fast;
                reference_submit(f,oracle,96,64,false,true,false,false,false);
                reference_submit(flat,fast,96,64,false,true);
                check(matches(oracle,fast),"M38 flat-only dual profile matches oracle");
            }
            p->vertices=std::move(previous);
            // Nonlinear square of a single bilinearly sampled texture may
            // never bake prefiltered texels. Use one texture bound twice.
            auto squared=decode_program(shader({1u|(2u<<12)|(1u<<16),0x2000u,0,
                1u|(2u<<12)|(1u<<19)|(1u<<28),0x0002f688u|(3u<<12)|(3u<<14),0x4000u,
                write_export|mask|retain,0,(2u<<16)|(2u<<8)|(1u<<24)|(3u<<30)}),false,error);
            p->pixel=squared;
            Frame native=f;Draw lowered;
            auto plan=squared?lower_native_draw(f,d,native,lowered,profiles,&views):NativeLower::unsupported;
            check(plan==NativeLower::supported&&lowered.texture_slot==lowered.second_texture_slot&&
                  lowered.filter==Filter::linear,"M37 bilinear squared sample stays in native fragment stage");
            if(plan==NativeLower::supported){
                native.draws.back()=lowered;ReferenceSurface oracle,fast;
                reference_submit(f,oracle,96,64,false,true,false,false,false);
                reference_submit(native,fast,96,64,false,true);
                check(matches(oracle,fast),"M37 nonlinear post-filter square matches interpreter");
            }
            // Three independent texture fetches and a quadratic composite.
            auto make_fetch=[](unsigned slot,unsigned dest,unsigned coord=0){
                return ShaderProgram::Op{1u|(coord<<5)|(dest<<12)|(1u<<19)|(slot<<20)|(1u<<28),
                    0x0002f688u|(3u<<12)|(3u<<14),0x4000u,true};
            };
            auto tri=std::make_shared<ShaderProgram>();tri->input_read_mask=3;tri->texture_mask=7;
            tri->ops={make_fetch(0,2),make_fetch(1,3,1),make_fetch(2,4),
                {5u|mask|retain,0,(2u<<16)|(3u<<8)|(1u<<24)|(3u<<30),false},
                {write_export|mask|retain,0,(5u<<16)|(4u<<8)|(3u<<30),false}};
            tri->clauses={{0,5,0,0,true}};
            const auto third=std::make_shared<const Texture>(Texture{2,2,{0xff102030,0x50102040,0xff304050,0x30302010}});
            p->pixel=tri;p->samplers[2]={third,Filter::point,Address::clamp,Address::clamp};f.textures.push_back(third);
            NativeCapabilities triple_profiles{};triple_profiles.texture_combine_mask=16;
            Frame triple=f;Draw triple_draw;
            auto triple_plan=lower_native_draw(f,d,triple,triple_draw,triple_profiles,&views);
            check(triple_plan==NativeLower::supported&&triple_draw.texture_combine==TextureCombine::triple_poly&&
                triple_draw.third_texture_slot==3&&triple_draw.texture_poly[5][0]==1&&triple_draw.texture_poly[3][0]==1,
                "M39 three-texture quadratic lowering and independent samplers");
            if(triple_plan==NativeLower::supported){
                triple.draws.back()=triple_draw;ReferenceSurface oracle,fast;
                auto start=std::chrono::steady_clock::now();
                reference_submit(f,oracle,640,480,false,true,false,false,false,1);
                auto slow=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
                start=std::chrono::steady_clock::now();
                reference_submit(triple,fast,640,480,false,true);
                auto quick=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
                check(matches(oracle,fast),"M39 triple composite matches interpreter color/depth/stencil/writes");
                std::printf("BENCH M39 three-texture oracle=%lld us lowered=%lld us\n",(long long)slow,(long long)quick);
                // M79 compact movie producer: a flat fully covered native
                // triple-plane scene, real color polynomial and all three
                // independent samplers. Use the exact same fixture at both
                // extents and preserve the independent logical depth.
                Frame cinema=triple;cinema.draws={triple_draw};cinema.texture={};
                auto& cd=cinema.draws.front();cd.depth=Depth::always;cd.depth_write=false;
                cd.stencil_front={};cd.stencil_back={};cd.alpha_test.reset();cd.cull=Cull::none;
                cd.transform=identity;cd.viewport=default_viewport(640,480);cd.scissor=Scissor{0,0,640,480};
                cd.clip_position=true;
                // Geometry is independently authored in NDC, not derived
                // from the oracle's potentially perspective test vertices.
                cinema.vertices={
                    Vertex{-1,1,.5f,0xffffffff,0,0,1},Vertex{1,1,.5f,0xffffffff,1,0,1},
                    Vertex{1,-1,.5f,0xffffffff,1,1,1},Vertex{-1,-1,.5f,0xffffffff,0,1,1}};
                for(auto& v:cinema.vertices){v.float_rgba={v.u,v.v,v.u,v.v};v.aux_uv={v.u,v.v,0,0};}
                cinema.indices={0,1,2,0,2,3};cd.first=0;cd.count=6;
                uint32_t cw=0,ch=0;
                auto compact=fixed_color_preview(cinema,640,480,2,cw,ch);
                check(compact&&cw==320&&ch==240&&compact->draws.front().viewport==default_viewport(320,240),
                      "M79 compact cinematic producer scales viewport without changing geometry/texture coordinates");
                if(compact){
                    auto full=reference_draw(cinema,640,480);
                    auto half=reference_draw(*compact,cw,ch);
                    auto small=std::make_shared<const Texture>(cw,ch,std::move(half));
                    auto logical=point_scaled_texture(small,640,480);
                    const TargetSpec large{0,1808,640,640,480,0},ms{0,1808,320,320,240,2};
                    EdramBacking projection;bool all=false;
                    check(projection.publish_color(large,logical)&&projection.prepare_color(ms,&all)==small&&
                        !logical->cpu_resident()&&!all,"M79 compact 640x480 lease collapses exactly to native 320x240 sample-zero root");
                    auto expanded=logical->pixels();size_t errors=0;
                    for(unsigned y=0;y<480;++y)for(unsigned x=0;x<640;++x)
                        errors+=expanded[y*640+x]!=small->pixels()[(y/2)*cw+x/2];
                    check(!errors,"M79 compact publication exact nearest expansion of the approximate producer");
                    // The genuine full-size path remains independently
                    // rendered; visual comparisons quantify the tradeoff.
                    if(argc>1){
                        auto save=[&](const std::string& name,const RenderPixels& pixels){
                            std::ofstream ppm(std::string(argv[1])+name,std::ios::binary);
                            ppm<<"P6\n640 480\n255\n";for(auto c:pixels){char pix[]={char(c),char(c>>8),char(c>>16)};ppm.write(pix,3);}
                        };
                        save(".m79-cinema-exact.ppm",full);save(".m79-cinema-compact.ppm",expanded);
                    }
                }
                auto mixed=cinema;
                auto overlay=cd;overlay.count=6;overlay.scissor=Scissor{1,3,639,477};
                overlay.material=Material::color;overlay.texture_combine=TextureCombine::none;
                overlay.float_color=false;overlay.affine_texture=false;overlay.tinted=false;
                mixed.draws.push_back(overlay);
                auto coarse=turbo_color_batch(mixed,640,480,4,cw,ch);
                check(coarse&&cw==160&&ch==120&&coarse->draws.size()==2&&
                    coarse->draws.back().scissor&&coarse->draws.back().scissor->left==0&&
                    coarse->draws.back().scissor->top==0&&coarse->draws.back().scissor->right==160&&coarse->draws.back().scissor->bottom==120,"M81 compact mixed native color batch with coarse UI scissor");
                mixed.draws.back().depth=Depth::less;
                check(!turbo_color_batch(mixed,640,480,4,cw,ch),"M81 retains depth-tested model batch at full scale");
                cd.depth_write=true;check(!fixed_color_preview(cinema,640,480,2,cw,ch),"M79 never reduces depth-writing character/geometry draws");
                cd.depth_write=false;cd.scissor=Scissor{1,0,640,480};
                check(!fixed_color_preview(cinema,640,480,2,cw,ch),"M79 misaligned scissor stays full resolution");
                cd.scissor.reset();cinema.vertices[1].w=2.f;
                check(!fixed_color_preview(cinema,640,480,2,cw,ch),"M79 perspective mesh stays full resolution");

                if(argc>1){
                    std::ofstream ppm(std::string(argv[1])+".m39-triple.ppm",std::ios::binary);
                    ppm<<"P6\n640 480\n255\n";for(auto c:fast.color.rgba){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
                    check(bool(ppm),"M39 synthetic triple-composite image");
                }
            }
            f.textures.pop_back();p->samplers[2]={};
            // Nine actual shader fetches. The solid resource proof may
            // eliminate them, but a nonuniform resource must retain them.
            auto nine=std::make_shared<ShaderProgram>();nine->input_read_mask=1;nine->texture_mask=1;
            for(unsigned i=0;i<9;++i){
                auto fetch=make_fetch(0,2+i);
                fetch.c|=((i%3)&31)<<16;fetch.c|=((i/3)&31)<<21;nine->ops.push_back(fetch);
            }
            for(unsigned i=0;i<8;++i)nine->ops.push_back({20u|mask|retain,0,
                ((i?20u:2u)<<16)|((3u+i)<<8)|(3u<<30),false});
            nine->ops.push_back({write_export|mask|retain,0,(20u<<16)|(1u<<8)|(1u<<24)|(1u<<31),false});
            for(unsigned i=0;i<nine->ops.size();i+=6)nine->clauses.push_back({uint16_t(i),uint8_t(std::min<size_t>(6,nine->ops.size()-i)),0,0,i+6>=nine->ops.size()});
            p->pixel=nine;p->uniforms.values[1]={1.f/9,1.f/9,1.f/9,1.f/9};
            auto nonuniform=prepare_draw_fragment(*p);
            check(nonuniform&&nonuniform->fetches.size()==9,"M39 changing nine-tap texture retains all nine samples");
            {
                // Test the nonuniform nine-fetch path (not the much
                // cheaper constant case), lane batching and reduced preview.
                Frame post=f;auto pd=d;pd.depth_write=false;post.draws={pd};
                ReferenceSurface ref,fast;
                auto start=std::chrono::steady_clock::now();
                reference_submit(post,ref,640,480,false,true,false,false,false,1);
                auto slow=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
                start=std::chrono::steady_clock::now();
                reference_submit(post,fast,640,480,false,true);
                auto quick=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
                check(matches(ref,fast),"M40 four-lane nonuniform nine-tap raster matches interpreter");
                // Speed8 removes a complete neighborhood effect and adopts
                // its immutable input. Use a true 640x480 source so the
                // forwarding route does not need resampling or any GPU work.
                auto speed_program=std::make_shared<ProgrammableDraw>(*p);
                for(auto& vertex:speed_program->vertices){float qw=vertex.position[3];for(auto& q:vertex.position)q/=qw;}
                uint32_t speed_reads=0;
                auto speed_source=std::make_shared<Texture>();speed_source->width=640;speed_source->height=480;
                speed_source->deferred=std::make_shared<DeferredTexturePixels>(640*480,[&speed_reads]{
                    ++speed_reads;RenderPixels pixels(640*480);
                    for(unsigned y=0;y<480;++y)for(unsigned x=0;x<640;++x)
                        pixels[y*640+x]=0xff000000u|(x*255/639)|(y*255/479)<<8|((x+y)*255/1118)<<16;
                    return pixels;
                });
                speed_program->samplers[0].texture=speed_source;
                auto speed_draw=pd;speed_draw.programmable=speed_program;
                auto speed_frame=post;speed_frame.draws={speed_draw};speed_frame.textures.push_back(speed_source);
                auto begin_speed=std::chrono::steady_clock::now();
                std::shared_ptr<const Texture> forwarded;
                for(unsigned n=0;n<100;++n)forwarded=postprocess_speed_source(speed_frame,speed_draw,640,480);
                auto speed_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-begin_speed).count();
                check(forwarded==speed_source&&speed_reads==0,"M80 nine-tap speed route forwards immutable source without reading texels");
                if(forwarded){
                    // Exact reference for the smooth synthetic image; not a
                    // claim the deliberately omitted effect is exact.
                    auto old_begin=std::chrono::steady_clock::now();
                    auto exact=reference_draw(speed_frame,640,480);
                    auto old_exact_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-old_begin).count();
                    uint32_t sw=0,sh=0;
                    auto quarter=postprocess_preview(speed_frame,speed_draw,640,480,4,sw,sh);
                    check(bool(quarter),"M80 baseline Preview4 fixture");
                    old_begin=std::chrono::steady_clock::now();
                    if(quarter)(void)reference_draw(*quarter,sw,sh);
                    auto old_preview_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-old_begin).count();
                    std::printf("BENCH M80 reference full=%lld us Preview4=%lld us; source forwarding mean %.2f us (different renderer work)\n",
                        (long long)old_exact_us,(long long)old_preview_us,double(speed_us)/100);
                    const auto& proxy=forwarded->pixels();
                    unsigned worst=0;uint64_t sum=0;
                    for(size_t j=0;j<proxy.size();++j)for(unsigned lane=0;lane<3;++lane){
                        unsigned diff=unsigned(std::abs(int((proxy[j]>>(lane*8))&255)-int((exact[j]>>(lane*8))&255)));
                        worst=std::max(worst,diff);sum+=diff;
                    }
                    check(worst<=4,"M80 synthetic smooth neighborhood preview bounded visual error");
                    std::printf("BENCH M80 speed source 100 forwards=%lld us, mean RGB error %.3f, max=%u (smooth fixture)\n",(long long)speed_us,double(sum)/(proxy.size()*3),worst);
                    if(argc>1)for(auto kind:{0,1}){
                        std::ofstream ppm(std::string(argv[1])+(kind?".m80-speed8.ppm":".m80-full-effect.ppm"),std::ios::binary);
                        ppm<<"P6\n640 480\n255\n";for(auto c:kind?proxy:exact){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
                    }
                }
                speed_draw.depth_write=true;
                check(!postprocess_speed_source(speed_frame,speed_draw,640,480),"M80 speed route rejects depth writes");
                speed_draw.depth_write=false;speed_draw.scissor=Scissor{1,0,640,480};
                check(!postprocess_speed_source(speed_frame,speed_draw,640,480),"M80 speed route rejects partial target");
                speed_draw.scissor.reset();speed_program->vertices[0].varying[0][0]+=.5f;
                check(!postprocess_speed_source(speed_frame,speed_draw,640,480),"M80 speed route rejects displaced coordinates");
                speed_program->vertices[0].varying[0][0]-=.5f;speed_program->vertices[0].position[3]=2.f;
                check(!postprocess_speed_source(speed_frame,speed_draw,640,480),"M80 speed route rejects perspective");
                speed_program->vertices[0].position[3]=1.f;
                speed_program->samplers[0].u=Address::repeat;
                check(!postprocess_speed_source(speed_frame,speed_draw,640,480),"M80 speed route rejects repeated texture");
                speed_program->samplers[0].u=Address::clamp;
                // M81: representative nine *dependent* reads—the actual
                // class M80 rejected in the title trace. Each read after
                // the first consumes the preceding sampled RG as UVs.
                auto dependent=std::make_shared<ShaderProgram>(*nine);
                for(unsigned i=1;i<9;++i)dependent->ops[i]=make_fetch(0,2+i,1+i);
                auto dp=std::make_shared<ProgrammableDraw>(*speed_program);
                dp->pixel=dependent;
                uint32_t observed=0;
                auto root=std::make_shared<Texture>();root->width=320;root->height=240;
                root->deferred=std::make_shared<DeferredTexturePixels>(320*240,[&observed]{
                    ++observed;RenderPixels pixels(320*240);
                    for(unsigned y=0;y<240;++y)for(unsigned x=0;x<320;++x)
                        pixels[y*320+x]=0xff000000u|(x*255/319)|(y*255/239)<<8|((x+y)*255/558)<<16;
                    return pixels;
                });
                dp->samplers[0].texture=root;
                auto td=speed_draw;td.programmable=dp;
                auto tf=speed_frame;tf.draws={td};tf.textures={root};
                auto dep_plan=prepare_draw_fragment(*dp,false);
                auto gp=dep_plan?compile_native_graph_plan(tf,td,*dep_plan,640,480):std::nullopt;
                check(gp&&gp->dependent_reads>=8,"M81 genuine dependent native graph fixture");
                check(!postprocess_speed_source(tf,td,640,480),"M81 former Speed8 rejects real dependent reads");
                auto before=std::chrono::steady_clock::now();
                std::shared_ptr<const Texture> turbo;
                for(unsigned j=0;j<200;++j)turbo=postprocess_turbo_source(tf,td,640,480);
                const auto elapsed=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-before).count();
                auto binding=point_scale_binding(turbo,Filter::point,Address::clamp,Address::clamp);
                check(turbo&&binding.root==root&&observed==0&&!turbo->cpu_resident(),
                    "M81 dependent graph replaced by lazy scene source and no pixel observations");
                if(turbo){
                    uint32_t rw81=0,rh81=0;
                    auto reduced81=postprocess_preview(tf,td,640,480,8,rw81,rh81);
                    before=std::chrono::steady_clock::now();
                    if(reduced81)(void)reference_draw(*reduced81,rw81,rh81);
                    auto preview81=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-before).count();
                    std::printf("BENCH M81 dependent graph: 200 forwards=%lld us (%.2f us mean); Preview8 CPU fixture=%lld us, different work\n",
                        (long long)elapsed,double(elapsed)/200,(long long)preview81);
                    const TargetSpec large{0,1808,640,640,480,0},ms{0,1808,320,320,240,2};
                    EdramBacking projected;
                    // Compose swizzle before AND after integer expansion.
                    auto tiny=std::make_shared<const Texture>(Texture{160,120,RenderPixels(160*120,0x7f123456)});
                    auto view=channel_texture_view(point_scaled_texture(channel_texture_view(tiny,0x60a),320,240),0xa88);
                    auto logical=point_scaled_texture(view,640,480);
                    auto direct=point_scale_binding(logical,Filter::point,Address::clamp,Address::clamp);
                    check(direct.root==tiny&&direct.factor==4&&direct.swizzle==0xa0a&&
                        !logical->cpu_resident(),"M81 exact composition of interleaved channels and integer scales");
                    bool all=false;
                    check(projected.publish_color(large,logical),"M81 physical plane publication");
                    auto grid=projected.prepare_color(ms,&all);
                    auto grid_binding=point_scale_binding(grid,Filter::point,Address::clamp,Address::clamp);
                    check(grid_binding.root==tiny&&grid_binding.factor==2&&grid_binding.swizzle==direct.swizzle&&!all&&
                        !logical->cpu_resident(),"M81 compose physical grid with compact channel root");
                    if(grid)check(grid->pixels().front()==swizzle_rgba8(tiny->pixels().front(),0xa0a),"M81 composed pixel oracle");
                    if(argc>1){
                        auto exact=reference_draw(tf,640,480);
                        auto save=[&](const char* suffix,const RenderPixels& px){
                            std::ofstream out(std::string(argv[1])+suffix,std::ios::binary);
                            out<<"P6\n640 480\n255\n"; for(auto c:px){char rgb[]={char(c),char(c>>8),char(c>>16)};out.write(rgb,3);}
                        };
                        save(".m81-dependent-exact.ppm",exact);save(".m81-turbo-source.ppm",turbo->pixels());
                    }
                }
                td.depth_write=true;check(!postprocess_turbo_source(tf,td,640,480),"M81 reject depth-dependent draw");
                td.depth_write=false;td.scissor=Scissor{1,0,640,480};
                check(!postprocess_turbo_source(tf,td,640,480),"M81 reject partial coverage");
                td.scissor.reset();
                auto split=std::make_shared<ShaderProgram>(*dependent);
                split->ops[8]=make_fetch(1,10,9);
                split->texture_mask=3;dp->pixel=split;
                dp->samplers[1].texture=std::make_shared<const Texture>(Texture{320,240,RenderPixels(320*240,0xff112233)});
                check(!postprocess_turbo_source(tf,td,640,480),"M81 reject multiple independent sources");
                // Authoritative all-sample publication without making a
                // color/depth dense copy or changing the original depth.
                if(forwarded){
                    const TargetSpec ms{0,1024,640,640,480,2};
                    ReferenceTargetRenderer shadow(true);shadow.restore_edram_target(ms);
                    shadow.clear_depth(ms,.375f,23);
                    auto depth_before=shadow.resolve_samples(ms,0,true)->rgba;
                    shadow.adopt_full_color_lease(ms,forwarded);
                    bool same=shadow.all_color_samples_written(ms);
                    for(uint8_t sample:{0,1,2,3,4,5,6})same&=shadow.resolve_samples(ms,sample,false)->pixels()==forwarded->pixels();
                    check(same&&shadow.resolve_samples(ms,0,true)->rgba==depth_before,"M80 forward all MSAA samples while preserving depth");
                }

                std::string graph_error;
                auto gpu_plan=compile_native_graph(post,pd,640,480,&graph_error);
                if(!gpu_plan)std::printf("M42 native graph rejection: %s\n",graph_error.c_str());
                check(gpu_plan&&gpu_plan->reads.size()==9,"M42 generalized native GXP nine independent texture reads");
                if(gpu_plan){
                    vsc::gxp::ProgramView vs(gpu_plan->vs.data(),gpu_plan->vs.size()),ps(gpu_plan->ps.data(),gpu_plan->ps.size());
                    check(vs.valid()&&ps.valid()&&vs.parameter_count()==10&&ps.parameter_count()==10&&ps.primary_register_count()==36,
                        "M42 native vertex/fragment reflection and nine-query PA footprint");
                    check(gpu_plan->temp_pairs<=48&&ps.primary_instruction_count()>30&&gpu_plan->constants.size()%4==0,
                        "M42 bounded physical register allocation and dynamic constants");
                    auto oracle_samples=native_graph_oracle(post,pd,640,480);
                    check(oracle_samples.size()==49&&std::all_of(oracle_samples.begin(),oracle_samples.end(),[&](const auto& a){
                        auto got=ref.color.rgba[size_t(a.y)*640+a.x];
                        for(unsigned c=0;c<4;++c)if(std::abs(int((got>>(c*8))&255)-int((a.rgba>>(c*8))&255))>1)return false;
                        return true;}),"M42 sampled interpreter oracle matches independent full reference raster");
                    auto challenge=native_graph_challenge(post,pd,*gpu_plan);
                    check(challenge&&challenge->packet.vs==gpu_plan->vs&&challenge->packet.ps==gpu_plan->ps&&
                          challenge->packet.constants==gpu_plan->constants&&challenge->oracle.size()==49,
                          "M53 synthetic challenge certifies identical native program with independent diverse input");
                    if(challenge){
                        check(challenge->packet.reads[0].texture!=gpu_plan->reads[0].texture&&
                              challenge->packet.reads[0].texture->width==gpu_plan->reads[0].texture->width&&
                              challenge->packet.reads[0].texture->height==gpu_plan->reads[0].texture->height,
                              "M53 challenge replaces only texels, not sampler profile");
                        auto different=*gpu_plan;different.uniform_reads=1;
                        check(!native_graph_challenge(post,pd,different),"M53 challenge rejects changed constant specialization");
                        different=*gpu_plan;different.constants[0]+=.1f;
                        check(!native_graph_challenge(post,pd,different),"M53 challenge refuses mismatched binary constants");
                    }
                    NativeGraphCache material_cache;
                    auto first_material=material_cache.compile(post,pd,640,480);
                    auto second_material=material_cache.compile(post,pd,640,480);
                    check(first_material&&second_material&&material_cache.stats().hits==1&&
                          first_material->ps==second_material->ps&&first_material->constants==second_material->constants,
                          "M57 compiled material hit preserves binary and constants");
                    auto original_texture=p->samplers[0].texture;
                    auto changed_texture=original_texture->cpu_copy();for(auto& px:changed_texture.rgba)px^=0x0000ff00;
                    p->samplers[0].texture=std::make_shared<const Texture>(std::move(changed_texture));
                    auto rebound=material_cache.compile(post,pd,640,480);
                    auto fresh=compile_native_graph(post,pd,640,480);
                    check(rebound&&fresh&&material_cache.stats().hits==2&&rebound->ps==fresh->ps&&
                          rebound->constants==fresh->constants&&rebound->reads[0].texture==p->samplers[0].texture,
                          "M57 material rebinding never returns an old texture generation");
                    p->uniforms.values[1][0]+=.01f;
                    auto modified=material_cache.compile(post,pd,640,480);
                    check(modified&&material_cache.stats().misses==2,"M57 changed uniforms invalidate material template");
                    p->uniforms.values[1][0]=1.f/9;
                    // Encode the hand-authored nine-tap fixture through the
                    // real decoder to get immutable static dependencies.
                    const uint32_t lo0=2u|(6u<<12)|(0x555u<<16),lo1=8u|(6u<<12)|(0x15u<<16);
                    auto encoded=std::make_shared<std::vector<uint32_t>>(std::initializer_list<uint32_t>{
                        lo0,0x1000u|(lo1<<16),(lo1>>16)|(0x1000u<<16),14u|(6u<<12),0x2000u,0u});
                    for(const auto& op:nine->ops){encoded->push_back(op.a);encoded->push_back(op.b);encoded->push_back(op.c);}
                    auto decoded_nine=decode_program(encoded,false,error);
                    check(decoded_nine&&decoded_nine->static_uniform_dependencies&&decoded_nine->fragment_constants[1],
                          "M62 decoder static uniform analysis includes referenced constant");
                    if(decoded_nine){
                        p->pixel=decoded_nine;
                        NativeGraphCache precise;auto initial=precise.compile(post,pd,640,480);
                        p->uniforms.values[511][3]=.85f;
                        auto irrelevant=precise.compile(post,pd,640,480);
                        check(initial&&irrelevant&&precise.stats().hits==1&&irrelevant->ps==initial->ps&&
                            irrelevant->constants==initial->constants,"M62 unused uniform changes preserve material");
                        p->uniforms.values[1][0]+=.01f;
                        auto relevant=precise.compile(post,pd,640,480);
                        check(relevant&&precise.stats().misses==2&&relevant->constants!=initial->constants,
                            "M62 referenced constant changes invalidate material");
                        p->uniforms.values[1][0]=1.f/9;p->uniforms.values[511][3]=0;
                        p->pixel=nine;
                    }
                    p->samplers[0].texture=original_texture;
                    auto changed=pd;changed.scissor=Scissor{1,0,640,480};
                    check(!material_cache.compile(post,changed,640,480),"M57 partial coverage cannot hit a full-screen template");
                    auto invalid=pd;invalid.depth_write=true;
                    check(!material_cache.compile(post,invalid,640,480),"M57 depth state cannot hit a depth-independent template");
                    NativeGraphCache channel_cache;
                    auto a_view=channel_texture_view(original_texture,0x60a);
                    p->samplers[0].texture=a_view;
                    auto channel_first=channel_cache.compile(post,pd,640,480);
                    auto changed_raw=std::make_shared<const Texture>(original_texture->cpu_copy());
                    auto b_view=channel_texture_view(changed_raw,0x60a);
                    p->samplers[0].texture=b_view;
                    auto channel_second=channel_cache.compile(post,pd,640,480);
                    check(channel_first&&channel_second&&channel_cache.stats().hits==1&&
                        channel_first->ps==channel_second->ps&&channel_second->reads[0].binding()==changed_raw&&
                        channel_second->reads[0].texture==b_view&&!b_view->cpu_resident(),"M58 shader channel template rebinds native generation");
                    p->samplers[0].texture=channel_texture_view(changed_raw,0xa88);
                    auto different_channels=channel_cache.compile(post,pd,640,480);
                    check(different_channels&&channel_cache.stats().misses==2&&different_channels->reads[0].shader_swizzle==0xa88,
                        "M58 different channel mapping cannot reuse shader");
                    auto cpu_channels=channel_cache.compile(post,pd,640,480,nullptr,false);
                    check(cpu_channels&&channel_cache.stats().misses==3&&cpu_channels->reads[0].shader_swizzle==0x688&&
                        !cpu_channels->reads[0].source,"M58 fallback has separate cache key");
                    auto channel_challenge=different_channels?native_graph_challenge(post,pd,*different_channels):std::nullopt;
                    check(channel_challenge&&channel_challenge->packet.ps==different_channels->ps&&
                        channel_challenge->packet.reads[0].shader_swizzle==0xa88,"M58 parity challenge preserves channel semantics");
                    p->samplers[0].texture=original_texture;
                    auto t0=std::chrono::steady_clock::now();
                    for(unsigned k=0;k<200;++k)(void)compile_native_graph(post,pd,640,480);
                    auto t1=std::chrono::steady_clock::now();
                    for(unsigned k=0;k<200;++k)(void)material_cache.compile(post,pd,640,480);
                    auto t2=std::chrono::steady_clock::now();
                    std::printf("M57 material fixture 200 uncached=%lld us cached=%lld us\n",
                        (long long)std::chrono::duration_cast<std::chrono::microseconds>(t1-t0).count(),
                        (long long)std::chrono::duration_cast<std::chrono::microseconds>(t2-t1).count());
                    auto new_plan=compile_native_graph(post,pd,640,480);
                    check(new_plan&&new_plan->vs==gpu_plan->vs&&new_plan->ps==gpu_plan->ps,"M42 deterministic native program cache key");
                    if(argc>1){std::ofstream ppm(std::string(argv[1])+".m42-nine-tap.ppm",std::ios::binary);
                        ppm<<"P6\n640 480\n255\n";for(auto c:ref.color.rgba){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}}
                }
                check(!compile_native_graph(post,d,640,480),"M42 graph execution refuses depth-writing draw");
                auto varying_w=p->vertices[0].position[3];p->vertices[0].position[3]=0;
                check(!compile_native_graph(post,pd,640,480),"M42 graph execution refuses invalid clip position");
                p->vertices[0].position[3]=varying_w;
                uint32_t rw=0,rh=0;
                auto reduced=postprocess_preview(post,pd,640,480,4,rw,rh);
                check(reduced&&rw==160&&rh==120,"M40 explicit quarter-axis preview accepts depth-independent opaque full-screen shader");
                if(reduced){
                    start=std::chrono::steady_clock::now();
                    auto pixels=reference_draw(*reduced,rw,rh);
                    auto reduced_graph=compile_native_graph(*reduced,reduced->draws.front(),rw,rh);
                    check(reduced_graph&&reduced_graph->width==rw&&reduced_graph->height==rh,
                          "M70 reduced nine-tap graph compiles at its actual reduced extent");
                    Texture expanded;expanded.width=640;expanded.height=480;expanded.rgba.resize(640*480);
                    scanout_point_words(pixels.data(),rw,rh,rw,expanded.rgba.data(),640,480,640);
                    bool exact_expand=true;
                    for(unsigned y=0;y<480;++y)for(unsigned x=0;x<640;++x)
                        exact_expand&=expanded.rgba[y*640+x]==pixels[(y/4)*rw+x/4];
                    check(exact_expand,"M70 no second GXM scene: native row expansion matches nearest oracle");
                    // Exercise the exact shadow publication used by preview,
                    // including independent depth and all four MSAA samples.
                    const TargetSpec ms{0,100,64,64,64,2};
                    ReferenceTargetRenderer preview(true);
                    preview.restore_edram_target(ms);
                    preview.clear_depth(ms,.25f,17);
                    auto before=preview.resolve_samples(ms,0,true)->rgba;
                    Texture small_image;small_image.width=64;small_image.height=64;small_image.rgba.resize(64*64);
                    scanout_point_words(pixels.data(),rw,rh,rw,small_image.rgba.data(),64,64,64);
                    auto expected=small_image.rgba;
                    preview.mark_full_native_color(ms);
                    preview.adopt_native_color(ms,std::move(small_image));
                    bool all=preview.all_color_samples_written(ms)&&preview.resolve_samples(ms,0,true)->rgba==before;
                    for(uint8_t sample:{0,1,2,3,4,5,6})all&=preview.resolve_samples(ms,sample,false)->rgba==expected;
                    preview.discard(ms);preview.restore_edram_target(ms);
                    all&=preview.snapshot(ms).rgba==expected&&preview.resolve_samples(ms,0,true)->rgba==before;
                    check(all,"M70 reduced result publication preserves all MSAA samples, depth/stencil and rebind");
                    // M71 retains the logical point expansion without a full
                    // buffer materialization, including physical rebind.
                    auto lease_source=std::make_shared<const Texture>(16,16,RenderPixels(256,0xffe0c080));
                    auto lease=point_scaled_texture(lease_source,64,64);
                    preview.adopt_full_color_lease(ms,lease);
                    bool retained=preview.capture(ms)==lease&&!lease->cpu_resident();
                    for(uint8_t sample:{0,1,2,3,4,5,6})retained&=preview.resolve_samples(ms,sample,false)==lease;
                    preview.discard(ms);preview.restore_edram_target(ms);
                    retained&=preview.capture(ms)==lease&&!lease->cpu_resident()&&preview.resolve_samples(ms,0,true)->rgba==before;
                    check(retained,"M71 full color lease survives MSAA resolve/rebind without observing pixels");
                    preview.clear_region(ms,{4,4,8,8},0xff123456,{});
                    auto patched=preview.snapshot(ms);
                    check(patched.rgba[4*64+4]==0xff123456&&patched.rgba.front()==0xffe0c080&&preview.resolve_samples(ms,0,true)->rgba==before,
                        "M71 partial CPU color write materializes lease and retains depth");
                    auto small=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
                    std::printf("BENCH M40 nine-tap nonuniform oracle=%lld us batch=%lld us reduced=%lld us\n",(long long)slow,(long long)quick,(long long)small);
                    if(argc>1){std::ofstream ppm(std::string(argv[1])+".m40-preview.ppm",std::ios::binary);
                        ppm<<"P6\n"<<rw<<" "<<rh<<"\n255\n";for(auto c:pixels){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}}
                }
                check(!postprocess_preview(post,d,640,480,4,rw,rh),"M40 preview rejects depth writes");
                pd.scissor=Scissor{0,0,639,480};
                check(!postprocess_preview(post,pd,640,480,4,rw,rh),"M40 preview rejects partial coverage");
            }
            auto solid=std::make_shared<const Texture>(Texture{640,480,std::vector<uint32_t>(640*480,0xff306090)});
            p->samplers[0].texture=solid;f.textures.push_back(solid);
            auto uniform_plan=prepare_draw_fragment(*p);
            check(uniform_plan&&uniform_plan->fetches.empty()&&!uniform_plan->inputs,"M39 proved uniform nine-tap texture reduces to a constant");
            Frame uniform_draw=f;Draw constant_draw;
            auto uniform_lower=lower_native_draw(f,d,uniform_draw,constant_draw,{},&views);
            check(uniform_lower==NativeLower::supported&&!constant_draw.programmable,"M39 uniform nine-tap shader lowers to native color");
            if(uniform_lower==NativeLower::supported){
                uniform_draw.draws.back()=constant_draw;ReferenceSurface oracle,fast;
                auto start=std::chrono::steady_clock::now();
                reference_submit(f,oracle,640,480,false,true,false,false,false,1);
                auto slow=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
                start=std::chrono::steady_clock::now();
                reference_submit(uniform_draw,fast,640,480,false,true);
                auto quick=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
                check(matches(oracle,fast),"M39 nine-tap constant path matches interpreter across all planes");
                std::printf("BENCH M39 nine-tap uniform oracle=%lld us lowered=%lld us\n",(long long)slow,(long long)quick);
            }
            f.textures.pop_back();p->samplers[0].texture=a;p->pixel=squared;
            // Exact replay of a shader that is not assumed native-capable.
            Frame repeat=f;repeat.draws={d};ReferenceDrawCache cache;
            ReferenceSurface initial,actual,expected;
            reference_submit(clear_frame(0xff965417),initial,640,480,false,true);
            initial.writes.assign(initial.writes.size(),0);
            actual=expected=initial;
            auto start=std::chrono::steady_clock::now();
            reference_submit(repeat,expected,640,480,true,true,false,false,false,1);
            auto oracle_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
            start=std::chrono::steady_clock::now();
            bool inserted=cache.submit(repeat,d,actual,true);
            auto cold_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
            check(inserted&&cache.misses()==1&&matches(actual,expected),"M38 replay cold result matches independent oracle");
            actual=initial;start=std::chrono::steady_clock::now();
            bool hit=cache.submit(repeat,d,actual,true);
            auto hit_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
            check(hit&&cache.hits()==1&&matches(actual,expected),"M38 exact input replay skips full rasterization");
            std::printf("BENCH M38 640x480 shader oracle=%lld us cache_miss=%lld us cache_hit=%lld us bytes=%u\n",
                (long long)oracle_us,(long long)cold_us,(long long)hit_us,unsigned(cache.bytes()));
            if(argc>1){
                std::ofstream ppm(std::string(argv[1])+".m38-texture.ppm",std::ios::binary);
                ppm<<"P6\n640 480\n255\n";for(auto c:actual.color.rgba){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
                check(bool(ppm),"M38 exact replay textured reference image");
            }
            // Native color can be stale; a proven full opaque replay replaces
            // it and preserves non-color inputs without reading it back.
            ReferenceSurface stale=initial;
            std::fill(stale.color.rgba.begin(),stale.color.rgba.end(),0xffaabbcc);
            check(cache.replay_full_color(repeat,d,stale,true)&&matches(stale,expected),
                "M38 full-color replay does not depend on prior color");
            p->uniforms.values[511][2]=.4f; // no address-op in the shader
            actual=initial;auto hits=cache.hits();cache.submit(repeat,d,actual,true);
            check(cache.hits()==hits+1&&matches(actual,expected),"M38 unrelated uniform changes do not invalidate exact replay");
            auto changed=std::make_shared<const Texture>(Texture{4,4,std::vector<uint32_t>(16,0xff886644)});
            p->samplers[0].texture=changed;repeat.textures.push_back(changed);
            actual=expected=initial;reference_submit(repeat,expected,640,480,true,true,false,false,false,1);
            auto misses=cache.misses();
            check(cache.submit(repeat,d,actual,true)&&cache.misses()==misses+1&&matches(actual,expected),"M38 changed immutable texture invalidates cache");
            // Change viewport/scissor and use blending + depth tests, then
            // exercise both exact replay and dependency invalidation.
            d.scissor=Scissor{10,10,620,450};d.blend=Blend::alpha;d.depth=Depth::less_equal;
            d.stencil_front=d.stencil_back={Depth::always,StencilOp::keep,StencilOp::keep,StencilOp::replace,0x5a,255,0xf0};
            repeat.draws={d};actual=expected=initial;
            reference_submit(repeat,expected,640,480,true,true,false,false,false,1);
            check(cache.submit(repeat,d,actual,true)&&matches(actual,expected),"M38 blending and stencil dependencies preserved on replay miss");
            actual=initial;hits=cache.hits();
            check(cache.submit(repeat,d,actual,true)&&cache.hits()==hits+1&&matches(actual,expected),"M38 partial blended depth/stencil replay exact");
            actual=expected=initial;actual.color.rgba[50000]=expected.color.rgba[50000]=0xffcc8888;
            actual.depth[50000]=expected.depth[50000]=.1f;
            actual.stencil[50000]=expected.stencil[50000]=0xaa;
            reference_submit(repeat,expected,640,480,true,true,false,false,false,1);misses=cache.misses();
            check(cache.submit(repeat,d,actual,true)&&cache.misses()==misses+1&&matches(actual,expected),"M38 prior color/depth/stencil modifications invalidate replay");
            // No color export and no texture dependency: depth/stencil
            // only replay must not assume the input color is authoritative.
            auto saved_shader=p->pixel;p->pixel.reset();
            Draw depth_only=d;depth_only.color_mask=0;depth_only.blend=Blend::opaque;
            repeat.draws={depth_only};ReferenceDrawCache metadata_cache;
            ReferenceSurface seed=initial,meta=seed,meta_oracle=seed;
            reference_submit(repeat,meta_oracle,640,480,true,true,false,false,false,1);
            check(metadata_cache.submit(repeat,depth_only,meta,true)&&matches(meta,meta_oracle),
                  "M38 depth-only cache preserves oracle metadata");
            meta=seed;std::fill(meta.color.rgba.begin(),meta.color.rgba.end(),0xffda4433);
            meta_oracle=meta;
            reference_submit(repeat,meta_oracle,640,480,true,false,false,false,false,1);
            check(metadata_cache.submit(repeat,depth_only,meta,false)&&metadata_cache.hits()==1&&matches(meta,meta_oracle),
                  "M38 depth-only replay leaves color untouched and clears untracked writes");
            p->pixel=saved_shader;
            check(cache.bytes()<=8*1024*1024,"M38 replay retains bounded memory");
            auto prior_hits=cache.hits();auto prior_misses=cache.misses();
            cache.trim();
            check(cache.bytes()==0&&cache.hits()==prior_hits&&cache.misses()==prior_misses&&matches(actual,expected),
                "M42 pressure reclaim frees replay snapshots without changing authoritative planes or counters");
            if(argc>1){
                std::ofstream ppm(std::string(argv[1])+".m38-replay.ppm",std::ios::binary);
                ppm<<"P6\n640 480\n255\n";for(auto c:actual.color.rgba){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
                check(bool(ppm),"M38 replay synthetic image");
            }
        }
        // Same shader family, no title patterns: half-texel offsets and
        // unnormalized coordinate flag travel independently to samplers.
        auto shifted=std::make_shared<std::vector<uint32_t>>(*multi);
        (*shifted)[3]|=1u<<25;(*shifted)[5]|=(2u<<16)|(31u<<21);
        auto offset_program=decode_program(shifted,false,error);
        bool offset_ok=false;
        if(offset_program){
            ShaderBindings b{&u,&offset_ok,nullptr,[](const void* ctx,unsigned slot,float,float,int,int,bool unnorm,float ox,float oy){
                if(slot==0)*const_cast<bool*>(static_cast<const bool*>(ctx))=unnorm&&ox==1.f&&oy==-.5f;
                return ShaderVec{1,1,1,1};
            }};
            (void)execute_program(*offset_program,b,0,&input);
        }
        check(offset_program&&offset_ok,"signed half-texel and unnormalized fetch operands");
        auto bad=shader({1u|(1u<<12),0x2000u,0,write_export|mask|retain,0,31u<<24});
        check(!decode_program(bad,false,error)&&!error.empty(),"unknown shader ALU remains explicit failure");
        if(program&&textures){
            Frame f=clear_frame(0xff101010);
            auto pp=std::make_shared<ProgrammableDraw>();
            pp->pixel=program;pp->uniforms=u;pp->uniforms.values[0][3]=1;
            pp->varying_mask=3;pp->first_vertex=uint32_t(f.vertices.size());
            for(auto pos:{ShaderVec{-1,1,.3f,1},ShaderVec{2,2,.6f,2},ShaderVec{-1,-1,.3f,1}}){
                ShaderVertex sv{pos,input};pp->vertices.push_back(sv);f.vertices.push_back({0,0,0,0xffffffff,0,0});
            }
            Draw d{uint32_t(f.indices.size()),3,Material::color,Blend::opaque,true};d.programmable=pp;
            for(unsigned k=0;k<3;++k)f.indices.push_back(uint16_t(pp->first_vertex+k));
            f.draws.push_back(d);ReferenceSurface surface;reference_submit(f,surface,32,32,false);
            auto pixel=surface.color.rgba[3*32+3];
            check(std::abs(int(pixel&255)-38)<=1&&std::abs(int(pixel>>24)-77)<=1&&
                  surface.color.rgba[31*32+31]==0xff101010,"programmable rasterization with non-unit W");
            if(argc==2){
                auto gradient=std::make_shared<ProgrammableDraw>(*pp);
                gradient->vertices[0].varying[0]={.1f,.7f,.9f,1};
                gradient->vertices[1].varying[0]={.9f,.1f,.3f,1};
                gradient->vertices[2].varying[0]={.3f,.9f,.1f,1};
                gradient->vertices[0].varying[1]={.8f,.8f,.8f,.8f};
                gradient->vertices[1].varying[1]={.4f,.4f,.4f,.4f};
                gradient->vertices[2].varying[1]={1,1,1,1};
                f.draws.back().programmable=gradient;
                reference_submit(f,surface,320,180,false);
                std::ofstream ppm(std::string(argv[1])+".m27-programmable.ppm",std::ios::binary);
                ppm<<"P6\n320 180\n255\n";
                for(uint32_t c:surface.color.rgba){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
                check(bool(ppm),"programmable shader reference image");
                f.draws.back().programmable=pp;
            }

            auto copied=std::make_shared<ProgrammableDraw>(*pp);copied->pixel=textures;
            auto t0=std::make_shared<const Texture>(Texture{1,1,{0xff804020}}),t1=std::make_shared<const Texture>(Texture{1,1,{0x80808080}});
            f.textures={t0,t1};copied->samplers[0].texture=t0;copied->samplers[1].texture=t1;
            f.draws.back().programmable=copied;reference_submit(f,surface,32,32,false);
            pixel=surface.color.rgba[3*32+3];
            check(std::abs(int(pixel&255)-16)<=1&&std::abs(int(pixel>>24)-128)<=1,"programmable actual two-texture raster sampling");
            f.draws.back().alpha_test=Depth::greater;f.draws.back().alpha_ref=.75f;
            reference_submit(f,surface,32,32,false);
            check(surface.color.rgba[3*32+3]==0xff101010&&surface.depth[3*32+3]==1.f,"alpha test rejects before color/depth update");
            // Depth clipping disabled: retain the screening triangle
            // even beyond Z clip range, clamp depth after interpolation.
            f.draws.back().alpha_test.reset();
            auto far=std::make_shared<ProgrammableDraw>(*pp);
            for(auto& v:far->vertices)v.position[2]=1.4f*v.position[3];
            f.draws.back().programmable=far;
            reference_submit(f,surface,32,32,false);
            check(surface.color.rgba[3*32+3]==0xff101010,"enabled clip rejects out-of-range Z");
            f.draws.back().depth_clamp=true;
            reference_submit(f,surface,32,32,false);
            check(surface.color.rgba[3*32+3]!=0xff101010&&surface.depth[3*32+3]==1.f,
                "disabled clip preserves fragment and clamps D24 depth");
            f.draws.back().depth_clamp=false;
            // Real sampling of the base texture through the programmable
            // path. White border and mirror-once are observably distinct.
            for(auto& v:copied->vertices)v.varying[0]={-1.25f,0.5f,0,1};
            f.draws.back().programmable=copied;
            copied->samplers[0].u=Address::border;copied->samplers[0].border=0xffffffff;
            copied->samplers[0].min_filter=Filter::linear;
            reference_submit(f,surface,32,32,false);
            auto border_pixel=surface.color.rgba[3*32+3];
            copied->samplers[0].u=Address::mirror_once;
            reference_submit(f,surface,32,32,false);
            check((border_pixel&255)==128&&(surface.color.rgba[3*32+3]&255)==16,
                "programmable border and mirror-once sampling with mixed filters");

        }
        // Exhaust the independent VTE enables (64) and W, XY, Z
        // formats (8), both clip modes, both depth conventions. Check
        // reconstructed perspective and viewport against direct math.
        {
            bool exact=true;
            constexpr float W=2.5f,x=.3f,y=-.4f,z=.6f;
            for(unsigned mask=0;mask<64;++mask)for(unsigned fmt=0;fmt<8;++fmt)
                for(bool disabled:{false,true})for(bool dx:{false,true}){
                    Viewport guest{mask&1?23.f:1.f,mask&2?30.f:0.f,mask&4?-19.f:1.f,
                        mask&8?24.f:0.f,mask&16?.3f:1.f,mask&32?.2f:0.f};
                    XenosViewport plan{guest,mask|(fmt<<8),disabled,dx};
                    ShaderVec in{x*(fmt&1?1:W),y*(fmt&1?1:W),z*(fmt&2?1:W),fmt&4?W:1/W};
                    auto p=plan.lower(in,64,48);auto v=plan.raster(64,48);
                    exact&=equal(p[3],W)&&equal(p[0]/W*v.xs+v.xo,x*guest.xs+guest.xo)&&
                        equal(p[1]/W*v.ys+v.yo,y*guest.ys+guest.yo)&&
                        equal(p[2]/W*v.zs+v.zo,z*guest.zs+guest.zo);
                }
            check(exact,"2048 viewport-enable/input-format/clip/depth lowering combinations");
        }
        // Full ring/draw bridge with two varyings and packed mini fetch.
        auto vs=shader({
            1u|(4u<<12)|(5u<<16),0x2000u,0,
            (1u<<12)|(1u<<19),0xa88u|(57u<<16),4,
            (2u<<12)|(1u<<19),0x688u|(6u<<16)|(1u<<30),3u<<8,
            62u|write_export|mask|retain,0,(1u<<16)|(1u<<8)|maxv|(3u<<30),
            write_export|mask|retain,0,(2u<<16)|(2u<<8)|maxv|(3u<<30)});
        auto vp=decode_program(vs,true,error);
        check(vp&&vp->vertex_slots.test(0)&&vp->varying_mask==1,"generic vertex full and mini fetch decoder");
        auto unpatched=std::make_shared<std::vector<uint32_t>>(*vs);
        (*unpatched)[3]|=(31u<<20)|(2u<<25);(*unpatched)[4]&=~(63u<<16);(*unpatched)[5]=0;
        auto offline=decode_program(unpatched,true,error,true);
        check(!decode_program(unpatched,true,error)&&offline&&offline->requires_vertex_patch,"offline fetch template accepted only by structural audit");
        if(offline)rejects([&]{(void)execute_program(*offline,binding);},"unpatched offline shader cannot execute");

        auto mem=std::make_unique<GuestMemory>(512*1024);PhysicalArena physical(*mem);GpuRing ring(*mem,physical);
        ReferenceTargetRenderer backend;EdramBridge bridge(backend,true);
        auto v=physical.allocate(0x10000,4,0,0xffffffff,4096),paddr=physical.physical_address(v);
        ring.initialize(paddr,9);ring.set_draw_sink(&bridge);uint32_t at=0;
        auto emit=[&](uint32_t w){mem->store<uint32_t>(v+4*(at++%1024),w);};
        auto upload=[&](uint32_t stage,const GpuRing::Shader& w){
            emit(0xc0002b00u|(uint32_t(w->size()+1)<<16));emit(stage);emit(uint32_t(w->size()));
            for(auto n:*w)emit(n);
        };
        auto set=[&](uint32_t r,uint32_t value){if(!ring.write_register(r,value))throw std::runtime_error("fixture register");};
        auto bits=[](float f){uint32_t w;std::memcpy(&w,&f,4);return w;};
        upload(0,vs);upload(1,ps);
        float vertices[]={-1,1,.3f,1,1,.3f,-1,-1,.3f};
        for(unsigned n=0;n<3;++n){
            for(unsigned k=0;k<3;++k)mem->store<uint32_t>(v+0x2000+16*n+4*k,bits(vertices[3*n+k]));
            mem->store<uint32_t>(v+0x2000+16*n+12,0x80604020);
        }
        set(0x4800,(paddr+0x2000)|3);set(0x4801,12u*4|2);
        set(0x2000,32);set(0x2001,0);set(0x2002,32);
        set(0x200e,0);set(0x200f,32|(32u<<16));set(0x2080,0);set(0x2081,0);set(0x2082,32|(32u<<16));
        set(0x2104,15);set(0x210f,bits(16));set(0x2110,bits(16));set(0x2111,bits(-16));set(0x2112,bits(16));
        set(0x2113,bits(1));set(0x2114,0);set(0x2200,0);set(0x2201,0x10001);set(0x2202,0);
        set(0x2205,0);set(0x2206,0x3f);set(0x2208,4);set(0x2302,5);
        set(0x2307,0xff000);set(0x2308,0xff100);
        set(0x4403,0);for(unsigned k=0;k<4;++k)set(0x4404+k,bits(.1f));
        emit(0xc0003600);emit(0x00030084);emit(0xc0002600);emit(0);
        ring.submit(at%1024);auto status=ring.pump();
        if(status.state!=GpuRing::State::idle)std::cerr<<ring.pending_packet()<<"\n";
        check(status.state==GpuRing::State::idle&&bridge.submissions()==1,"generic PM4 draw retires through EDRAM");
        if(status.state==GpuRing::State::idle){
            auto image=backend.snapshot({0,32,32,32,32});auto color=image.rgba[3*32+3];
            check(std::abs(int(color&255)-58)<=1&&std::abs(int(color>>24)-154)<=1,
                  "guest packed stream and PS constants reach framebuffer");
        }
        // The reported M27 state has raw W, all viewport transform bits
        // disabled, guest clipping off, D3D pixel centers. Reproduce it
        // with original synthetic shaders/vertices, then resolve color.
        set(0x2204,0x90000);set(0x2206,0x400);set(0x2205,0x18000);set(0x2302,4);
        auto plan=xenos_viewport(ring);
        check(plan.clip_disabled&&plan.control==0x400&&plan.guest==Viewport{1,.5f,1,.5f,1,0},
              "M27 viewport registers ignore stale viewport and retain half-pixel offset");
        const float screen_vertices[]={2,2,.3f,26,2,.3f,2,26,.3f};
        for(unsigned n=0;n<3;++n)for(unsigned k=0;k<3;++k)
            mem->store<uint32_t>(v+0x2000+16*n+4*k,bits(screen_vertices[3*n+k]));
        set(0x4404,bits(.4f));set(0x4405,bits(.2f));set(0x4406,bits(.1f));set(0x4407,bits(.1f));
        emit(0xc0003600);emit(0x00030084);emit(0xc0002600);emit(0);
        ring.submit(at%1024);status=ring.pump();
        if(status.state!=GpuRing::State::idle)std::cerr<<ring.pending_packet()<<"\n";
        check(status.state==GpuRing::State::idle&&bridge.submissions()==2,
              "M27 raw-W clip-disabled PM4 draw retires");
        if(status.state==GpuRing::State::idle){
            auto image=backend.snapshot({0,32,32,32,32});auto color=image.rgba[8*32+8];
            check(std::abs(int(color&255)-134)<=1&&image.rgba[31*32+31]==0xff000000,
                  "clip-disabled pixel geometry survives original clip bounds");
            if(argc==2){
                std::ofstream ppm(std::string(argv[1])+".m28-screen.ppm",std::ios::binary);
                ppm<<"P6\n32 32\n255\n";
                for(auto c:image.rgba){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
                check(bool(ppm),"clip-disabled PM4 reference image");
            }
        }
        // Exact logged New Game command (DRAW_INDX, auto indexed
        // five-vertex LINE_STRIP). Use original synthetic shader/vertices,
        // never the title microcode. Verify PM4 retirement and geometry.
        const float outline[]={3,3,.3f,23,3,.3f,23,23,.3f,3,23,.3f,3,3,.3f};
        for(unsigned n=0;n<5;++n){
            for(unsigned k=0;k<3;++k)mem->store<uint32_t>(v+0x2000+16*n+4*k,bits(outline[3*n+k]));
            mem->store<uint32_t>(v+0x2000+16*n+12,0x80604020);
        }
        set(0x4801,20u*4|2);
        emit(0xc0012201);emit(0);emit(0x00050083);emit(0xc0002600);emit(0);
        ring.submit(at%1024);status=ring.pump();
        check(status.state==GpuRing::State::idle,"M58 exact five-vertex LINE_STRIP PM4 retires");
        XenosDrawBridge lines;lines.enable_programmable();lines.begin(0xff000000,32,32,false);
        GpuRing::DrawPacket line{};line.primitive=3;line.source=2;line.count=5;line.index_bytes=2;
        check(lines.draw(ring,line),"M58 programmable line strip accepted");
        auto stroked=lines.finish();lines.retire();
        check(stroked.draws.size()==1&&stroked.indices.size()==24&&stroked.draws[0].programmable->vertices.size()==21,
              "M58 four stroke quads preserve original five vertex evaluations");
        auto stroke_pixels=reference_draw(stroked,32,32);
        auto painted=std::count_if(stroke_pixels.begin(),stroke_pixels.end(),[](uint32_t c){return c!=0xff000000u;});
        check(painted>=60&&painted<=100&&stroke_pixels[12*32+12]==0xff000000u,
            "M58 strokes cover outline, not filled rectangle");
        if(argc==2){
            std::ofstream ppm(std::string(argv[1])+".m58-line-strip.ppm",std::ios::binary);
            ppm<<"P6\n32 32\n255\n";
            for(auto c:stroke_pixels){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
        }
        for(unsigned primitive:{2u,12u}){
            lines.begin(0xff000000,32,32,false);line.primitive=primitive;line.count=4;
            check(lines.draw(ring,line),"M58 line list/loop supported");
            auto result=lines.finish();lines.retire();
            check(result.indices.size()==(primitive==2?12u:24u),"M58 line list/loop segment count");
        }
        // Original synthetic mesh: execute native palette/address work
        // through the real PM4/Xenos draw bridge, never a title model.
        auto mesh=shader({
            1u|(6u<<12)|(5u<<16),0x2000u,0,
            (1u<<12)|(1u<<19),0xa88u|(57u<<16),4,
            (2u<<12)|(1u<<19),0x688u|(6u<<16)|(1u<<30),3u<<8,
            retain,64u<<16,(29u<<24)|(1u<<31), // a0 from vertex index
            1u|mask|retain,0xa0000000u,(1u<<24)|(1u<<31)|(1u<<16), // relative palette
            62u|write_export|mask|retain,0,(1u<<16)|(1u<<8)|maxv|(3u<<30),
            write_export|mask|retain,0,(2u<<16)|(2u<<8)|maxv|(3u<<30)});
        upload(0,mesh);ring.submit(at%1024);
        check(ring.pump().state==GpuRing::State::idle,"M77 palette mesh shader upload");
        for(unsigned n=0;n<256;++n){
            const float scale=.9f+float(n%8)/80.f;
            set(0x4000+4*n,bits(scale));set(0x4001+4*n,bits(scale));
            set(0x4002+4*n,bits(1.f));set(0x4003+4*n,bits(1.f));
        }
        for(unsigned n=0;n<384;++n){
            const unsigned tri=n/3,corner=n%3;
            float x=float(2+(tri%16)*7+(corner==1?5:0)),y=float(2+(tri/16)*11+(corner==2?8:0));
            const uint32_t addr=v+0x2000+16*n;
            mem->store<uint32_t>(addr,bits(x));mem->store<uint32_t>(addr+4,bits(y));mem->store<uint32_t>(addr+8,bits(.3f));
            mem->store<uint32_t>(addr+12,uint32_t(0xff000000u|((tri*19u&255u)<<16)|((tri*11u&255u)<<8)|(tri*7u&255u)));
        }
        set(0x4801,384u*16|2);set(0x200f,128|(96u<<16));set(0x2082,128|(96u<<16));
        XenosDrawBridge native_mesh,oracle_mesh;
        native_mesh.enable_programmable();oracle_mesh.enable_programmable();oracle_mesh.enable_native_vertex(false);
        native_mesh.begin(0xff101010,128,96,false);oracle_mesh.begin(0xff101010,128,96,false);
        GpuRing::DrawPacket model{};model.primitive=4;model.source=2;model.count=384;model.index_bytes=2;
        // M78: the native SDK encoder emits a real indexed command into
        // the live ring. Compare against the independent auto-index oracle
        // over the same synthetic palette/skinning inputs.
        constexpr uint32_t sdk_device=0x28000000u,sdk_index=sdk_device+0x4000;
        check(mem->commit(sdk_device,0x5000),"M78 native SDK device");
        auto sdk_put=[&](unsigned offset,uint32_t value){mem->store<uint32_t>(sdk_device+offset,value);};
        sdk_put(48,v+4*(at%1024)-4);sdk_put(52,v+4096);sdk_put(56,v+4096-128);
        sdk_put(12812,sdk_index);
        mem->store<uint32_t>(sdk_index,0);mem->store<uint32_t>(sdk_index+24,v+0x4000);
        std::array<uint8_t,768> dma_indices{};
        for(unsigned i=0;i<384;++i){dma_indices[i*2]=uint8_t(i);dma_indices[i*2+1]=uint8_t(i>>8);}
        mem->write(v+0x4000,dma_indices.data(),dma_indices.size());
        const auto generated=native_d3d_indexed(*mem,sdk_device,4,0,0,384);
        check(generated&&generated->words==7,"M78 native SDK generates indexed PM4");
        ring.set_draw_sink(&native_mesh);
        bool native_ok=false;
        if(generated){
            at+=generated->words;ring.submit(at%1024);
            const auto progress=ring.pump();native_ok=progress.state==GpuRing::State::idle;
            if(!native_ok)std::cerr<<ring.pending_packet()<<"\n";
        }
        ring.set_draw_sink(&bridge);
        const bool oracle_ok=oracle_mesh.draw(ring,model);
        const bool mesh_ok=native_ok&&oracle_ok;
        if(!mesh_ok)std::cerr<<"M77 mesh native "<<native_ok<<" "<<native_mesh.failure_detail()<<" oracle "<<oracle_ok<<" "<<oracle_mesh.failure_detail()<<"\n";
        else if(native_mesh.native_vertex_draws()!=1)std::cerr<<"M77 mesh no native plan: "<<native_mesh.native_vertex_fallbacks()<<" fallback\n";
        check(mesh_ok&&native_mesh.native_vertex_draws()==1&&native_mesh.native_vertex_count()==384,"M77 actual PM4 mesh uses native vertex plan");
        if(mesh_ok){
            auto native_frame=native_mesh.finish(),oracle_frame=oracle_mesh.finish();
            native_mesh.retire();oracle_mesh.retire();
            const auto& a=native_frame.draws[0].programmable->vertices;
            const auto& b=oracle_frame.draws[0].programmable->vertices;
            check(a.size()==b.size()&&!std::memcmp(a.data(),b.data(),a.size()*sizeof(ShaderVertex)),"M77 native palette vertex exports bitwise exact");
            auto actual=reference_draw(native_frame,128,96),expected=reference_draw(oracle_frame,128,96);
            check(actual==expected&&std::count_if(actual.begin(),actual.end(),[](uint32_t x){return (x&0xffffffu)!=0;})>100,"M77 native and original mesh reference pixels equal");
            if(argc==2){
                std::ofstream ppm(std::string(argv[1])+".m78-native-indexed-mesh.ppm",std::ios::binary);
                ppm<<"P6\n128 96\n255\n";
                for(auto c:actual){char rgb[]={char(c),char(c>>8),char(c>>16)};ppm.write(rgb,3);}
                check(bool(ppm),"M78 native SDK indexed mesh reference image");
            }
        }
        // Real register field layout, independently authored texture
        // headers: all two-dimensional clamp modes and level-zero filters.
        set(0x4801,0x1fb90086u);set(0x4802,639|(479u<<13));
        set(0x4803,(0x688u<<1)|(1u<<19)|(2u<<23));set(0x4804,(7u<<6)|(17u<<12));
        set(0x4805,0x1fa00201u);
        bool sampler_ok=true;
        for(unsigned a=0;a<8;++a)for(unsigned b=0;b<8;++b){
            set(0x4800,0x85000002u|(a<<10)|(b<<13));
            constexpr Address modes[]={Address::repeat,Address::mirror,Address::clamp,Address::mirror_once,
                Address::halfway,Address::mirror_halfway,Address::border,Address::mirror_border};
            auto desc=texture_fetch(ring,0);
            sampler_ok&=desc.physical==0x1fb90000u&&desc.pitch==640&&desc.width==640&&desc.height==480&&
                desc.address_u==modes[a]&&desc.address_v==modes[b]&&desc.filter==Filter::linear&&
                desc.min_filter==Filter::point&&desc.border==0xffffffffu;
        }
        check(sampler_ok,"64 sampler address pairs and independent base-map min/mag");
        set(0x4803,(0x688u<<1));check(texture_fetch(ring,0).width==640,"base-level approximation accepts eligible mip chain");
        set(0x4804,(7u<<6)|(1u<<2));rejects([&]{(void)texture_fetch(ring,0);},"nonzero minimum LOD needs mip data");
        set(0x4804,(7u<<6)|(17u<<12));
        set(0x4803,(0x688u<<1)|(2u<<23));set(0x4805,0x200u|0x800u);
        auto packed=texture_fetch(ring,0);
        check(packed.packed&&packed.width==640&&packed.height==480,"packed flag is inert before the mip tail");
        set(0x4803,(0x688u<<1)); // implicit mip filter, but no mip data address
        check(texture_fetch(ring,0).packed,"absent mip page reduces sampling to base level");
        // Null texture groups are also used as vertex fetch registers.
        // No pointer from them may reach the guest texture reader.
        for(unsigned type:{0u,1u,3u}){
            set(0x4800,0x85000000u|type);
            auto missing=texture_fetch(ring,0,true);
            check(missing.unbound&&texture_extent(missing)==0&&read_texture(ring,missing).rgba==std::vector<uint32_t>{0},
                "M41 invalid/vertex/null texture yields transparent resource without dereference");
            rejects([&]{(void)texture_fetch(ring,0);},"M41 strict fixed-function path refuses unbound texture");
        }
        // The title's type-zero SetTexture(NULL) descriptor retains a
        // mapped texture. Android 0201 and ReXGlue keep sampling it.
        const auto retained_address=paddr+0x4000;
        auto* retained_bytes=ring.physical_write(retained_address,4096);
        for(unsigned j=0;j<4096;++j)retained_bytes[j]=uint8_t(j*13+7);
        set(0x4800,0x80404802u);set(0x4801,retained_address|6);
        set(0x4802,31|(31u<<13));set(0x4803,(0x688u<<1));set(0x4804,0);set(0x4805,0x200);
        auto valid_fetch=texture_fetch(ring,0);auto valid_image=read_texture(ring,valid_fetch);
        set(0x4800,0x80404800u);
        auto retained_fetch=texture_fetch(ring,0,true);
        check(!retained_fetch.unbound&&retained_fetch.physical==retained_address&&
            read_texture(ring,retained_fetch).rgba==valid_image.rgba,"M58 mapped type-zero texture keeps exact content");
        check(!texture_fetch(ring,0).unbound,"M58 specialized shader may use retained texture too");
        set(0x4802,31|(959u<<13));
        rejects([&]{(void)texture_fetch(ring,0,true);},"M58 retained texture cannot overflow physical address bounds");
        set(0x4802,31|(31u<<13));
        set(0x4800,0x80404801u);check(texture_fetch(ring,0,true).unbound,"M58 invalid vertex type is not a retained texture");
        set(0x4800,0x85000002u);set(0x4802,639|(479u<<13));
        set(0x4803,(0x688u<<1));set(0x4804,(7u<<6)|(17u<<12));
        set(0x4800,0x85000002u);set(0x4801,0);set(0x4805,0);
        check(texture_fetch(ring,0,true).unbound,"M41 valid-type descriptor with no backing binds transparent null");
        set(0x4800,0x85000002u);set(0x4805,0x200);
        const unsigned alias_formats[]={9,14,50,51,52,53,54,62};
        const TextureFormat alias_expected[]={TextureFormat::r8,TextureFormat::rgba8,TextureFormat::rgba8,
            TextureFormat::bc1,TextureFormat::bc2,TextureFormat::bc3,TextureFormat::rgb10a2,TextureFormat::rgba8};
        for(unsigned i=0;i<8;++i){
            set(0x4801,0x1fb90080u|alias_formats[i]);
            check(texture_fetch(ring,0).format==alias_expected[i],"M41 ReXGlue-equivalent base storage format aliases");
        }
        set(0x4801,0x1fb90086);set(0x4800,0x85000102); // signed W
        set(0x4803,(0xa88u<<1)); // RGB + literal one, W unused
        check(texture_fetch(ring,0).format==TextureFormat::rgba8,"M41 ignore signedness of unswizzled source channel");
        set(0x4803,(0x688u<<1));
        rejects([&]{(void)texture_fetch(ring,0,true);},"M41 actual unsupported signed conversion remains explicit");
        try{(void)texture_fetch(ring,0,true);check(false,"M41 rich texture error");}
        catch(const std::invalid_argument& e){check(std::string(e.what()).find("slot=0 type=2 dim=1 sign=40 fmt=6 raw=")!=std::string::npos,"M41 precise rejected texture header");}


    }
    // Host reference consumes the same indexed packet as native GXM.
    {
        auto frame=render::test_scene();
        auto pixels=render::reference_draw(frame);
        check(pixels.size()==960*544&&pixels[0]!=pixels[543*960],"544p gradient packet");
        check(pixels[270*960+480]!=pixels[160*960+120],"texture and layered geometry drawn");
        std::vector<uint32_t> padded(render::display_pitch*render::height,0xffaa55cc);
        for(unsigned y=0;y<render::height;++y)std::copy_n(pixels.data()+y*render::width,render::width,padded.data()+y*render::display_pitch);
        auto status=render::status_frame(padded.data(),render::display_pitch);
        check(render::reference_draw(status)==pixels,"status texture strips display padding and preserves pixels");
        auto bad=frame;bad.indices[0]=65535;
        rejects([&]{render::validate(bad);},"reject invalid GPU indices");
        bad=frame;bad.texture.width=65535;
        rejects([&]{render::validate(bad);},"reject invalid texture extent");
        bad=frame;bad.draws[0].count=UINT32_MAX;
        rejects([&]{render::validate(bad);},"reject invalid draw range");
        if(argc==2){
            std::ofstream ppm(std::string(argv[1])+".gxm-reference.ppm",std::ios::binary);
            ppm<<"P6\n960 544\n255\n";
            for(uint32_t color:pixels){char rgb[]={char(color),char(color>>8),char(color>>16)};ppm.write(rgb,3);}
            check(bool(ppm),"host reference frame saved");
        }
    }
    {
        using namespace render;
        // The title trace repeatedly cleared a 12 MiB texture cache.
        // Eight 512x512 RGBA images formerly needed 16 MiB with
        // duplicate raw guest bytes. M61 stores only 8 MiB. Exercise 535
        // pressure notifications, with real byte
        // checks rather than content hashes or generation assumptions.
        auto mem=std::make_unique<GuestMemory>(16*1024*1024);
        PhysicalArena physical(*mem);GpuRing ring(*mem,physical);
        constexpr uint32_t count=8,extent=512*512*4;
        auto v=physical.allocate(count*extent,4,0,0xffffffff,4096);
        auto p=physical.physical_address(v);
        const auto before=render_storage_stats();
        {
            XenosDrawBridge bridge;
            std::array<TextureFetch,count> fetch{};
            std::array<std::shared_ptr<const Texture>,count> originals{};
            std::vector<uint32_t> raw(extent/4);
            bool exact=true;
            for(unsigned i=0;i<count;++i){
                std::fill(raw.begin(),raw.end(),0xff000000u|i*0x010203u);
                mem->write(v+i*extent,raw.data(),extent);
                fetch[i].physical=p+i*extent;fetch[i].width=fetch[i].height=fetch[i].pitch=512;
                fetch[i].swizzle=0x688;fetch[i].format=TextureFormat::rgba8;
                originals[i]=bridge.scanout(ring,fetch[i]);
                void* base=nullptr;size_t capacity=0;
                exact&=render_storage_range(originals[i]->rgba.data(),extent,base,capacity)&&
                    reinterpret_cast<uintptr_t>(originals[i]->rgba.data())%64==0;
            }
            const auto loaded=render_storage_stats();
            auto start=std::chrono::steady_clock::now();
            for(unsigned frame=0;frame<535;++frame){
                bridge.trim_optional_caches();
                for(unsigned i=0;i<count;++i)exact&=bridge.scanout(ring,fetch[i])==originals[i];
            }
            const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-start).count();
            check(exact&&bridge.texture_decodes()==count&&bridge.texture_evictions()==0&&
                loaded.used==before.used+count*extent&&bridge.cached_texture_bytes()==count*extent,"M47/M61 pooled cache survives 535 pressure events with exact single-copy image keys");
            std::cout<<"M47 CACHE PRESSURE: "<<535*count<<" lookups, "<<bridge.texture_decodes()
                <<" decodes, "<<bridge.texture_evictions()<<" evictions, "<<elapsed<<" ms\n";
            // Direct aliases must remain immutable when guest memory
            // changes, even when the old allocation remains externally held.
            uint32_t changed=0xffcafeba;
            mem->write(v,&changed,4);
            auto fresh=bridge.scanout(ring,fetch[0]);
            check(fresh!=originals[0]&&fresh->rgba[0]==changed&&originals[0]->rgba[0]==0xff000000u&&
                bridge.texture_decodes()==count+1,"M47 exact invalidation preserves old GPU texture lease");
        }
        const auto after=render_storage_stats();
        check(after.used==before.used&&after.largest_free==before.largest_free&&after.fallback==before.fallback,
              "M47 arena coalesces released cache generations without heap fallback");
        {
            // Saturate the arena to exercise bounded fallback, then
            // release out of order and prove adjacent spans coalesce.
            std::array<RenderBuffer<uint8_t>,16> slots;
            for(auto& slot:slots)slot.resize(2*1024*1024);
            const auto saturated=render_storage_stats();
            RenderBuffer<uint8_t> overflow(2*1024*1024);
            const auto full=render_storage_stats();
            check(full.fallback>saturated.fallback&&overflow.size()==2*1024*1024,
                  "M47 pool exhaustion falls back rather than corrupting live storage");
            for(unsigned i=0;i<16;i+=2)RenderBuffer<uint8_t>().swap(slots[i]);
            for(unsigned i=1;i<16;i+=2)RenderBuffer<uint8_t>().swap(slots[i]);
        }
        check(render_storage_stats().used==before.used&&render_storage_stats().largest_free==before.largest_free,
              "M47 fragmented pool restores contiguous free span");
    }
    {
        using namespace render;
        // Reused 8 MiB set plus a scan stream that exceeds the entire budget.
        // An LRU would lose every hot identity on each pass. One changing
        // address is deliberate: admission cannot use descriptor identity
        // alone, and external leases must retain old pixels.
        constexpr unsigned hot=8,extent=512*512*4;
        GuestMemory mem((hot+1)*extent+65536);
        PhysicalArena physical(mem);GpuRing ring(mem,physical);
        auto v=physical.allocate((hot+1)*extent,4,0,0xffffffff,4096);
        auto pa=physical.physical_address(v);
        XenosDrawBridge bridge;std::array<TextureFetch,hot+1> fetch{};
        std::array<std::shared_ptr<const Texture>,hot> held{};
        std::vector<uint32_t> raw(extent/4);
        for(unsigned i=0;i<=hot;++i){
            auto& d=fetch[i];d.physical=pa+i*extent;d.width=d.height=d.pitch=512;d.format=TextureFormat::rgba8;d.swizzle=0x688;
            raw.assign(raw.size(),0xff112200u+i);mem.write(v+i*extent,raw.data(),extent);
            if(i<hot)held[i]=bridge.scanout(ring,d);
        }
        for(unsigned i=0;i<hot;++i)bridge.scanout(ring,fetch[i]);
        bool exact=true;unsigned cold=0;
        for(unsigned pass=0;pass<4;++pass){
            for(unsigned j=0;j<29;++j){
                raw[0]=0xffc00000u+(++cold);mem.write(v+hot*extent,raw.data(),extent);
                auto image=bridge.scanout(ring,fetch[hot]);exact&=image->rgba[0]==raw[0];
            }
            for(unsigned i=0;i<hot;++i)exact&=bridge.scanout(ring,fetch[i])==held[i];
        }
        check(exact&&bridge.texture_decodes()==hot+cold&&bridge.texture_protected_hits()>=4*hot&&
              bridge.cached_texture_bytes()<=20*1024*1024,
              "M63 protected cache survives 116 MiB scan and maintains immutable hot identity");
    }
    {
        using namespace render;
        // M62 observed a repeated 40-image scan exceeding the byte
        // budget with no resident hits. Synthetic over-budget cycles
        // must begin preserving recurring identities by the third pass.
        constexpr unsigned count=24,extent=512*512*4;
        GuestMemory mem(count*extent+65536);PhysicalArena physical(mem);GpuRing ring(mem,physical);
        auto v=physical.allocate(count*extent,4,0,0xffffffff,4096);auto pa=physical.physical_address(v);
        XenosDrawBridge bridge;std::array<TextureFetch,count> fetch{};
        std::vector<uint32_t> pixels(extent/4);bool exact=true;size_t second=0,third=0;
        for(unsigned i=0;i<count;++i){
            auto& d=fetch[i];d.physical=pa+i*extent;d.width=d.height=d.pitch=512;d.format=TextureFormat::rgba8;d.swizzle=0x688;
            std::fill(pixels.begin(),pixels.end(),0xff121200u+i);
            mem.write(v+i*extent,pixels.data(),extent);
        }
        for(unsigned pass=0;pass<4;++pass){
            auto before=bridge.texture_decodes();
            for(unsigned i=0;i<count;++i)exact&=bridge.scanout(ring,fetch[i])->rgba[0]==0xff121200u+i;
            if(pass==1)second=bridge.texture_decodes()-before;
            if(pass==2)third=bridge.texture_decodes()-before;
        }
        check(exact&&second<=count&&third<=count-8&&bridge.texture_protected_hits()>=16,
              "M63 recurring over-budget cyclic working set recovers at least eight hits per pass");
        std::printf("M63 cyclic cache: cold=%u second=%zu third=%zu total=%zu protected=%zu\n",count,second,third,bridge.texture_decodes(),bridge.texture_protected_hits());
    }
    {
        using namespace render;
        // More than the old 32-entry cap, but well within the exact byte
        // budget: repeated menu/model textures must keep their identity.
        constexpr unsigned count=64,extent=4096;
        GuestMemory mem(count*extent+65536);
        PhysicalArena physical(mem);GpuRing ring(mem,physical);
        auto v=physical.allocate(count*extent,4,0,0xffffffff,4096);
        auto pa=physical.physical_address(v);
        XenosDrawBridge bridge;
        std::array<TextureFetch,count> fetch{};
        std::array<std::shared_ptr<const Texture>,count> original{};
        for(unsigned i=0;i<count;++i){
            std::array<uint32_t,256> pixels;pixels.fill(0xff000000+i);
            mem.write(v+i*extent,pixels.data(),sizeof(pixels));
            auto& desc=fetch[i];desc.physical=pa+i*extent;desc.width=desc.height=16;desc.pitch=32;
            desc.format=TextureFormat::rgba8;desc.swizzle=0x688;
            original[i]=bridge.scanout(ring,desc);
        }
        bool exact=true;
        for(unsigned n=0;n<30;++n)for(unsigned i=0;i<count;++i)
            exact&=bridge.scanout(ring,fetch[i])==original[i];
        check(exact&&bridge.texture_decodes()==count&&bridge.texture_evictions()==0&&
            bridge.cached_texture_count()==count&&bridge.cached_texture_bytes()<1024*1024,
            "M59.1 64-texture working set avoids old 32-entry LRU thrash");
        const uint32_t changed=0xffaa55ff;mem.write(v,&changed,4);
        check(bridge.scanout(ring,fetch[0])!=original[0]&&original[0]->pixels()[0]==0xff000000,
            "M59.1 expanded cache retains immutable old texture lease after guest write");
    }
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
