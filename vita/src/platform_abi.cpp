#include "vita_recomp/platform_abi.hpp"
#include "vita_recomp/render_core.hpp"
#include <cstring>
#ifdef __vita__
#include <psp2/ctrl.h>
#endif
namespace vita_recomp {
void PlatformAbi::video_mode(uint32_t p){
    std::array<uint8_t,48> zero{};memory_.write(p,zero.data(),zero.size());
    // Native output resolution (not the original title's internal viewport).
    memory_.store<uint32_t>(p,render::width);memory_.store<uint32_t>(p+4,render::height);
    memory_.store<uint32_t>(p+12,1);memory_.store<uint32_t>(p+20,0x42700000);
    memory_.store<uint32_t>(p+24,1);memory_.store<uint32_t>(p+28,0x4a);memory_.store<uint32_t>(p+32,1);
}
void PlatformAbi::offline_profile(uint64_t id,const std::string& name){
    if(!id||name.empty()||name.size()>15)throw std::invalid_argument("invalid offline profile");
    for(unsigned char c:name)if(c<32||c>126)throw std::invalid_argument("unsupported offline profile name");
    offline_id_=id;offline_name_=name;
}
uint32_t PlatformAbi::xconfig(const KernelArgs& a){
    // Explicit virtual device profile; no licensing, parental-control or
    // network capability is asserted. Unknown settings retain real errors.
    constexpr uint32_t invalid1=0xc00000ef,invalid2=0xc00000f0,invalid3=0xc00000f1,small=0xc0000023;
    uint32_t value=0,status=0;
    const auto category=uint16_t(a[0]),setting=uint16_t(a[1]),capacity=uint16_t(a[3]);
    if(category==2){
        if(setting==2)value=0x00001000; // NTSC USA/Canada AV region
        else status=invalid2;
    }else if(category==3){
        switch(setting){
            case 1:value=0;break; // virtual UTC clock bias
            case 9:value=language_;break;
            case 0xa:value=0x00040000;break; // widescreen
            case 0xb:value=0x00010001;break; // stereo audio
            default:status=invalid2;break;
        }
    }else status=invalid1;
    if(!status){
        if(!a[2]&&capacity)status=invalid3;
        else if(a[2]&&capacity<4)status=small;
    }
    if(a[4])memory_.check_write(a[4],2,2);
    if(!status&&a[2])memory_.check_write(a[2],4,4);
    if(!status&&a[2])memory_.store<uint32_t>(a[2],value);
    // SDK reports the required byte count only on successful queries.
    if(a[4])memory_.store<uint16_t>(a[4],status?0:4);
    return status;
}
bool PlatformAbi::supports(uint16_t id) noexcept{
    switch(id){
#define VITA_XAM_IMPORT(ordinal,name) case ordinal:return true;
#include "vita_recomp/xam_imports.def"
#undef VITA_XAM_IMPORT
        default:return false;
    }
}
void PlatformAbi::write_gamepad(uint32_t p,const GamepadState& g){
    memory_.check_write(p,12,2);
    memory_.store<uint16_t>(p,g.buttons);
    memory_.store<uint8_t>(p+2,g.left_trigger);memory_.store<uint8_t>(p+3,g.right_trigger);
    memory_.store<uint16_t>(p+4,uint16_t(g.lx));memory_.store<uint16_t>(p+6,uint16_t(g.ly));
    memory_.store<uint16_t>(p+8,uint16_t(g.rx));memory_.store<uint16_t>(p+10,uint16_t(g.ry));
}
bool PlatformAbi::invoke(uint16_t id,const KernelArgs& a,KernelObjects::Result& r){
    if(!supports(id))return false;
    r={};
    if(id==1){
        // Offline Winsock initialization contract only. No sockets or
        // external networking are enabled by this port. WSADATA 2.0/2.2
        // uses the Xbox BE layout; old max-sockets fields are obsolete.
        const auto version=uint16_t(a[1]);
        if((version&255)!=2||(version>>8)>2){r.value=10092;return true;}
        if(!a[2]){r.value=10014;return true;}
        if(winsock_refs_==UINT32_MAX){r.value=10091;return true;}
        memory_.check_write(a[2],0x194,4);
        // Leave vendor_info_ptr untouched, as in the Xbox ABI.
        std::array<uint8_t,0x190> bytes{};
        memory_.write(a[2],bytes.data(),bytes.size());
        memory_.store<uint16_t>(a[2],version);
        memory_.store<uint16_t>(a[2]+2,0x0202);
        constexpr char desc[]="Vita offline Winsock compatibility";
        constexpr char status[]="Offline";
        memory_.write(a[2]+4,desc,sizeof(desc));
        memory_.write(a[2]+261,status,sizeof(status));
        ++winsock_refs_;return true;
    }
    if(id==2){
        if(!winsock_refs_)r.value=10093;
        else --winsock_refs_;
        return true;
    }
    if(id==0x1f4){
        // Minimal local XLIVEBASE application service. A logon generation
        // token is not a signed-in profile or network authentication.
        if(a[0]!=0xfc){r.value=1168;return true;}
        switch(a[1]){
            case 0x58004:
                if(!a[2]||(a[3]&&a[3]!=4)){r.value=0x80070057;break;}
                memory_.store<uint32_t>(a[2],1);break; // stable local generation
            case 0x58046:
                // Local service initialization accepts an input descriptor;
                // no sign-in state is changed or online account created.
                // This message's fourth argument is a descriptor POINTER,
                // unlike the length used by the logon-ID query.
                if(!a[2]||!a[3]){r.value=0x80070057;break;}
                memory_.check_read(a[2],4,4);memory_.check_read(a[3],4,4);
                break;
            case 0x58007:r.value=0x80151802;break; // no connection
            default:r.value=0x80004005;break;
        }
        return true;
    }
    if(id==0x210){r.value=a[0]==0&&offline_id_?1:0;return true;}
    if(id==0x20a||id==0x227){
        if(!a[2]||a[0]>=4||(id==0x20a&&a[1]!=1&&a[1]!=2&&a[1]!=3&&a[1]!=4&&a[1]!=7)){r.value=0x80070057;return true;}
        bool active=a[0]==0&&offline_id_&&(id!=0x20a||(a[1]&1));
        if(id==0x20a)memory_.store<uint64_t>(a[2],active?offline_id_:0);
        else{
            std::array<uint8_t,40> zero{};memory_.write(a[2],zero.data(),zero.size());
            if(active){memory_.store<uint64_t>(a[2],offline_id_);memory_.store<uint32_t>(a[2]+12,1);
                memory_.write(a[2]+24,offline_name_.data(),offline_name_.size());}
        }
        r.value=active?0:0x80070525;return true;
    }
    if(id==0x3cb){r.value=6;return true;} // virtual VGA display profile, not a physical jack
    if(id==0x3cc){r.value=0x000000ff;return true;} // NTSC-U, not region-free
    if(id==0x3cd){r.value=language_;return true;}
    if(id==0x3d1){video_mode(a[0]);r.writes_r3=false;return true;}
    if(id!=0x190&&id!=0x191&&id!=0x192)return false;
    constexpr uint32_t disconnected=1167,bad_args=160,not_supported=50;
    uint32_t index=(a[0]&255)==255?0:a[0];
    // XINPUT_FLAG_ANY_USER = 0x40000000 on the Xbox ABI.
    if(id!=0x192&&(a[1]&0x40000000u))index=0;
    GamepadState current{};
    if(index){r.value=disconnected;return true;}
    if(!provider_||!provider_(user_,current)){
        connected_=false;r.value=disconnected;return true;
    }
    if(id!=0x192&&(a[1]&0xff)&&!(a[1]&1)){r.value=disconnected;return true;}
    if(id==0x190){
        if(!a[2]){r.value=bad_args;return true;}
        std::array<uint8_t,20> zero{};memory_.write(a[2],zero.data(),zero.size());
        memory_.store<uint8_t>(a[2],1);memory_.store<uint8_t>(a[2]+1,1);
        // Only controls actually present on a handheld Vita. No force feedback.
        write_gamepad(a[2]+4,{0xf33f,0,0,32767,32767,32767,32767});
    }else if(id==0x191){
        // An optional launcher handoff is consumed only by an actual,
        // valid guest input-state output, never a capability/rumble poll.
        if(a[2]){memory_.check_write(a[2],16,4);if(filter_)filter_(filter_user_,current);}
        const auto same=[](const GamepadState& x,const GamepadState& y){
            return x.buttons==y.buttons&&x.left_trigger==y.left_trigger&&x.right_trigger==y.right_trigger&&
                   x.lx==y.lx&&x.ly==y.ly&&x.rx==y.rx&&x.ry==y.ry;
        };
        if(!connected_||!same(current,previous_)){++packet_;previous_=current;}
        connected_=true;
        if(a[2]){memory_.store<uint32_t>(a[2],packet_);write_gamepad(a[2]+4,current);}
    }else{
        if(!a[2])r.value=bad_args;
        else if(memory_.load<uint32_t>(a[2]))r.value=not_supported; // no rumble motors
    }
    return true;
}
#ifdef __vita__
bool vita_gamepad(void*,GamepadState& g){
    SceCtrlData p{};
    if(sceCtrlPeekBufferPositive(0,&p,1)<=0)return false;
    struct B{uint32_t vita;uint16_t xbox;};
    constexpr B map[]={{SCE_CTRL_UP,1},{SCE_CTRL_DOWN,2},{SCE_CTRL_LEFT,4},{SCE_CTRL_RIGHT,8},
        {SCE_CTRL_START,0x10},{SCE_CTRL_SELECT,0x20},{SCE_CTRL_LTRIGGER,0x100},{SCE_CTRL_RTRIGGER,0x200},
        {SCE_CTRL_CROSS,0x1000},{SCE_CTRL_CIRCLE,0x2000},{SCE_CTRL_SQUARE,0x4000},{SCE_CTRL_TRIANGLE,0x8000}};
    for(auto m:map)if(p.buttons&m.vita)g.buttons|=m.xbox;
    // Asymmetric endpoints around 128; up is positive on Xbox, negative on Vita.
    auto axis=[](uint8_t n,bool invert){int v=int(n)-128;int x=v<0?v*256:v*32767/127;
        if(invert)x=x==-32768?32767:-x;
        return int16_t(x);};
    g.lx=axis(p.lx,false);g.ly=axis(p.ly,true);g.rx=axis(p.rx,false);g.ry=axis(p.ry,true);
    return true;
}
#endif
}
