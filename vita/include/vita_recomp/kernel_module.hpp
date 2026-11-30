#pragma once
#include "xex_layout.hpp"
#include <map>
#include <functional>
namespace vita_recomp {
// Main image metadata plus explicitly registered, statically linked libraries.
// Guest module handles are loader records, never host pointers.
class KernelModule {
public:
    explicit KernelModule(GuestMemory& m):memory_(m){}
    void load(const XexLayout&,const std::string& name);
    struct Export {uint16_t ordinal;std::string name;uint32_t address;};
    struct LinkedImage {
        std::string name;
        uint32_t base=0,size=0,entry=0,version=0;
        bool pinned=false;
        std::vector<Export> exports;
    };
    void register_linked(LinkedImage);
    void main_exports(std::vector<Export>);
    uint32_t load_image(uint32_t name_pointer,uint32_t flags,uint32_t min_version,uint32_t out);
    uint32_t unload_image(uint32_t handle);
    uint32_t procedure(uint32_t handle,uint32_t identifier,uint32_t out,
                       const std::function<bool(uint32_t)>& mapped)const;
    uint32_t thread_type()const{return module_?module_+0x140:0;}
    uint32_t event_type()const{return module_?module_+0x160:0;}
    uint32_t semaphore_type()const{return module_?module_+0x180:0;}
    uint32_t module_handle(uint32_t name_pointer)const;
    uint32_t header_field(uint32_t header,uint32_t key)const;
    uint32_t abi_version()const{return version_;}
    uint32_t import_version(const std::string& library)const {
        auto it=import_versions_.find(library);return it==import_versions_.end()?0:it->second;
    }
    uint32_t execution_info()const {return header_field(header_,0x40006);}
    uint32_t privilege(uint32_t bit)const;
    void refresh_timestamp(uint32_t milliseconds);
    const std::vector<VariableImport>& variables()const {return variables_;}
private:
    GuestMemory& memory_;
    uint32_t header_=0,header_size_=0,module_=0,version_=0;
    std::string name_;
    std::vector<VariableImport> variables_;
    std::map<std::string,uint32_t> import_versions_;
    uint32_t image_base_=0,image_size_=0;
    struct Linked {LinkedImage image;uint32_t handle=0;uint16_t refs=0;};
    std::map<std::string,Linked> linked_;
    std::vector<Export> main_exports_;
    uint16_t main_refs_=1;
    uint32_t next_record_=0x6c000000;
    std::string read_name(uint32_t ptr)const;
    uint32_t activate(Linked&);
    static void validate_exports(const std::vector<Export>&);
    const Linked* find_handle(uint32_t)const;
    Linked* find_handle(uint32_t);
};
}
