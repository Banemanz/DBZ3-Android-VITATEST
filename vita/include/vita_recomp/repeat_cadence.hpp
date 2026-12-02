#pragma once
#include <cstdint>
namespace vita_recomp {
// Identical immutable image already occupies the front buffer. Once a
// complete 60Hz display period has elapsed, waiting for yet another blank
// buys no additional visibility. Changed frames always use the real handoff.
class RepeatCadence {
    uint64_t last_=0;
    bool valid_=false;
public:
    bool needs_wait(uint64_t now)const noexcept {
        return !valid_||now<last_||now-last_<16667;
    }
    void completed(uint64_t now)noexcept{last_=now;valid_=true;}
    void reset()noexcept{valid_=false;}
};
}
