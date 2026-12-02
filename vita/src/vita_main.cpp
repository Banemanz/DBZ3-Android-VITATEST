#include "self_test.hpp"
#include "vita_recomp/screen.hpp"
#include "vita_recomp/media_install.hpp"
#include "vita_recomp/movie_install.hpp"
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
#ifdef VITA_RECOMP_HARDWARE_MOVIE
namespace vita_recomp { bool run_hardware_movie(const char*,void*,FILE*); bool run_native_sfd(const char*,void*,FILE*); }
#endif
#ifdef VITA_RECOMP_NATIVE_MOVIE
namespace vita_recomp { void run_movie_probe(const char*,const SceDisplayFrameBuf&,FILE*); }
#endif
#ifdef VITA_RECOMP_LOCAL_AOT
// Guest RAM uses native memblock-backed segments; reserve newlib for
// runtime metadata, small allocations, audio and transient CPU buffers.
extern "C" { unsigned int _newlib_heap_size_user = 80u*1024u*1024u; }
#endif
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
    if(log)std::setvbuf(log,nullptr,_IOLBF,0);
    int last_display_error=0;
    auto direct_present=[&]{
        const int rc=sceDisplaySetFrameBuf(&fb,SCE_DISPLAY_SETBUF_NEXTFRAME);
        if(rc<0&&rc!=last_display_error&&log){std::fprintf(log,"DISPLAY ERROR %08x\n",unsigned(rc));std::fflush(log);}
        last_display_error=rc;
        sceDisplayWaitVblankStart();
    };
    direct_present();
    // Boot UI never depends on GXM, native worker tests or mapping the XEX.
    // Vita3K can stall in any of those paths; keep each behind a deliberate
    // button action and release GXM before returning to the CPU framebuffer.
    if(log)std::fprintf(log,"DIRECT MENU READY\n");
    auto present_status=[&]{direct_present();};
    int failed=0;
    std::string summary="RUNTIME TESTS ON SELECT. ";
    bool ready=false;
    std::string detail;
    auto refresh=[&]{
        ready=installed_media_ready(destination,detail);
        if(log){std::fprintf(log,"MEDIA %s\n",detail.c_str());std::fflush(log);}
        if(ready){
            const auto m=installed_movie(destination,"opening");
            if(log)std::fprintf(log,"MOVIE INSTALL state=%u (0 missing,1 original SFD/no preparation needed,2 AVC cache candidate)\n",unsigned(m.state));
        }
        if(failed)screen.message("RUNTIME FAILURE",summary,"SEE PROBE.LOG FOR THE FIRST FAILED CHECK","START TO EXIT");
        else if(ready) {
#ifdef VITA_RECOMP_LOCAL_AOT
            screen.message("ORIGINAL MEDIA VERIFIED",summary,"LOCAL AOT CORE LINKED. EXPERIMENTAL BOOT.",
                #if defined(VITA_RECOMP_HARDWARE_MOVIE)
                "SQUARE GAME  R+SQUARE NATIVE  L+SQUARE SKIP");
#elif defined(VITA_RECOMP_NATIVE_MOVIE)
                "SQUARE: LAUNCH   L: MOVIE TEST   START: EXIT");
#else
                "SQUARE: LAUNCH   TRIANGLE: GXM   START: EXIT");
#endif
#else
            screen.message("MEDIA INSTALLED",summary+"ORIGINAL DATA FOUND.",
                           "LOCAL AOT NOT LINKED IN THIS BUILD.",
                           "TRIANGLE: GXM   SELECT: TESTS   START: EXIT");
