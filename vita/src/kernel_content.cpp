#include "vita_recomp/kernel_content.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cerrno>
#ifdef __vita__
#include <psp2/io/dirent.h>
#include <psp2/io/stat.h>
#include <psp2/io/devctl.h>
#include <psp2/io/fcntl.h>
#include <psp2common/kernel/iofilemgr.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#endif

namespace vita_recomp {
namespace {
constexpr uint32_t bad=87,missing=3,exists=183,denied=5,unsupported=50,not_connected=1167,
    memory_error=8,busy=170,io_error=1117,disk_full=112;
bool directory(const std::string& path){
#ifdef __vita__
    SceIoStat st{};return sceIoGetstat(path.c_str(),&st)>=0&&SCE_S_ISDIR(st.st_mode);
#else
    struct stat st{};return lstat(path.c_str(),&st)==0&&S_ISDIR(st.st_mode);
#endif
}
bool make_directory(const std::string& p){
#ifdef __vita__
    return sceIoMkdir(p.c_str(),0777)>=0;
#else
    return mkdir(p.c_str(),0700)==0;
#endif
}
void remove_empty(const std::string& p){
#ifdef __vita__
    sceIoRmdir(p.c_str());
#else
    rmdir(p.c_str());
#endif
}
void remove_new_file(const std::string& p){
#ifdef __vita__
    sceIoRemove(p.c_str());
#else
    unlink(p.c_str());
#endif
}
std::string profile_prefix(uint64_t xuid){
    char text[18];std::snprintf(text,sizeof(text),"%016llx-",static_cast<unsigned long long>(xuid));return text;
}
uint32_t be32(const uint8_t* p){
    return uint32_t(p[0])<<24|uint32_t(p[1])<<16|uint32_t(p[2])<<8|p[3];
}
void set32(uint8_t* p,uint32_t n){
    for(unsigned i=0;i<4;++i)p[i]=uint8_t(n>>(24-i*8));
}
bool safe_identifier(std::string& s,size_t max){
    if(s.empty()||s.size()>max||s.front()=='.'||s.back()=='.')return false;
    for(auto& c:s){
        if(c>='A'&&c<='Z')c+=32;
        if(!((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_'||c=='-'||c=='.'))return false;
    }
    return true;
}
}
void KernelContent::mount(const std::string& root){
    if(!root_.empty()||!SaveFile::prepare_root(root))throw std::runtime_error("invalid content storage root");
    root_=root;
}
bool KernelContent::profile(uint32_t user,uint64_t& xuid)const{
    if(user==0){xuid=platform_.offline_id();return true;} // zero = anonymous local slot
    if(user==0xfe||user==0xff){xuid=0;return true;} // common local saves
    return false;
}
std::string KernelContent::read_root(uint32_t p)const{
    if(!p)return {};
    std::string root;
    for(unsigned i=0;i<=32;++i){
        if(uint64_t(p)+i>=GuestMemory::address_limit)return {};
        auto c=memory_.load<uint8_t>(p+i);if(!c){
            if(!root.empty()&&root.back()==':')root.pop_back();
            if(!safe_identifier(root,31)||root.find('.')!=std::string::npos)return {};
            return root+":";
        }
        root+=char(c);
    }
    return {};
}
bool KernelContent::decode_package(Record raw,uint64_t xuid,Package& out)const{
    auto device=be32(raw.data()),type=be32(raw.data()+4);
    if((device!=0&&device!=device_id)||type!=1)return false;
    auto start=raw.data()+0x108;size_t len=0;while(len<42&&start[len])++len;
    std::string name(reinterpret_cast<const char*>(start),len);
    if(!safe_identifier(name,42))return false;
    // Canonical device and zero unused name/padding bytes. Preserve BE
    // display name, but require a terminator in the fixed 128-unit array.
    bool terminated=false;
    for(size_t i=8;i<0x108;i+=2){
        if(!raw[i]&&!raw[i+1]){terminated=true;std::fill(raw.begin()+i,raw.begin()+0x108,0);break;}
    }
    if(!terminated)return false;
    set32(raw.data(),device_id);
    std::fill(raw.begin()+0x108,raw.end(),0);
    std::copy(name.begin(),name.end(),raw.begin()+0x108);
    out={raw,profile_prefix(xuid)+name};return true;
}
bool KernelContent::read_package(uint32_t ptr,uint64_t xuid,Package& out)const{
    if(!ptr)return false;
    Record raw{};memory_.read(ptr,raw.data(),raw.size());return decode_package(raw,xuid,out);
}
bool KernelContent::load_package(const std::string& key,uint64_t xuid,Package& out)const{
    if(root_.empty()||!directory(root_)||!directory(root_+"/"+key+".files"))return false;
    uint32_t status=0,info=0;
    auto f=SaveFile::open(root_,key+".hdr",1,true,false,status,info);
    if(!f)return false;
    try{
        Record raw{};
        if(f->size()!=raw.size()||f->read(0,raw.data(),raw.size())!=raw.size())return false;
        return decode_package(raw,xuid,out)&&out.key==key;
    }catch(const std::runtime_error&){return false;}
}
bool KernelContent::list_packages(uint64_t xuid,std::vector<Package>& result)const{
    auto prefix=profile_prefix(xuid);
    bool ok=true;
    auto accept=[&](const std::string& n){
        if(n.rfind(prefix,0)!=0||n.size()<=prefix.size()+4||n.substr(n.size()-4)!=".hdr")return true;
        auto key=n.substr(0,n.size()-4),name=key.substr(prefix.size());
        if(!safe_identifier(name,42)||key!=prefix+name)return true;
        Package p;
        if(load_package(key,xuid,p)){
            if(result.size()>=256)return false;
            result.push_back(std::move(p));
        }return true;
    };
    // Count all directory records, not just accepted packages. Avoid an
    // unbounded scan of an unexpectedly large host directory.
    unsigned scanned=0;
#ifdef __vita__
    auto dir=sceIoDopen(root_.c_str());if(dir<0)return false;
    SceIoDirent e{};int n=0;
    while((n=sceIoDread(dir,&e))>0){
        if(++scanned>4096||!accept(e.d_name)){ok=false;break;}
    }
    if(n<0)ok=false;
    sceIoDclose(dir);
#else
    auto dir=opendir(root_.c_str());if(!dir)return false;
    while(true){
        errno=0;auto e=readdir(dir);if(!e){if(errno)ok=false;break;}
        if(++scanned>4096||!accept(e->d_name)){ok=false;break;}
    }
    closedir(dir);
#endif
    if(ok)std::sort(result.begin(),result.end(),[](auto& a,auto& b){return a.key<b.key;});
    return ok;
}
bool KernelContent::capacity(uint64_t& total,uint64_t& free)const{
    if(root_.empty()||!directory(root_))return false;
#ifdef __vita__
    auto colon=root_.find(':');if(colon==std::string::npos)return false;
    std::string device=root_.substr(0,colon+1);SceIoDevInfo info{};
    if(sceIoDevctl(device.c_str(),0x3001,nullptr,0,&info,sizeof(info))<0||info.max_size<0||info.free_size<0)return false;
    total=uint64_t(info.max_size);free=uint64_t(info.free_size);
#else
    struct statvfs info{};if(statvfs(root_.c_str(),&info)<0)return false;
    if(!info.f_frsize||info.f_bavail>info.f_blocks||uint64_t(info.f_blocks)>UINT64_MAX/info.f_frsize)return false;
    total=uint64_t(info.f_blocks)*info.f_frsize;free=uint64_t(info.f_bavail)*info.f_frsize;
#endif
    return free<=total;
}
KernelContent::Outcome KernelContent::create(const KernelArgs& a,uint64_t bytes){
    uint64_t xuid=0,total=0,free=0;Package requested;
    if(!profile(a[0],xuid)||!read_package(a[2],xuid,requested))return {bad,0};
    auto mount=read_root(a[1]);
    if(mount.empty()||a[3]<1||a[3]>5)return {bad,0};
    if(a[4])memory_.check_write(a[4],4,4);
    if(a[5])memory_.check_write(a[5],4,4);
    if(a[4])memory_.store<uint32_t>(a[4],0);
    if(a[5])memory_.store<uint32_t>(a[5],0); // no licensed content
    if(!capacity(total,free))return {not_connected,0};
    if(bytes>free||uint64_t(a[6])>free)return {disk_full,0};
    if(active_.size()>=64||!objects_.mount_available(mount))return {busy,0};
    Package stored;
    bool present=load_package(requested.key,xuid,stored);
    if(a[3]==1&&present)return {exists,0};
    if((a[3]==3||a[3]==5)&&!present)return {missing,0};
    // Never delete an existing user package for an overwrite request.
    if(present&&(a[3]==2||a[3]==5))return {unsupported,0};
    const auto folder=root_+"/"+requested.key+".files";
    for(auto& entry:active_)if(entry.second==folder)return {busy,0};
    if(!present){
        if(!make_directory(folder))return {denied,0};
        uint32_t status=0,info=0;
        auto hdr=SaveFile::open(root_,requested.key+".hdr",2,true,true,status,info);
        if(!hdr){remove_empty(folder);return {io_error,0};}
        bool written=false;
        try{size_t done=0;while(done<requested.record.size())
                done+=hdr->write(done,requested.record.data()+done,requested.record.size()-done);
            written=hdr->flush();
        }catch(const std::runtime_error&){}
        hdr.reset();
        if(!written){remove_new_file(root_+"/"+requested.key+".hdr");remove_empty(folder);return {io_error,0};}
    }
    try{
        objects_.mount_save(mount,folder);
        try{active_.emplace(mount,folder);}
        catch(...){objects_.unmount_save(mount,folder);throw;}
    }catch(const std::exception&){return {io_error,0};}
    auto disposition=present?2u:1u;
    if(a[4])memory_.store<uint32_t>(a[4],disposition);
    return {0,disposition};
}
KernelContent::Outcome KernelContent::close(const KernelArgs& a){
    auto root=read_root(a[0]);auto it=active_.find(root);
    if(it==active_.end())return {missing,0};
    if(!objects_.unmount_save(root,it->second))return {busy,0};
    active_.erase(it);return {};
}
KernelContent::Outcome KernelContent::creator(const KernelArgs& a){
    uint64_t xuid=0;Package p;
    if(!a[2]||!profile(a[0],xuid)||!read_package(a[1],xuid,p))return {bad,0};
    memory_.check_write(a[2],4,4);if(a[3])memory_.check_write(a[3],8,4);
    Package stored;bool found=load_package(p.key,xuid,stored);
    memory_.store<uint32_t>(a[2],found?1:0);
    if(a[3])memory_.store<uint64_t>(a[3],found?xuid:0);
    return {found?0u:missing,0};
}
KernelContent::Outcome KernelContent::create_enum(const KernelArgs& a){
    uint64_t xuid=0;
    if(!a[6]||!a[4]||a[4]>64||!profile(a[0],xuid)||(a[1]!=0&&a[1]!=device_id)||a[3]!=0)return {bad,0};
    memory_.check_write(a[6],4,4);if(a[5])memory_.check_write(a[5],4,4);
    memory_.store<uint32_t>(a[6],0);if(a[5])memory_.store<uint32_t>(a[5],0);
    if(a[2]!=1)return {unsupported,0};
    if(root_.empty()||!directory(root_))return {not_connected,0};
    std::vector<Package> packages;
    if(!list_packages(xuid,packages))return {io_error,0};
    std::vector<uint8_t> records;
    records.reserve(packages.size()*record_size);
    for(auto& p:packages)records.insert(records.end(),p.record.begin(),p.record.end());
    auto h=objects_.create_enumerator(record_size,a[4],std::move(records));if(!h)return {memory_error,0};
    memory_.store<uint32_t>(a[6],h);if(a[5])memory_.store<uint32_t>(a[5],a[4]*record_size);return {};
}
KernelContent::Outcome KernelContent::select_device(uint32_t user,uint32_t type,uint32_t flags,uint64_t bytes,uint32_t out){
    uint64_t xuid,total,free;
    // One actual local save volume, no online/USB/cloud device fabrication.
    // Content type 0 = unspecified, 1 = saved game.
    if(!out||!profile(user,xuid)||(type!=0&&type!=1)||flags)return {bad,0};
    memory_.check_write(out,4,4);
    if(!capacity(total,free))return {not_connected,0};
    if(bytes>free)return {disk_full,0};
    memory_.store<uint32_t>(out,device_id);return {0,4};
}
bool KernelContent::supports(uint16_t id) noexcept{
    switch(id){case 0x250:case 0x259:case 0x25a:case 0x25c:case 0x25e:case 0x262:case 0x265:return true;default:return false;}
}
uint32_t KernelContent::overlapped(uint16_t id,const KernelArgs& a){
    switch(id){case 0x250:return a[5];case 0x259:return a[8];case 0x25a:case 0x265:return a[1];case 0x262:return a[4];default:return 0;}
}
KernelContent::Outcome KernelContent::invoke(uint16_t id,const KernelArgs& a,uint64_t bytes){
    switch(id){
    case 0x250:{
        if(a[1]||(a[4]&&a[5]))return {bad,0};
        if(a[4])memory_.check_write(a[4],4,4);
        uint32_t count=0;auto status=objects_.enumerate(a[0],a[2],a[3],count);
        if(a[4])memory_.store<uint32_t>(a[4],count);
        return {status,count};}
    case 0x259:return create(a,bytes);
    case 0x25a:return close(a);
    case 0x25c:return create_enum(a);
    case 0x262:return creator(a);
    case 0x25e:case 0x265:{
        uint64_t total=0,free=0;
        if(a[0]!=device_id||!capacity(total,free))return {not_connected,0};
        if(id==0x265)return {};
        if(!a[1])return {bad,0};
        std::array<uint8_t,80> data{};set32(data.data(),device_id);set32(data.data()+4,1);
        for(unsigned i=0;i<8;++i){data[8+i]=uint8_t(total>>(56-i*8));data[16+i]=uint8_t(free>>(56-i*8));}
        const char name[]="Local Save Storage";
        for(size_t i=0;i<sizeof(name)-1;++i)data[25+2*i]=uint8_t(name[i]);
        memory_.write(a[1],data.data(),data.size());return {};}
    default:throw std::logic_error("unknown content operation");
    }
}
}
