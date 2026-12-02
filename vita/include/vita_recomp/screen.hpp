#pragma once
#include <cstdint>
#include <cstddef>
#include <string>
namespace vita_recomp {
// Small original bitmap renderer with no system-font or GXM dependency.
class Screen {
    uint32_t* pixels_;
    unsigned pitch_,width_,height_;
public:
    Screen(uint32_t* p,unsigned pitch,unsigned width,unsigned height)
        :pixels_(p),pitch_(pitch),width_(width),height_(height){}
    void fill(unsigned x,unsigned y,unsigned w,unsigned h,uint32_t rgba);
    void text(unsigned x,unsigned y,const std::string& text,unsigned zoom,uint32_t rgba);
    void message(const std::string& title,const std::string& body,
                 const std::string& detail,const std::string& action,
                 unsigned progress=0);
};
}
