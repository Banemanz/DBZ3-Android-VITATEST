#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/image_info.h>
#include "vita_recomp/local_aot.hpp"
#include "vita_recomp/kernel_exports.hpp"
#include "vita_recomp/media_install.hpp"
#include "vita_recomp/owned_image.hpp"
#include "vita_recomp/edram.hpp"
#include <memory>
extern const rex::PPCImageInfo PPCImageConfig;
namespace vita_recomp {
void run_local_aot(const std::string& root,const std::string& destination,render::TargetRenderer& backend,FILE* log){
    // Never execute on mere extracted-file presence; retain importer receipt
    // validation and the exact executable hash in load_verified_owned_image.
    std::string detail;
    if(!installed_media_ready(destination,detail))throw std::runtime_error("ORIGINAL DISC INSTALL REQUIRED");
    using Exec=Execution<PPCContext>;
    auto exec=std::make_unique<Exec>(160*1024*1024);
    auto layout=load_verified_owned_image(destination+"/yae3_xenon.xex",exec->memory);
    if(layout.image.base!=PPCImageConfig.image_base||layout.image.size!=PPCImageConfig.image_size)
        throw std::runtime_error("LINKED AOT IMAGE MISMATCH");
    // The linked mapping is terminated by {0,nullptr}; bound malicious or
    // broken inputs instead of trusting an unbounded generated table.
    std::vector<Exec::Mapping> mappings;
    bool terminated=false;
    for(size_t i=0;i<100000;++i){
        const auto& m=PPCFuncMappings[i];
        if(!m.guest&&!m.host){terminated=true;break;}
        if(!m.host||m.guest<layout.image.base||uint64_t(m.guest)>=uint64_t(layout.image.base)+layout.image.size)
            throw std::runtime_error("INVALID AOT MAPPING");
        mappings.push_back({uint32_t(m.guest),m.host});
    }
    if(!terminated||!exec->install(mappings.data(),mappings.size())||!exec->lookup(layout.image.entry))
        throw std::runtime_error("AOT ENTRY OR MAPPING INVALID");
    render::EdramBridge bridge(backend);
    KernelAbi kernel(exec->memory);
    kernel.platform().input_provider(vita_gamepad);
    auto thread=kernel.bootstrap(layout);
    kernel.load_module(layout,"yae3_xenon.xex");
    kernel.attach(*exec);kernel.gpu().set_draw_sink(&bridge);
    install_runtime_exports(*exec,kernel);
    kernel.objects().mount_read_only("game:",destination,installed_media_paths(destination));
    kernel.objects().mount_save("save:",root+"/save");
    kernel.content().mount(root+"/content");
    auto imports=read_xex_imports(layout,exec->memory);
    std::vector<VariableImport> guards;
    bind_xex_variables(layout,imports,kernel.module().variables(),exec->memory,&guards);
    if(log){
        for(const auto& v:guards)std::fprintf(log,"UNIMPLEMENTED VARIABLE %s:%04x guard=%08x\n",v.library.c_str(),v.ordinal,v.guest_address);
        std::fprintf(log,"AOT ENTRY %08x mappings=%u guest_backing=%u stack=%08x\n",
            layout.image.entry,unsigned(mappings.size()),unsigned(exec->memory.committed_bytes()),thread.stack.sp);
        std::fflush(log);
    }
    PPCContext ctx{};kernel.bind(ctx);kernel.trace_imports(log!=nullptr);
    try{call_entry(*exec,layout.image,thread.stack,ctx);}
    catch(...){kernel.dump_import_trace(log);throw;}
    if(log){std::fprintf(log,"AOT ENTRY RETURNED %08x\n",uint32_t(ctx.r3.u64));std::fflush(log);}
}
}
