#pragma once
#include <cstdint>
#include <string>
#include <string_view>
namespace vita_recomp {
// Single-slot game wrapper, verified from the owner-local start/status/
// destruction routines. Completion is published only after actual playback
// finishes or the user cancels it; a failed admission leaves the original ABI.
class NativeMovieLifecycle {
    uint32_t completed_owner_=0;
public:
    static bool opening_path(std::string_view path){
        if(path.empty()||path.size()>127)return false;
        std::string s(path);for(auto& c:s){if(c=='\\')c='/';else if(c>='A'&&c<='Z')c=char(c+('a'-'A'));}
        return s=="opening.sfd"||s=="us/opening.sfd"||s=="game:/us/opening.sfd"||s=="game:/opening.sfd"||s=="d:/us/opening.sfd";
    }
    bool admit(uint32_t id,uint32_t owner,uint32_t plays,uint32_t track,std::string_view path){
        completed_owner_=0;
        return id==0&&owner&&plays==1&&track==0xffffffffu&&opening_path(path);
    }
    void finish(uint32_t owner,bool played)noexcept{completed_owner_=played?owner:0;}
    bool completed(uint32_t owner)const noexcept{return owner&&owner==completed_owner_;}
    void clear()noexcept{completed_owner_=0;}
    static constexpr uint32_t status_complete=3,all_finished=1;
};
}
