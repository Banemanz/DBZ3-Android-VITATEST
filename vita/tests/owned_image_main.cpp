// Local test only; no executable or extracted image is published to CI.
#include "vita_recomp/owned_image.hpp"
#include "vita_recomp/kernel_abi.hpp"
#include <cstdio>
#include <memory>
int main(int argc,char** argv) {
    if(argc!=2)return 2;
    try {
        auto m=std::make_unique<vita_recomp::GuestMemory>(32*1024*1024);
        auto layout=vita_recomp::load_verified_owned_image(argv[1],*m);
        vita_recomp::KernelAbi kernel(*m);
        auto thread=kernel.bootstrap(layout);
        kernel.load_module(layout,"local.xex");

        auto stack=thread.stack;
        auto imports=vita_recomp::read_xex_imports(layout,*m);
        unsigned supported=0,variables=0,bound=0;
        for(const auto& i:imports){
            if(!i.thunk_address){++variables;for(auto& v:kernel.module().variables())if(v.library==i.library&&v.ordinal==i.ordinal)++bound;}
            else if((i.library=="xboxkrnl.exe"&&vita_recomp::KernelAbi::supports(i.ordinal))||(i.library=="xam.xex"&&vita_recomp::PlatformAbi::supports(i.ordinal)))++supported;
        }
        std::printf("BOOTSTRAP pcr=%08x kthread=%08x dynamic_tls=%08x imports=%zu supported=%u variables=%u available=%u\n",thread.pcr,thread.kthread,thread.dynamic_tls,imports.size(),supported,variables,bound);
        std::printf("MAPPED base=%08x image_bytes=%u entry=%08x stack=%u sp=%08x tls=%u imports=%u\n",
                    layout.image.base,layout.image.size,layout.image.entry,layout.stack_size,stack.sp,layout.tls_slots,layout.import_records);
        std::printf("MEM backing=%zu pages=%zu\n",m->committed_bytes(),m->mapped_pages());
        bool protected_code=false;
        try{m->store<uint8_t>(layout.image.entry,0);}catch(const vita_recomp::Fault& f){protected_code=f.code()==vita_recomp::FaultCode::protection;}
        std::printf("CODE READ-ONLY: %s\n",protected_code?"PASS":"FAIL");
        return protected_code?0:1;
    }catch(const std::exception& e){std::fprintf(stderr,"FAILED: %s\n",e.what());return 1;}
}
