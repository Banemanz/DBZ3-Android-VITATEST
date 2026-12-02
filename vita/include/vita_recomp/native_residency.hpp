#pragma once
#include "render_core.hpp"
namespace vita_recomp::render {
// Three primary color generations, plus two optional CDRAM-backed
// spill slots for simultaneous front/back/postprocess leases. Reuse
// retired surfaces first; do not grow the slot set under memory pressure.
constexpr unsigned native_color_slots=5;
inline unsigned choose_resident_color_slot(const std::array<ColorSlot,native_color_slots>& slots,
                                           unsigned current,bool restore,bool allow_growth){
    if(current>=slots.size()||slots[current]==ColorSlot::vacant)
        throw std::invalid_argument("current native color slot");
    if(!restore&&slots[current]==ColorSlot::reusable)return current;
    for(unsigned i=0;i<slots.size();++i)
        if((!restore||i!=current)&&slots[i]==ColorSlot::reusable)return i;
    for(unsigned i=0;i<(allow_growth?slots.size():3u);++i)
        if((!restore||i!=current)&&slots[i]==ColorSlot::vacant)return i;
    // A pinned slot can be replaced without invalidating its exported
    // backing. Prefer a primary slot, never the restore source itself.
    unsigned next=(current+1)%3;
    if(next==current)next=(next+1)%3;
    return next;
}
}
