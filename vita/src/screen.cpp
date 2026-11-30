#include "vita_recomp/screen.hpp"
#include <algorithm>
#include <array>
#include <cctype>
namespace vita_recomp {
namespace {
// Five-bit rows, a compact uppercase alphabet designed for this status screen.
constexpr uint8_t glyphs[][7]={
 {14,17,17,31,17,17,17},{30,17,17,30,17,17,30},{14,17,16,16,16,17,14},
 {30,17,17,17,17,17,30},{31,16,16,30,16,16,31},{31,16,16,30,16,16,16},
 {14,17,16,23,17,17,15},{17,17,17,31,17,17,17},{14,4,4,4,4,4,14},
 {7,2,2,2,2,18,12},{17,18,20,24,20,18,17},{16,16,16,16,16,16,31},
 {17,27,21,21,17,17,17},{17,25,21,19,17,17,17},{14,17,17,17,17,17,14},
 {30,17,17,30,16,16,16},{14,17,17,17,21,18,13},{30,17,17,30,20,18,17},
 {15,16,16,14,1,1,30},{31,4,4,4,4,4,4},{17,17,17,17,17,17,14},
 {17,17,17,17,17,10,4},{17,17,17,21,21,27,17},{17,17,10,4,10,17,17},
 {17,17,10,4,4,4,4},{31,1,2,4,8,16,31},
 {14,17,19,21,25,17,14},{4,12,4,4,4,4,14},{14,17,1,2,4,8,31},
 {30,1,1,14,1,1,30},{2,6,10,18,31,2,2},{31,16,16,30,1,1,30},
 {14,16,16,30,17,17,14},{31,1,2,4,8,8,8},{14,17,17,14,17,17,14},
 {14,17,17,15,1,1,14}};
std::array<uint8_t,7> glyph(char c){
    c=char(std::toupper(static_cast<unsigned char>(c)));
    std::array<uint8_t,7> out{};
    int index=c>='A'&&c<='Z'?c-'A':c>='0'&&c<='9'?26+c-'0':-1;
    if(index>=0) {std::copy_n(glyphs[index],7,out.begin());return out;}
    switch(c){
    case ' ':return out;
    case '.':return {0,0,0,0,0,12,12};
    case ':':return {0,4,4,0,4,4,0};
    case '/':return {1,1,2,4,8,16,16};
    case '\\':return {16,16,8,4,2,1,1};
    case '-':return {0,0,0,31,0,0,0};
    case '_':return {0,0,0,0,0,0,31};
    case '=':return {0,0,31,0,31,0,0};
    case '%':return {17,2,4,8,17,0,0};
    case '(':return {2,4,8,8,8,4,2};
    case ')':return {8,4,2,2,2,4,8};
    case ',':return {0,0,0,0,0,4,8};
    case '!':return {4,4,4,4,4,0,4};
    case '+':return {0,4,4,31,4,4,0};
    default:return {14,17,1,2,4,0,4};
    }
}
constexpr uint32_t color(uint8_t r,uint8_t g,uint8_t b){return 0xff000000u|(uint32_t(b)<<16)|(uint32_t(g)<<8)|r;}
}
void Screen::fill(unsigned x,unsigned y,unsigned w,unsigned h,uint32_t rgba){
    if(x>=width_||y>=height_)return;
    w=std::min(w,width_-x);h=std::min(h,height_-y);
    for(unsigned j=0;j<h;++j) std::fill_n(pixels_+(y+j)*pitch_+x,w,rgba);
}
void Screen::text(unsigned x,unsigned y,const std::string& str,unsigned zoom,uint32_t rgba){
    const unsigned start=x;
    for(char c:str) {
        if(c=='\n'||x+6*zoom>width_-24){x=start;y+=9*zoom;if(c=='\n')continue;}
        if(y+7*zoom>height_)break;
        auto g=glyph(c);
        for(unsigned row=0;row<7;++row) for(unsigned col=0;col<5;++col)
            if(g[row]&(16>>col))fill(x+col*zoom,y+row*zoom,zoom,zoom,rgba);
        x+=6*zoom;
    }
}
void Screen::message(const std::string& title,const std::string& body,
                     const std::string& detail,const std::string& action,unsigned progress){
    constexpr auto bg=color(15,23,32),panel=color(26,39,53),fg=color(233,243,250),muted=color(154,183,200),accent=color(78,221,168);
    fill(0,0,width_,height_,bg);
    fill(0,0,width_,6,accent);
    text(30,30,"VITA RECOMP / MEDIA SETUP",3,accent);
    fill(24,86,width_-48,360,panel);
    text(48,112,title,3,fg);
    text(48,166,body,2,fg);
    text(48,270,detail,2,muted);
    if(progress){
        const unsigned w=width_-96;
        fill(48,400,w,14,bg);
        fill(48,400,w*std::min(progress,100u)/100,14,accent);
    }
    text(30,478,action,2,accent);
}
}
