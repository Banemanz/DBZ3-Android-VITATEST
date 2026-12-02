#pragma once
#include <cstdint>
#include <string_view>
namespace vita_recomp {
// Optional launcher-level movie handoff. The user explicitly chooses
// native playback first (or the explicit quick-start chord), then the guest gets ordinary Start pulses
// after its own opening file has been opened and read. No guessed guest
// player fields, hooks, return values, fake file data or skipped work.
//
// This is not the default exact boot path. The title alone owns whether
// Start skips its cinematic. If it ignores the bounded pulses, original
// playback continues normally. Never synthesize unrelated button input.
class NativeOpeningHandoff {
public:
    enum class Phase:uint8_t {disabled,waiting_open,waiting_read,ready,pulsed,finished};
    explicit NativeOpeningHandoff(bool user_selected=false,unsigned attempts=1):
        phase_(user_selected?Phase::waiting_open:Phase::disabled),
        attempts_(attempts>8?8:attempts?attempts:1){}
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
        constexpr uint16_t start=0x0010;
        if(phase_==Phase::pulsed){
            if(buttons||!attempts_){phase_=Phase::finished;return false;}
            // Guarantee a release between distinct presses. Wait an
            // additional 15 valid guest state polls before trying again.
            phase_=Phase::ready;cooldown_=15;return false;
        }
        if(phase_!=Phase::ready)return false;
        if(buttons&start){phase_=Phase::finished;return false;}
        if(buttons){if(pulses_)phase_=Phase::finished;return false;}
        if(cooldown_){--cooldown_;return false;}
        buttons=start;phase_=Phase::pulsed;--attempts_;++pulses_;return true;
    }
    Phase phase() const noexcept{return phase_;}
    unsigned pulses()const noexcept{return pulses_;}
private:
    Phase phase_=Phase::disabled;
    uint32_t handle_=0;
    uint64_t bytes_=0;
    unsigned attempts_=1,pulses_=0,cooldown_=0;
};
}
