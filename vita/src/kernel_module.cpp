#include "vita_recomp/kernel_module.hpp"
#include <algorithm>
#include <cctype>
namespace vita_recomp {
namespace {
std::string lower(std::string s){
    for(auto& c:s)if(c>='A'&&c<='Z')c+=32;
    return s;
}
}
void KernelModule::load(const XexLayout& layout,const std::string& name){
    if(module_)throw std::logic_error("main module already loaded");
    if(name.empty()||name.size()>128||layout.header_bytes.size()<24||layout.header_bytes.size()>0xf00000)
        throw std::invalid_argument("invalid main module data");
    for(unsigned char ch:name)if(ch<32||ch>126||ch=='"')throw std::invalid_argument("invalid module name");
    constexpr uint32_t module=0x6d000000,header=0x6d001000,page=GuestMemory::page_size;
    uint32_t length=uint32_t((layout.header_bytes.size()+page-1)&~size_t(page-1));
    if(!memory_.commit(module,length+page))throw std::runtime_error("module metadata budget exceeded");
    try{
        memory_.write(header,layout.header_bytes.data(),layout.header_bytes.size());
        for(uint32_t offset:{0u,8u,16u}){
            memory_.store<uint32_t>(module+offset,module+offset);
            memory_.store<uint32_t>(module+offset+4,module+offset);
        }
        memory_.store<uint32_t>(module+0x1c,layout.image.base);
        memory_.store<uint32_t>(module+0x20,layout.image.size);
        memory_.store<uint32_t>(module+0x38,layout.image.size);
        memory_.store<uint32_t>(module+0x3c,layout.image.entry);
        memory_.store<uint16_t>(module+0x40,1);
        memory_.store<uint32_t>(module+0x58,header);
        // Full and base name each use the same registered main-module name.
        for(uint32_t off:{0x24u,0x2cu}){
            memory_.store<uint16_t>(module+off,uint16_t(name.size()*2));
            memory_.store<uint16_t>(module+off+2,uint16_t(name.size()*2+2));
            memory_.store<uint32_t>(module+off+4,module+0x300);
        }
        for(size_t i=0;i<name.size();++i)memory_.store<uint16_t>(module+0x300+uint32_t(i*2),uint8_t(name[i]));
        const std::string cmd="\""+name+"\"";
        memory_.write(module+0x200,cmd.c_str(),cmd.size()+1);
        memory_.store<uint32_t>(module+0x100,module); // XexExecutableModuleHandle
        memory_.store<uint8_t>(module+0x114,1); // one active guest execution CPU, no fabricated HDD
        std::vector<VariableImport> v{{"xboxkrnl.exe",0x193,module+0x100},
             {"xboxkrnl.exe",0x1ae,module+0x200},{"xboxkrnl.exe",0x156,module+0x110},
             {"xboxkrnl.exe",0x1b,module+0x140},{"xboxkrnl.exe",0xe,module+0x160},
             {"xboxkrnl.exe",0x17,module+0x180},{"xboxkrnl.exe",0x59,module+0x104},
             {"xboxkrnl.exe",0x1be,module+0x1a0},{"xboxkrnl.exe",0x1bf,module+0x1a4},
             {"xboxkrnl.exe",0x1c1,module+0x1b0}};
        memory_.store<uint32_t>(module+0x140+0x18,0x54687264); // Thrd
        memory_.store<uint32_t>(module+0x160+0x18,0x45766e74); // Evnt
        memory_.store<uint32_t>(module+0x180+0x18,0x53656d61); // Sema
        // Debug monitor pointer is null because none is attached. The two
        // video globals are writable pointer slots, initially no D3D devices.
        uint32_t lock=module+0x1b0;
        memory_.store<uint8_t>(lock,1);memory_.store<uint8_t>(lock+1,40);
        memory_.store<uint32_t>(lock+8,lock+8);memory_.store<uint32_t>(lock+12,lock+8);
        memory_.store<uint32_t>(lock+16,UINT32_MAX);
        // Advertise the original imported ABI version, NOT a claim that
        // every service from that kernel version has been implemented.
        for(const auto& library:layout.libraries)if(library.name=="xboxkrnl.exe"&&library.version){
            auto value=library.version;version_=value;
            memory_.store<uint16_t>(module+0x120,uint16_t(value>>28));
            memory_.store<uint16_t>(module+0x122,uint16_t((value>>24)&15));
            memory_.store<uint16_t>(module+0x124,uint16_t((value>>8)&0xffff));
            memory_.store<uint8_t>(module+0x126,uint8_t(value));
            v.push_back({"xboxkrnl.exe",0x158,module+0x120});break;
        }
        if(!memory_.protect(header,length,false))throw std::logic_error("module header protect failed");
        name_=lower(name);variables_=std::move(v);
    }catch(...){memory_.unmap(module,length+page);throw;}
    module_=module;header_=header;header_size_=uint32_t(layout.header_bytes.size());
}
uint32_t KernelModule::module_handle(uint32_t ptr)const{
    if(!module_)return 0;
    if(!ptr)return module_;
    std::string requested;
    for(unsigned i=0;i<128;++i){
        if(uint64_t(ptr)+i>=GuestMemory::address_limit)return 0;
        auto c=memory_.load<uint8_t>(ptr+i);
        if(!c)return lower(requested)==name_?module_:0;
        requested+=char(c);
    }
    return 0;
}
uint32_t KernelModule::header_field(uint32_t header,uint32_t key)const{
    if(!header_||header!=header_)return 0;
    auto count=memory_.load<uint32_t>(header+20);
    if(24ull+8ull*count>header_size_)return 0;
    for(uint32_t i=0;i<count;++i){
        auto off=24+i*8;
        if(memory_.load<uint32_t>(header+off)!=key)continue;
        auto value=memory_.load<uint32_t>(header+off+4),tag=key&255;
        if(tag==0)return value;
        if(tag==1)return header+off+4;
        if(tag==255){
            if(uint64_t(value)+4>header_size_)return 0;
            auto length=memory_.load<uint32_t>(header+value);
            if(length<4||uint64_t(value)+length>header_size_)return 0;
        }else if(uint64_t(value)+tag*4>header_size_)return 0;
        return header+value;
    }
    return 0;
}
uint32_t KernelModule::privilege(uint32_t bit)const{
    return bit<32?((header_field(header_,0x30000)>>bit)&1):0;
}
}
