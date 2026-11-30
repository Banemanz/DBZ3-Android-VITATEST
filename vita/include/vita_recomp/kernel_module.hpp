#pragma once
#include "xex_layout.hpp"
namespace vita_recomp {
// Only the registered main module is modeled here. No synthetic system DLLs
// or invented dynamic exports. Header bytes originate from the supplied XEX.
class KernelModule {
public:
    explicit KernelModule(GuestMemory& m):memory_(m){}
    void load(const XexLayout&,const std::string& name);
    uint32_t thread_type()const{return module_?module_+0x140:0;}
    uint32_t event_type()const{return module_?module_+0x160:0;}
    uint32_t semaphore_type()const{return module_?module_+0x180:0;}
    uint32_t module_handle(uint32_t name_pointer)const;
    uint32_t header_field(uint32_t header,uint32_t key)const;
    uint32_t abi_version()const{return version_;}
    uint32_t execution_info()const {return header_field(header_,0x40006);}
    uint32_t privilege(uint32_t bit)const;
    const std::vector<VariableImport>& variables()const {return variables_;}
private:
    GuestMemory& memory_;
    uint32_t header_=0,header_size_=0,module_=0,version_=0;
    std::string name_;
    std::vector<VariableImport> variables_;
};
}
