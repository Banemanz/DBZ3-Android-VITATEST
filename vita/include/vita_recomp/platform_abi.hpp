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
    explicit PlatformAbi(GuestMemory& mem):memory_(mem){}
    void input_provider(Provider p,void* user=nullptr){provider_=p;user_=user;}
    static bool supports(uint16_t ordinal) noexcept;
    bool invoke(uint16_t ordinal,const KernelArgs&,KernelObjects::Result&);
    void video_mode(uint32_t guest);
private:
    GuestMemory& memory_;
    Provider provider_=nullptr;void* user_=nullptr;
    GamepadState previous_{};uint32_t packet_=0;bool connected_=false;
    void write_gamepad(uint32_t address,const GamepadState&);
};
#ifdef __vita__
bool vita_gamepad(void*,GamepadState&);
#endif
}
