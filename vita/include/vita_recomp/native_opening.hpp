#pragma once
#include <cstdint>
#include <string_view>
namespace vita_recomp {
// Optional launcher-level movie handoff. The user explicitly chooses
// native playback first, then the guest gets ONE ordinary Start pulse
// after its own opening file has been opened and read. No guessed guest
// player fields, hooks, return values, fake file data or skipped work.
//
// This is not the default exact boot path. The title alone owns whether
// Start skips its cinematic. If it ignores the pulse, original playback
// continues normally. No automatic retries or unrelated button injection.
class NativeOpeningHandoff {
public:
    enum class Phase:uint8_t {disabled,waiting_open,waiting_read,ready,pulsed,finished};
    explicit NativeOpeningHandoff(bool user_selected=false):phase_(user_selected?Phase::waiting_open:Phase::disabled){}
    bool open(std::string_view path,uint32_t handle,uint64_t bytes) noexcept {
        if(phase_!=Phase::waiting_open||path!="game:/us/opening.sfd"||!handle||!bytes)return false;
        handle_=handle;bytes_=bytes;phase_=Phase::waiting_read;return true;
    }
    bool read(uint32_t handle,uint64_t reads,uint64_t cumulative_bytes,uint64_t position) noexcept {
        if(phase_!=Phase::waiting_read||handle!=handle_||!reads||!position||position>bytes_||!cumulative_bytes)return false;
        // Use the first confirmed multi-read window, not a filename alone,
        // a wall-clock timeout, or a synthetic input in the launcher.
        const uint64_t initial=bytes_<524288u?bytes_:524288u;
        if(cumulative_bytes<initial||(reads<4&&cumulative_bytes<bytes_))return false;
        phase_=Phase::ready;return true;
    }
    bool close(uint32_t handle) noexcept {
        if(!handle_||handle!=handle_||phase_==Phase::finished)return false;
        phase_=Phase::finished;return true;
    }
    // Called ONLY at a real guest XInputGetState output, after validation
    // of the destination. A physical button always wins over the pulse.
    // Returning false leaves the actual physical input unchanged.
    bool filter(uint16_t& buttons) noexcept {
        if(phase_==Phase::pulsed){phase_=Phase::finished;return false;}
        if(phase_!=Phase::ready)return false;
        constexpr uint16_t start=0x0010;
        if(buttons&start){phase_=Phase::finished;return false;}
        if(buttons)return false;
        buttons=start;phase_=Phase::pulsed;return true;
    }
    Phase phase() const noexcept{return phase_;}
private:
    Phase phase_=Phase::disabled;
    uint32_t handle_=0;
    uint64_t bytes_=0;
};
}