#endif
        }
        else screen.message("INSTALL ORIGINAL DISC DATA","COPY YOUR USA XBOX 360 DISC TO:\n"+std::string(iso),
                        detail+"\n"+summary,"CROSS: IMPORT   TRIANGLE: GXM   SELECT: TESTS");
        present_status();
    };
    refresh();
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
    uint32_t last=0;
    for(;;) {
        SceCtrlData pad{};
        sceCtrlPeekBufferPositive(0,&pad,1);
        auto pressed=pad.buttons&~last;
        last=pad.buttons;
        if(pressed&SCE_CTRL_START)break;
        if(pressed&SCE_CTRL_SELECT){
            screen.message("RUNNING RUNTIME TESTS","SYNTHETIC TESTS ONLY","WORKER TESTS MAY TAKE TIME","SEE PROBE.LOG");
            present_status();
            if(log)std::fprintf(log,"RUNTIME TESTS START\n");
            ProbeReport report;
            failed=run_vita_self_tests(log?log:stdout,&report);
            summary="RUNTIME "+std::to_string(report.passed)+"/"+
                std::to_string(report.passed+report.failed)+" CHECKS PASSED. ";
            refresh();
        }
#ifdef VITA_RECOMP_GXM
        if(pressed&SCE_CTRL_TRIANGLE){
            try{
                screen.message("STARTING NATIVE GXM","PM4 SWAP TEST","CIRCLE OR START RETURNS","PLEASE WAIT");
                present_status();
                if(log)std::fprintf(log,"GXM SCENE START\n");
                const auto stats=render::show_gxm_scene(address);
                if(log){
                    std::fprintf(log,"GXM EDRAM frames=%zu submits=%zu resolves=%zu cache_hits=%zu native_samples=%zu presents=%zu\n",
                        stats.frames,stats.submits,stats.resolves,stats.resolve_hits,stats.native_samples,stats.presents);
                    std::fprintf(log,"GXM SCENE RETURNED\n");std::fflush(log);
                }
                refresh();
            }catch(const std::exception& e){
                if(log){std::fprintf(log,"GXM FAILED %s\n",e.what());std::fflush(log);}
                screen.message("GXM INITIALIZATION OR DRAW FAILED",e.what(),"SEE PROBE.LOG","TRIANGLE RETRY, START EXIT");
                present_status();
            }
        }
#endif
#ifdef VITA_RECOMP_LOCAL_AOT
#ifdef VITA_RECOMP_NATIVE_MOVIE
        // L alone remains the standalone test. If Square joins while L
        // is held, dispatch the explicit quick-launch chord instead.
        if(!failed&&ready&&(pressed&SCE_CTRL_LTRIGGER)&&!(pad.buttons&SCE_CTRL_SQUARE)){
            while((pad.buttons&SCE_CTRL_LTRIGGER)&&!(pad.buttons&SCE_CTRL_SQUARE)){
                sceDisplayWaitVblankStart();sceCtrlPeekBufferPositive(0,&pad,1);
            }
            if(pad.buttons&SCE_CTRL_SQUARE)pressed|=SCE_CTRL_SQUARE;
        }
        if(!failed&&ready&&(pressed&SCE_CTRL_LTRIGGER)&&!(pad.buttons&SCE_CTRL_SQUARE)){
            screen.message("NATIVE MOVIE BENCHMARK","UNPACED VIDEO / AUDIO DECODE ONLY","CIRCLE OR START RETURNS","SEE PROBE.LOG");
            present_status();
            const auto movie=installed_movie(destination,"opening",true);
#ifdef VITA_RECOMP_HARDWARE_MOVIE
            bool played=false;
            if(movie.state==MovieInstallState::cache_verified){
                screen.message("NATIVE AVC/AAC PLAYBACK","VERIFIED OWNER-LOCAL CACHE","CIRCLE OR START RETURNS","SEE PROBE.LOG");
                present_status();
                played=run_hardware_movie(movie.prepared.c_str(),address,log);
            }
            // Unpacked/older installs do not require manual preprocessing
            // or reimport. Play original MPEG/ADX through the native
            // decoder and GXM instead of the guest decoder diagnostic.
            if(!played&&movie.state!=MovieInstallState::missing){
                screen.message("NATIVE SFD PLAYBACK","ORIGINAL MEDIA - NO PREPARATION NEEDED","CIRCLE OR START RETURNS","SEE PROBE.LOG");
                present_status();
                played=run_native_sfd(movie.original.c_str(),address,log);
            }
            if(!played&&movie.state!=MovieInstallState::missing)
#else
            if(movie.state!=MovieInstallState::missing)
#endif
            run_movie_probe(movie.original.c_str(),fb,log);
            refresh();
        }
#endif
        if(!failed&&ready&&(pressed&SCE_CTRL_SQUARE)){
            bool native_intro=false;
            const bool quick_intro_skip=(pad.buttons&SCE_CTRL_LTRIGGER)!=0;
#ifdef VITA_RECOMP_HARDWARE_MOVIE
            const bool turbo_intro=render::GxmBackend::configured_preview_factor()==16;
            if(!quick_intro_skip&&(turbo_intro||(pad.buttons&SCE_CTRL_RTRIGGER))){
                // Turbo defaults to native media ownership; Exact retains
                // explicit R+Square. Alternative launch: native playback before
                // any guest/GXM/audio ownership, then bounded ordinary
                // Start requests during the observed opening file session.
                // The title must actually honor its own skip control.
                screen.message("NATIVE INTRO + GAME","PLAYS MOVIE BEFORE GUEST BOOT","THEN REQUESTS GUEST INTRO SKIP","CIRCLE OR START SKIPS NATIVE MOVIE");
                present_status();
                const auto movie=installed_movie(destination,"opening",true);
                if(movie.state==MovieInstallState::cache_verified)
                    native_intro=run_hardware_movie(movie.prepared.c_str(),address,log);
                if(!native_intro&&movie.state!=MovieInstallState::missing)
                    native_intro=run_native_sfd(movie.original.c_str(),address,log);
                if(log)std::fprintf(log,"NATIVE INTRO preplayed=%u auto_turbo=%u (failure retains normal guest playback)\n",unsigned(native_intro),unsigned(turbo_intro));
                // Drop the launch chord; never let a held menu button
                // become a guest Start or action press.
                do {sceCtrlPeekBufferPositive(0,&pad,1);sceDisplayWaitVblankStart();}while(pad.buttons&(SCE_CTRL_SQUARE|SCE_CTRL_RTRIGGER|SCE_CTRL_START|SCE_CTRL_CIRCLE));
            }
#endif
            if(quick_intro_skip){
                if(log)std::fprintf(log,"QUICK LAUNCH user requested opening skip\n");
                do {sceCtrlPeekBufferPositive(0,&pad,1);sceDisplayWaitVblankStart();}while(pad.buttons&(SCE_CTRL_SQUARE|SCE_CTRL_LTRIGGER|SCE_CTRL_START|SCE_CTRL_CIRCLE));
            }
            screen.message("LAUNCHING LOCAL AOT","ORIGINAL DISC INSTALL VERIFIED","EXPERIMENTAL BOOT. UNIMPLEMENTED IMPORTS STOP.","PLEASE WAIT");
            present_status();
            try{
                render::GxmBackend graphics(address,true,log);
                run_local_aot(root,destination,graphics,log,native_intro,quick_intro_skip);
                screen.message("AOT ENTRY RETURNED","SEE PROBE.LOG","SQUARE: RETRY","START: EXIT");
            }catch(const std::exception& e){
                if(log){std::fprintf(log,"AOT STOPPED %s\n",e.what());std::fflush(log);}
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
        sceDisplayWaitVblankStart();
    }
    if(log)std::fclose(log);
    sceKernelExitProcess(failed?1:0);
    return failed?1:0;
}
