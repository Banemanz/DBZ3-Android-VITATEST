#include "vita_recomp/kernel_module.hpp"
#include <algorithm>
#include <cctype>
#include <set>
namespace vita_recomp {
namespace {
std::string lower(std::string s){
    for(auto& c:s)if(c>='A'&&c<='Z')c+=32;
    return s;
}
}
void KernelModule::load(const XexLayout& layout,const std::string& name){
    if(module_)throw std::logic_error("main module already loaded");
    if(name.empty()||name.size()>127||layout.header_bytes.size()<24||layout.header_bytes.size()>0xf00000)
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
             {"xboxkrnl.exe",0x17,module+0x180},{"xboxkrnl.exe",0x59,module+0x104},{"xboxkrnl.exe",0x266,module+0x108},
             {"xboxkrnl.exe",0x1be,module+0x1a0},{"xboxkrnl.exe",0x1bf,module+0x1a4},
             {"xboxkrnl.exe",0x1c1,module+0x1b0},
             {"xboxkrnl.exe",0xad,module+0x500},{"xboxkrnl.exe",0x1c0,module+0x518}};
        memory_.store<uint32_t>(module+0x518,500); // guest Xenos clock metadata
        memory_.store<uint32_t>(module+0x140+0x18,0x54687264); // Thrd
        memory_.store<uint32_t>(module+0x160+0x18,0x45766e74); // Evnt
        memory_.store<uint32_t>(module+0x180+0x18,0x53656d61); // Sema
        // Debug and certification monitor pointers are null because neither is attached. The two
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
        std::map<std::string,uint32_t> versions;
        for(auto& library:layout.libraries)versions.emplace(lower(library.name),library.version);
        name_=lower(name);variables_=std::move(v);import_versions_=std::move(versions);
        image_base_=layout.image.base;image_size_=layout.image.size;
    }catch(...){memory_.unmap(module,length+page);throw;}
    module_=module;header_=header;header_size_=uint32_t(layout.header_bytes.size());
}
std::string KernelModule::read_name(uint32_t ptr)const{
    if(!ptr)return {};
    std::string requested;
    for(unsigned i=0;i<128;++i){
        if(uint64_t(ptr)+i>=GuestMemory::address_limit)return {};
        auto c=memory_.load<uint8_t>(ptr+i);
        if(!c)return requested;
        if(c<32||c>126)return {};
        requested+=char(c);
    }
    return {};
}
void KernelModule::refresh_timestamp(uint32_t milliseconds){
    if(module_)memory_.store<uint32_t>(module_+0x510,milliseconds);
}
void KernelModule::validate_exports(const std::vector<Export>& exports){
    if(exports.size()>4096)throw std::invalid_argument("too many linked exports");
    std::set<uint16_t> ordinals;std::set<std::string> names;
    for(auto& e:exports){
        if((!e.ordinal&&e.name.empty())||!e.address||(e.address&3)||e.name.size()>127||
           (e.ordinal&&!ordinals.insert(e.ordinal).second)||(!e.name.empty()&&!names.insert(e.name).second))
            throw std::invalid_argument("invalid or duplicate linked export");
        for(unsigned char c:e.name)if(c<33||c>126)throw std::invalid_argument("invalid linked symbol name");
    }
}
void KernelModule::main_exports(std::vector<Export> exports){
    if(!module_)throw std::logic_error("main module not registered");
    validate_exports(exports);
    for(auto& e:exports)if(e.address<image_base_||uint64_t(e.address)>=uint64_t(image_base_)+image_size_)
        throw std::invalid_argument("main export outside image");
    main_exports_=std::move(exports);
}
uint32_t KernelModule::activate(Linked& m){
    constexpr uint32_t page=GuestMemory::page_size,end=0x6c800000;
    if(next_record_>=end||!memory_.commit(next_record_,page))return 0;
    auto p=next_record_;auto& im=m.image;
    try{
        for(uint32_t off:{0u,8u,16u}){
            memory_.store<uint32_t>(p+off,p+off);memory_.store<uint32_t>(p+off+4,p+off);
        }
        for(uint32_t off:{0x18u,0x1cu})memory_.store<uint32_t>(p+off,im.base);
        memory_.store<uint32_t>(p+0x20,im.size);memory_.store<uint32_t>(p+0x38,im.size);
        memory_.store<uint32_t>(p+0x3c,im.entry);memory_.store<uint16_t>(p+0x40,1);
        for(uint32_t off:{0x24u,0x2cu}){
            memory_.store<uint16_t>(p+off,uint16_t(im.name.size()*2));
            memory_.store<uint16_t>(p+off+2,uint16_t(im.name.size()*2+2));
            memory_.store<uint32_t>(p+off+4,p+0x100);
        }
        for(size_t i=0;i<im.name.size();++i)memory_.store<uint16_t>(p+0x100+uint32_t(i*2),uint8_t(im.name[i]));
    }catch(...){memory_.unmap(p,page);throw;}
    next_record_+=page;m.handle=p;m.refs=1;return p;
}
void KernelModule::register_linked(LinkedImage im){
    auto key=lower(im.name);
    if(im.name.empty()||im.name.size()>127||key==name_||linked_.size()>=64||linked_.count(key)||
       !im.base||!im.size||uint64_t(im.base)+im.size>GuestMemory::address_limit)
        throw std::invalid_argument("invalid linked module");
    for(unsigned char c:im.name)if(c<33||c>126||c=='/'||c=='\\'||c==':')
        throw std::invalid_argument("invalid linked module name");
    validate_exports(im.exports);
    for(auto& e:im.exports)if(e.address<im.base||uint64_t(e.address)>=uint64_t(im.base)+im.size)
        throw std::invalid_argument("linked export outside registered image");
    if(im.entry&&(im.entry<im.base||uint64_t(im.entry)>=uint64_t(im.base)+im.size))
        throw std::invalid_argument("linked entry outside image");
    auto [it,ok]=linked_.emplace(key,Linked{std::move(im),0,0});
    if(!ok)throw std::logic_error("duplicate linked module");
    try{if(it->second.image.pinned&&!activate(it->second))throw std::runtime_error("linked module budget");}
    catch(...){linked_.erase(it);throw;}
}
const KernelModule::Linked* KernelModule::find_handle(uint32_t h)const{
    if(!h)return nullptr;
    for(auto& item:linked_)if(item.second.handle==h)return &item.second;
    return nullptr;
}
KernelModule::Linked* KernelModule::find_handle(uint32_t h){
    return const_cast<Linked*>(static_cast<const KernelModule&>(*this).find_handle(h));
}
uint32_t KernelModule::module_handle(uint32_t ptr)const{
    if(!ptr)return module_;
    auto requested=lower(read_name(ptr));
    if(module_&&requested==name_)return module_;
    auto it=linked_.find(requested);
    return it==linked_.end()?0:it->second.handle;
}
uint32_t KernelModule::load_image(uint32_t ptr,uint32_t flags,uint32_t min_version,uint32_t out){
    constexpr uint32_t invalid=0xc000000d,no_file=0xc000000f,bad_version=0xc000007b,no_memory=0xc0000017;
    if(!out)return invalid;
    memory_.check_write(out,4,4);
    auto key=lower(read_name(ptr));uint32_t status=no_file,h=0;
    if(!ptr||key.empty()||flags)status=invalid;
    else if(module_&&key==name_){
        // The main import ABI version is not its own module version.
        if(min_version)status=bad_version;
        else if(main_refs_==UINT16_MAX)status=no_memory;
        else {memory_.store<uint16_t>(module_+0x40,++main_refs_);h=module_;status=0;}
    }else{
        auto it=linked_.find(key);
        if(it!=linked_.end()){
            auto& m=it->second;
            if(min_version>m.image.version)status=bad_version;
            else if(m.refs==UINT16_MAX)status=no_memory;
            else if(m.handle){memory_.store<uint16_t>(m.handle+0x40,++m.refs);h=m.handle;status=0;}
            else {h=activate(m);status=h?0:no_memory;}
        }
    }
    memory_.store<uint32_t>(out,h);return status;
}
uint32_t KernelModule::unload_image(uint32_t h){
    if(module_&&h==module_){
        if(main_refs_<=1)return 0xc000000d;
        memory_.store<uint16_t>(h+0x40,--main_refs_);return 0;
    }
    auto m=find_handle(h);if(!m)return 0xc0000008;
    if(m->refs==1){
        if(m->image.pinned)return 0; // resident system library
        if(!memory_.unmap(h,GuestMemory::page_size))throw std::logic_error("module record unmap");
        m->handle=0;m->refs=0;
    }else memory_.store<uint16_t>(h+0x40,--m->refs);
    return 0;
}
uint32_t KernelModule::procedure(uint32_t h,uint32_t id,uint32_t out,
                                const std::function<bool(uint32_t)>& mapped)const{
    if(!out)return 0xc000000d;
    memory_.check_write(out,4,4);
    const std::vector<Export>* exports=nullptr;
    if((!h||h==module_)&&module_)exports=&main_exports_;
    else if(auto m=find_handle(h))exports=&m->image.exports;
    if(!exports){memory_.store<uint32_t>(out,0);return 0xc0000008;}
    auto name=id>0xffff?read_name(id):std::string{};
    for(auto& e:*exports){
        if(id&&(id<=0xffff?e.ordinal==id:!name.empty()&&e.name==name)&&mapped&&mapped(e.address)){
            memory_.store<uint32_t>(out,e.address);return 0;
        }
    }
    memory_.store<uint32_t>(out,0);return 0xc0000263;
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
