#include "self_test.hpp"
#include "vita_recomp/screen.hpp"
#include "vita_recomp/media_install.hpp"
#include "vita_recomp/owned_image.hpp"
#include "vita_recomp/kernel_abi.hpp"
#include "vita_recomp/local_aot.hpp"
#ifdef VITA_RECOMP_GXM
#include "vita_recomp/render_core.hpp"
#include "vita_recomp/graphics_device.hpp"
#include "vita_recomp/xenos_draw.hpp"
#endif
#include <memory>
#include <functional>
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <cstdio>
#include <cstdint>
#include <string>

using namespace vita_recomp;
namespace {
constexpr char root[]="ux0:data/vita-recomp-probe";
constexpr char iso[]="ux0:data/vita-recomp-probe/disc.iso";
constexpr char destination[]="ux0:data/vita-recomp-probe/DBZ3";
struct ImportScreen {
    Screen& screen;
    FILE* log;
    unsigned previous=101;
    std::string file;
    std::function<void()> present;
    static void update(void* context,const char* name,uint64_t done,uint64_t total) {
        auto& self=*static_cast<ImportScreen*>(context);
        unsigned percent=total?unsigned(done*100/total):100;
        if(percent==self.previous&&self.file==name)return;
        self.previous=percent;
        self.file=name;
        self.screen.message("IMPORTING DISC DATA",name,
                            std::to_string(done/(1024*1024))+" / "+std::to_string(total/(1024*1024))+
                            " MIB - "+std::to_string(percent)+"%",
                            "PLEASE WAIT. ISO WILL NOT BE DELETED.",percent);
        if(self.present)self.present();
        if(self.log){std::fprintf(self.log,"IMPORT %u%% %s\n",percent,name);std::fflush(self.log);}
    }
};
}
int main() {
    static_assert(sizeof(void*)==4,"Vita target must use a 32-bit ABI");
    sceIoMkdir(root,0777);
    constexpr unsigned width=960,height=544,pitch=1024;
    const SceUID block=sceKernelAllocMemBlock("probe-fb",SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,3*1024*1024,nullptr);
    void* address=nullptr;
    if(block<0||sceKernelGetMemBlockBase(block,&address)<0)return 1;
    Screen screen(static_cast<uint32_t*>(address),pitch,width,height);
    screen.message("STARTING","INITIALIZING RUNTIME","NO GAME DATA NEEDED FOR STARTUP","PLEASE WAIT");
    SceDisplayFrameBuf fb{};
    fb.size=sizeof(fb);fb.base=address;fb.pitch=pitch;
    fb.pixelformat=SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;fb.width=width;fb.height=height;
    FILE* log=std::fopen("ux0:data/vita-recomp-probe/probe.log","w");
    int last_display_error=0;
    auto direct_present=[&]{
        const int rc=sceDisplaySetFrameBuf(&fb,SCE_DISPLAY_SETBUF_NEXTFRAME);
        if(rc<0&&rc!=last_display_error&&log){std::fprintf(log,"DISPLAY ERROR %08x\n",unsigned(rc));std::fflush(log);}
        last_display_error=rc;
        sceDisplayWaitVblankStart();
    };
    direct_present();
#ifdef VITA_RECOMP_GXM
    std::unique_ptr<render::GxmBackend> graphics;
    try{
        graphics=std::make_unique<render::GxmBackend>(address);
        graphics->draw(render::status_frame(static_cast<uint32_t*>(address),pitch));
        if(log){std::fprintf(log,"GXM SETUP PRESENTED\n");std::fflush(log);}
    }catch(const std::exception& e){
        if(log){std::fprintf(log,"GXM SETUP FALLBACK %s\n",e.what());std::fflush(log);}
        graphics.reset();
    }
#endif
    auto present_status=[&]{
#ifdef VITA_RECOMP_GXM
        if(graphics){
            try{graphics->draw(render::status_frame(static_cast<uint32_t*>(address),pitch));return;}
            catch(const std::exception& e){
                if(log){std::fprintf(log,"GXM STATUS FALLBACK %s\n",e.what());std::fflush(log);}
                graphics.reset();
            }
        }
#endif
        direct_present();
    };
    ProbeReport report;
    const int failed=run_vita_self_tests(log?log:stdout,&report);
    std::string summary="RUNTIME "+std::to_string(report.passed)+"/"+
                   std::to_string(report.passed+report.failed)+" CHECKS PASSED. ";
    bool ready=false;
    std::string detail;
    auto refresh=[&]{
        ready=installed_media_ready(destination,detail);
        if(log){std::fprintf(log,"MEDIA %s\n",detail.c_str());std::fflush(log);}
        if(failed)screen.message("RUNTIME FAILURE",summary,"SEE PROBE.LOG FOR THE FIRST FAILED CHECK","START TO EXIT");
        else if(ready) {
#ifdef VITA_RECOMP_LOCAL_AOT
            screen.message("ORIGINAL MEDIA VERIFIED",summary,"LOCAL AOT CORE LINKED. EXPERIMENTAL BOOT.",
                "SQUARE: LAUNCH   TRIANGLE: GXM   START: EXIT");
#elif defined(VITA_RECOMP_OWNED_IMAGE)
            screen.message("LOADING EXECUTABLE IMAGE","CHECKING AND MAPPING ORIGINAL XEX","NO AOT CORE LINKED YET","PLEASE WAIT");
            present_status();
            try {
                auto memory=std::make_unique<GuestMemory>(32*1024*1024);
                const auto layout=load_verified_owned_image(std::string(destination)+"/yae3_xenon.xex",*memory);
                KernelAbi kernel(*memory);
                kernel.platform().input_provider(vita_gamepad);
                auto thread=kernel.bootstrap(layout);
                kernel.load_module(layout,"yae3_xenon.xex");
                kernel.objects().mount_read_only("game:",destination,installed_media_paths(destination));
                kernel.objects().mount_save("save:",std::string(root)+"/save");
                kernel.content().mount(std::string(root)+"/content");
                auto imports=read_xex_imports(layout,*memory);
                unsigned supported=0,variables=0,bound=0;
                for(const auto& i:imports) {
                    if(!i.thunk_address){++variables;for(auto& v:kernel.module().variables())if(v.library==i.library&&v.ordinal==i.ordinal)++bound;}
                    else if((i.library=="xboxkrnl.exe"&&KernelAbi::supports(i.ordinal))||(i.library=="xam.xex"&&PlatformAbi::supports(i.ordinal)))++supported;
                }
                if(log) {
                    std::fprintf(log,"IMAGE %08x size=%u entry=%08x stack=%08x imports=%u tls=%u\n",
                                 layout.image.base,layout.image.size,layout.image.entry,thread.stack.sp,layout.import_records,layout.tls_slots);
                    std::fprintf(log,"BOOTSTRAP pcr=%08x kthread=%08x tls=%08x dynamic=%08x supported=%u variables=%u available=%u\n",thread.pcr,thread.kthread,thread.tls,thread.dynamic_tls,supported,variables,bound);
                    std::fflush(log);
                }
                screen.message("EXECUTABLE IMAGE MAPPED",
                    std::to_string(layout.image.size/1024)+" KIB IMAGE + "+
                    std::to_string(layout.stack_size/1024)+" KIB STACK",
                    std::to_string(layout.import_records)+" IMPORT RECORDS. AOT CORE NOT LINKED YET.",
                    "TRIANGLE: GXM   START: EXIT.");
            } catch(const std::exception& e) {
                if(log){std::fprintf(log,"IMAGE LOAD FAILED %s\n",e.what());std::fflush(log);}
                screen.message("IMAGE LOAD FAILED",e.what(),"ORIGINAL FILES RETAINED. SEE PROBE.LOG.","START TO EXIT");
            }
#else
            screen.message("MEDIA INSTALLED",summary+"ORIGINAL DATA FOUND.",
                        "NO IMAGE DECODER OR AOT CORE LINKED.",
                        "TRIANGLE: GXM   START: EXIT.");
#endif
        }
        else screen.message("INSTALL ORIGINAL DISC DATA","COPY YOUR USA XBOX 360 DISC TO:\n"+std::string(iso),
                        detail+"\n"+summary,"CROSS: IMPORT   TRIANGLE: GXM   START: EXIT");
        present_status();
    };
    refresh();
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
    uint32_t last=0;
    for(;;) {
        SceCtrlData pad{};
        sceCtrlPeekBufferPositive(0,&pad,1);
        const auto pressed=pad.buttons&~last;
        last=pad.buttons;
        if(pressed&SCE_CTRL_START)break;
#ifdef VITA_RECOMP_GXM
        if(pressed&SCE_CTRL_TRIANGLE){
            try{
                const auto stats=graphics?render::show_gxm_scene(*graphics):render::show_gxm_scene(address);
                if(log){
                    std::fprintf(log,"GXM EDRAM frames=%zu submits=%zu resolves=%zu cache_hits=%zu native_samples=%zu\n",
                        stats.frames,stats.submits,stats.resolves,stats.resolve_hits,stats.native_samples);
                    std::fprintf(log,"GXM SCENE RETURNED\n");std::fflush(log);
                }
                refresh();
            }catch(const std::exception& e){
                if(log){std::fprintf(log,"GXM FAILED %s\n",e.what());std::fflush(log);}
                graphics.reset();
                screen.message("GXM INITIALIZATION OR DRAW FAILED",e.what(),"SEE PROBE.LOG","TRIANGLE RETRY, START EXIT");
                present_status();
            }
        }
#endif
#ifdef VITA_RECOMP_LOCAL_AOT
        if(!failed&&ready&&(pressed&SCE_CTRL_SQUARE)){
            screen.message("LAUNCHING LOCAL AOT","ORIGINAL DISC INSTALL VERIFIED","EXPERIMENTAL BOOT. UNIMPLEMENTED IMPORTS STOP.","PLEASE WAIT");
            present_status();
            try{
                graphics.reset();graphics=std::make_unique<render::GxmBackend>(address);
                run_local_aot(root,destination,*graphics,log);
                screen.message("AOT ENTRY RETURNED","SEE PROBE.LOG","SQUARE: RETRY","START: EXIT");
            }catch(const std::exception& e){
                if(log){std::fprintf(log,"AOT STOPPED %s\n",e.what());std::fflush(log);}
                graphics.reset();
                screen.message("AOT STOPPED",e.what(),"SEE PROBE.LOG","SQUARE: RETRY   START: EXIT");
            }
            present_status();
        }
#endif
        if(!failed&&!ready&&(pressed&SCE_CTRL_CROSS)) {
            try {
                screen.message("READING DISC","CHECKING DISC DIRECTORY AND EXECUTABLE","ONLY DBZ3 DATA WILL BE COPIED","PLEASE WAIT");
                present_status();
                ImportScreen prog{screen,log,101,{},present_status};
                import_owned_media(iso,destination,ImportScreen::update,&prog);
                refresh();
            } catch(const std::exception& e){
                if(log){std::fprintf(log,"IMPORT FAILED %s\n",e.what());std::fflush(log);}
                screen.message("IMPORT FAILED",e.what(),"ISO PATH: "+std::string(iso),
                               "CROSS: RETRY   START: EXIT");
                present_status();
            }
        }
#ifdef VITA_RECOMP_GXM
        if(graphics)sceDisplayWaitVblankStart();else direct_present();
#else
        direct_present();
#endif
    }
#ifdef VITA_RECOMP_GXM
    graphics.reset();
#endif
    if(log)std::fclose(log);
    sceKernelExitProcess(failed?1:0);
    return failed?1:0;
}
