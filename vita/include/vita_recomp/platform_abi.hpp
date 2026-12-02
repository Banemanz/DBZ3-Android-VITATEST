#pragma once
#include "guest_memory.hpp"
#include "kernel_objects.hpp"
namespace vita_recomp {
struct GamepadState {
    uint16_t buttons=0;uint8_t left_trigger=0,right_trigger=0;
    int16_t lx=0,ly=0,rx=0,ry=0;
};
class PlatformAbi {
public:
    using Provider=bool(*)(void*,GamepadState&);
    using InputFilter=void(*)(void*,GamepadState&);
    explicit PlatformAbi(GuestMemory& mem):memory_(mem){}
    void input_provider(Provider p,void* user=nullptr){provider_=p;user_=user;}
    void input_filter(InputFilter p,void* user=nullptr){filter_=p;filter_user_=user;}
    static bool supports(uint16_t ordinal) noexcept;
    // Local profile only, never Xbox Live authentication. Signed out by default.
    void offline_profile(uint64_t id,const std::string& name);
    uint64_t offline_id()const noexcept{return offline_id_;}
    void language(uint32_t id){if(id<1||id>12)throw std::invalid_argument("unsupported language");language_=id;}
    bool invoke(uint16_t ordinal,const KernelArgs&,KernelObjects::Result&);
    void video_mode(uint32_t guest);
    uint32_t xconfig(const KernelArgs&);
private:
    GuestMemory& memory_;
    Provider provider_=nullptr;void* user_=nullptr;
    InputFilter filter_=nullptr;void* filter_user_=nullptr;
    uint64_t offline_id_=0;std::string offline_name_;uint32_t language_=1;
    uint32_t winsock_refs_=0;
    GamepadState previous_{};uint32_t packet_=0;bool connected_=false;
    void write_gamepad(uint32_t address,const GamepadState&);
};
#ifdef __vita__
bool vita_gamepad(void*,GamepadState&);
#endif
}
