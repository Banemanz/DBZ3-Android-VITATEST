#pragma once
#include <cstdint>
namespace vita_recomp::render {
// Three owned CPU scanout surfaces. Never overwrite the currently displayed
// surface or a submitted NEXTFRAME surface. Only a distinct vblank AND an
// observed current framebuffer can retire the pending surface.
class ScanoutMailbox {
public:
    static constexpr int slots=3,none=-1;
    int front()const noexcept{return front_;}
    int pending()const noexcept{return pending_;}
    int writable()const noexcept{
        for(int i=0;i<slots;++i)if(i!=front_&&i!=pending_)return i;
        return none;
    }
    bool observe(uint32_t vblank,int actual_front)noexcept{
        if(pending_==none||vblank==submitted_||actual_front!=pending_)return false;
        front_=pending_;pending_=none;return true;
    }
    bool enqueue(int slot,uint32_t vblank)noexcept{
        if(slot<0||slot>=slots||slot==front_||pending_!=none)return false;
        pending_=slot;submitted_=vblank;return true;
    }
    void synchronous(int slot)noexcept{front_=slot;pending_=none;}
private:
    int front_=none,pending_=none;
    uint32_t submitted_=0;
};
}
