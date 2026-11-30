// Local test only; no executable or extracted image is published to CI.
#include "vita_recomp/owned_image.hpp"
#include <cstdio>
#include <memory>
int main(int argc,char** argv) {
    if(argc!=2)return 2;
    try {
        auto m=std::make_unique<vita_recomp::GuestMemory>(32*1024*1024);
        auto layout=vita_recomp::load_verified_owned_image(argv[1],*m);
        auto stack=vita_recomp::allocate_guest_stack(*m,0x70000000,layout.stack_size);
        std::printf("MAPPED base=%08x image_bytes=%u entry=%08x stack=%u sp=%08x tls=%u imports=%u\n",
                    layout.image.base,layout.image.size,layout.image.entry,layout.stack_size,stack.sp,layout.tls_slots,layout.import_records);
        std::printf("MEM backing=%zu pages=%zu\n",m->committed_bytes(),m->mapped_pages());
        bool protected_code=false;
        try{m->store<uint8_t>(layout.image.entry,0);}catch(const vita_recomp::Fault& f){protected_code=f.code()==vita_recomp::FaultCode::protection;}
        std::printf("CODE READ-ONLY: %s\n",protected_code?"PASS":"FAIL");
        return protected_code?0:1;
    }catch(const std::exception& e){std::fprintf(stderr,"FAILED: %s\n",e.what());return 1;}
}
