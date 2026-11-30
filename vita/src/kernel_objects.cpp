#include "vita_recomp/kernel_objects.hpp"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <set>
#include <thread>
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#endif

namespace vita_recomp {
namespace {
constexpr uint32_t success=0,invalid=0xc000000d,invalid_handle=0xc0000008,
    unsupported=0xc00000bb,timeout=0x102,eof=0xc0000011,denied=0xc0000022,
    not_found=0xc0000034,name_exists=0x40000000,limit_exceeded=0xc000012b,
    no_memory=0xc0000017,io_error=0xc0000185;
constexpr uint64_t filetime_epoch=116444736000000000ull;
uint64_t now_100ns(){
    using namespace std::chrono;
    return filetime_epoch+duration_cast<duration<int64_t,std::ratio<1,10000000>>>(system_clock::now().time_since_epoch()).count();
}
// Positive NT time is absolute FILETIME, negative is relative 100 ns.
uint64_t delay_ticks(uint64_t raw){
    if(raw>>63)return 0-raw;
    const auto now=now_100ns();return raw>now?raw-now:0;
}
void sleep_ticks(uint64_t ticks){
    uint64_t us=(ticks+9)/10;
#ifdef __vita__
    while(us){auto n=uint32_t(std::min<uint64_t>(us,1000000));sceKernelDelayThread(n);us-=n;}
#else
    std::this_thread::sleep_for(std::chrono::microseconds(us));
#endif
}
std::string normalize(std::string name,bool path){
    for(auto& c:name){unsigned char ch=c;
        if(ch<32||ch>=127)throw std::invalid_argument("invalid guest name");
        if(c>='A'&&c<='Z')c+=32;
        if(path&&c=='\\')c='/';
    }
    if(path){
        if(name.empty()||name.size()>1024)throw std::invalid_argument("invalid guest path");
        for(size_t i=0;i<name.size();){
            auto j=name.find('/',i);auto part=name.substr(i,j==std::string::npos?j:j-i);
            if(part=="."||part==".."||part.empty()||part.back()=='.'||part.back()==' ')
                throw std::invalid_argument("unsafe guest path");
            if(j==std::string::npos)break;
            i=j+1;
        }
    }
    return name;
}
}
void KernelObjects::set_bootstrap_thread(uint32_t p){
    thread_=std::make_shared<Object>(Kind::thread);thread_->guest=p;guest_objects_[p]=thread_;
}
void KernelObjects::mount_read_only(const std::string& prefix,const std::string& root,
                                     const std::vector<std::string>& paths){
    auto p=normalize(prefix,false);
    if(p.empty()||p.back()!=':'||p.find('/')!=std::string::npos)throw std::invalid_argument("invalid mount prefix");
    std::map<std::string,std::string> pending;
    for(const auto& rel:paths){
        auto n=normalize(rel,true);
        if(n.find(':')!=std::string::npos||rel.find('\\')!=std::string::npos||rel.front()=='/'||rel.back()=='/')
            throw std::invalid_argument("invalid relative mount path");
        auto absolute=root+"/"+rel;
        ReadOnlyDisc probe(absolute);
        (void)probe;
        auto key=p+"/"+n;
        if(files_.count(key)||!pending.emplace(key,absolute).second)throw std::invalid_argument("duplicate mount file");
    }
    files_.merge(pending);
}
uint32_t KernelObjects::handle(Ptr object){
    if(!object||handles_.size()>=4096||next_handle_>=0xfffffffc)return 0;
    auto h=next_handle_;next_handle_+=4;handles_.emplace(h,std::move(object));return h;
}
KernelObjects::Ptr KernelObjects::lookup(uint32_t h)const {
    if(h==0xfffffffe)return thread_;
    auto i=handles_.find(h);return i==handles_.end()?nullptr:i->second;
}
void KernelObjects::init_dispatcher(uint32_t a,uint8_t type,uint32_t s,uint32_t limit){
    std::array<uint8_t,20> zero{};
    memory_.write(a,zero.data(),type==5?20:16);
    memory_.store<uint8_t>(a,type);
    memory_.store<uint32_t>(a+4,s);
    memory_.store<uint32_t>(a+8,a+8);memory_.store<uint32_t>(a+12,a+8);
    if(type==5)memory_.store<uint32_t>(a+16,limit);
}
KernelObjects::Ptr KernelObjects::make_dispatcher(Kind k,uint32_t type,uint32_t s){
    // Keep stale guest pointers invalid; monotonic allocation over the
    // dedicated 16 MiB window. Actual RAM is reclaimed on last handle close.
    if(next_object_>=0x6f000000)return {};
    auto obj=std::make_shared<Object>(k);
    auto a=next_object_;
    if(!memory_.commit(a,GuestMemory::page_size))return {};
    next_object_+=GuestMemory::page_size;
    obj->guest=a;obj->owned_memory=&memory_;
    obj->limit=k==Kind::semaphore?type:1;
    init_dispatcher(a,k==Kind::semaphore?5:uint8_t(type),s,obj->limit);
    guest_objects_[a]=obj;return obj;
}
KernelObjects::Ptr KernelObjects::native(uint32_t p){
    if(!p)return {};
    auto it=guest_objects_.find(p);
    if(it!=guest_objects_.end()){
        auto o=it->second.lock();if(o)return o;
        // Expired allocated object: do not reanimate a stale pointer.
        if(p>=0x6e000000&&p<0x6f000000)return {};
    }
    uint8_t type=memory_.load<uint8_t>(p);
    if(type!=0&&type!=1&&type!=5)return {};
    auto o=std::make_shared<Object>(type==5?Kind::semaphore:Kind::event);
    o->guest=p;o->limit=type==5?memory_.load<uint32_t>(p+16):1;
    return o;
}
uint32_t KernelObjects::state(const Object& o)const{
    if(o.kind==Kind::file)return 1;
    return memory_.load<uint32_t>(o.guest+4);
}
void KernelObjects::signal(Object& o,uint32_t s){
    if(o.kind!=Kind::event&&o.kind!=Kind::semaphore)throw std::logic_error("invalid dispatcher object");
    memory_.store<uint32_t>(o.guest+4,s);
}
std::string KernelObjects::object_name(uint32_t attrs,bool path) const {
    if(!attrs)return {};
    memory_.raw_read(attrs,12,4);
    const auto root=memory_.load<uint32_t>(attrs);
    if(root&&root!=0xfffffffd)throw std::invalid_argument("relative root handle unsupported");
    auto desc=memory_.load<uint32_t>(attrs+4);
    if(!desc)return {};
    memory_.raw_read(desc,8,4);
    auto len=memory_.load<uint16_t>(desc),max=memory_.load<uint16_t>(desc+2);
    auto ptr=memory_.load<uint32_t>(desc+4);
    if(len>max||len>1024||(!ptr&&len))throw std::invalid_argument("invalid ANSI descriptor");
    if(!len)return {};
    auto name=memory_.read_string(ptr,len);
    // Xbox DOS namespace alias. No native device paths are exposed.
    if(path&&name.rfind("\\??\\",0)==0)name.erase(0,4);
    return normalize(name,path);
}
uint32_t KernelObjects::wait(const std::vector<Ptr>& objects,bool any,uint32_t time,uint32_t alertable){
    if(objects.empty()||objects.size()>64)return invalid;
    if(alertable)return unsupported; // APC delivery is not implemented.
    std::set<const Object*> unique;std::set<uint32_t> addresses;
    for(auto& o:objects){
        if(!o)return invalid_handle;
        if(!unique.insert(o.get()).second||(o->guest&&!addresses.insert(o->guest).second))return invalid;
    }
    auto consume=[&](Object& o){
        if(o.kind==Kind::semaphore)signal(o,state(o)-1);
        else if(o.kind==Kind::event&&memory_.load<uint8_t>(o.guest)==1)signal(o,0);
    };
    if(any){
        for(size_t i=0;i<objects.size();++i)if(state(*objects[i])){consume(*objects[i]);return uint32_t(i);}
    }else if(std::all_of(objects.begin(),objects.end(),[&](const Ptr& o){return state(*o)!=0;})){
        for(auto& o:objects)consume(*o);
        return success;
    }
    // No scheduler yet: an unsignaled infinite wait cannot make progress.
    // Finite waits still respect their duration; huge waits are explicit.
    if(!time)return unsupported;
    uint64_t ticks=delay_ticks(memory_.load<uint64_t>(time));
    if(ticks>600000000ull)return unsupported;
    sleep_ticks(ticks);return timeout;
}
uint32_t KernelObjects::iosb(uint32_t a,uint32_t s,uint32_t bytes){
    if(a){memory_.raw_write(a,8,4);memory_.store<uint32_t>(a,s);memory_.store<uint32_t>(a+4,bytes);}
    return s;
}
uint32_t KernelObjects::open(const KernelArgs& a,bool create){
    if(!a[0]||!a[2])return iosb(a[3],invalid,0);
    memory_.raw_write(a[0],4,4);if(a[3])memory_.raw_write(a[3],8,4);
    memory_.store<uint32_t>(a[0],UINT32_MAX);
    uint32_t disposition=create?a[7]:1,options=create?a[8]:a[4];
    // Read-only mount: FILE_OPEN or FILE_OPEN_IF for existing files only.
    // Deny all write/delete access, directory creation, and overwrite.
    if((a[1]&0x500d0116u)||(disposition!=1&&disposition!=3)||(options&(0x1u|0x1000u)))
        return iosb(a[3],denied,0);
    std::string path;
    try{path=object_name(a[2],true);}catch(const std::invalid_argument&){return iosb(a[3],invalid,0);}
    auto f=files_.find(path);
    if(f==files_.end())return iosb(a[3],not_found,0);
    auto obj=std::make_shared<Object>(Kind::file);
    try{obj->file=std::make_unique<ReadOnlyDisc>(f->second);}catch(const std::exception&){return iosb(a[3],io_error,0);}
    auto h=handle(obj);if(!h)return iosb(a[3],no_memory,0);
    memory_.store<uint32_t>(a[0],h);
    return iosb(a[3],success,1); // FILE_OPENED
}
uint32_t KernelObjects::read_file(const KernelArgs& a){
    if(a[4])memory_.raw_write(a[4],8,4);
    auto f=lookup(a[0]);auto ev=a[1]?lookup(a[1]):nullptr;
    if(!f||f->kind!=Kind::file||(a[1]&&(!ev||ev->kind!=Kind::event)))return iosb(a[4],invalid_handle,0);
    if(a[2]&~1u)return iosb(a[4],unsupported,0);
    if(!a[6]){if(ev)signal(*ev,1);return iosb(a[4],success,0);}
    uint64_t offset=a[7]?memory_.load<uint64_t>(a[7]):UINT64_MAX;
    if(offset==UINT64_MAX)offset=f->position;
    // Some callers specify FILE_USE_FILE_POINTER_POSITION (-2).
    if(offset==UINT64_MAX-1)offset=f->position;
    if(offset>=f->file->size()){if(ev)signal(*ev,1);return iosb(a[4],eof,0);}
    uint32_t n=uint32_t(std::min<uint64_t>(a[6],f->file->size()-offset));
    if(uint64_t(a[5])+n>GuestMemory::address_limit)return iosb(a[4],invalid,0);
    // Validate the complete range before disk access; no assumption that
    // guest pages share contiguous host addresses.
    for(uint64_t p=a[5];p<uint64_t(a[5])+n;){
        memory_.raw_write(uint32_t(p),1);p=std::min<uint64_t>((p&~4095ull)+4096,uint64_t(a[5])+n);
    }
    std::array<uint8_t,16384> buffer{};
    uint32_t done=0;
    try{
        while(done<n){auto count=std::min<uint32_t>(n-done,buffer.size());
            f->file->read(offset+done,buffer.data(),count);
            memory_.write(a[5]+done,buffer.data(),count);done+=count;
        }
    }catch(const std::exception&){if(ev)signal(*ev,1);return iosb(a[4],io_error,done);}
    f->position=offset+done;
    auto status=iosb(a[4],success,done);if(ev)signal(*ev,1);return status;
}
void KernelObjects::network_info(uint32_t a,uint64_t size){
    std::array<uint8_t,56> zero{};memory_.write(a,zero.data(),zero.size());
    // Size from the actual backing file; timestamps unavailable via portable
    // read-only stream ABI, zero explicitly represents unspecified values.
    memory_.store<uint64_t>(a+32,(size+4095)&~4095ull);
    memory_.store<uint64_t>(a+40,size);memory_.store<uint32_t>(a+48,1);
}
uint32_t KernelObjects::file_info(const KernelArgs& a,bool set){
    if(a[1])memory_.raw_write(a[1],8,4);
    auto f=lookup(a[0]);
    if(!f||f->kind!=Kind::file)return iosb(a[1],invalid_handle,0);
    if(a[4]==14){ // FilePositionInformation
        if(a[3]<8)return iosb(a[1],0xc0000004,0);
        if(set){auto v=memory_.load<uint64_t>(a[2]);if(v>>63)return iosb(a[1],invalid,0);f->position=v;}
        else memory_.store<uint64_t>(a[2],f->position);
        return iosb(a[1],success,8);
    }
    if(set)return iosb(a[1],denied,0);
    if(a[4]==5){ // FileStandardInformation
        if(a[3]<24)return iosb(a[1],0xc0000004,0);
        std::array<uint8_t,24> zero{};memory_.write(a[2],zero.data(),zero.size());
        auto size=f->file->size();memory_.store<uint64_t>(a[2],(size+4095)&~4095ull);
        memory_.store<uint64_t>(a[2]+8,size);memory_.store<uint32_t>(a[2]+16,1);
        return iosb(a[1],success,24);
    }
    if(a[4]==34){if(a[3]<56)return iosb(a[1],0xc0000004,0);network_info(a[2],f->file->size());return iosb(a[1],success,56);}
    if(a[4]==17){if(a[3]<4)return iosb(a[1],0xc0000004,0);memory_.store<uint32_t>(a[2],0);return iosb(a[1],success,4);}
    return iosb(a[1],0xc0000003,0);
}
bool KernelObjects::invoke(uint16_t id,const KernelArgs& a,Result& r){
    r={};
    switch(id){
        case 0xd1:case 0xd5:{
            if(!a[0]||(id==0xd1&&(a[2]>1||a[3]>1))||(id==0xd5&&(!a[3]||a[2]>a[3]||a[3]>INT32_MAX))){r.value=invalid;break;}
            memory_.raw_write(a[0],4,4);
            std::string name;
            try{name=object_name(a[1]);}catch(const std::invalid_argument&){r.value=invalid;break;}
            auto kind=id==0xd1?Kind::event:Kind::semaphore;
            Ptr obj;auto i=names_.find(name);
            if(!name.empty()&&i!=names_.end())obj=i->second.lock();
            if(obj&&obj->kind!=kind){r.value=invalid_handle;break;}
            bool existing=bool(obj);
            if(!obj)obj=make_dispatcher(kind,id==0xd1?a[2]:a[3],id==0xd1?a[3]:a[2]);
            auto h=handle(obj);
            if(!h){r.value=no_memory;break;}
            if(!name.empty())names_[name]=obj;
            memory_.store<uint32_t>(a[0],h);r.value=existing?name_exists:success;break;}
        case 0xcf:r.value=handles_.erase(a[0])?success:invalid_handle;break;
        case 0xda:{
            if(a[2]>1){r.value=invalid;break;}
            if(a[1])memory_.raw_write(a[1],4,4);
            auto obj=lookup(a[0]);if(!obj){r.value=invalid_handle;break;}
            if(a[1]){auto h=handle(obj);if(!h){r.value=no_memory;break;}memory_.store<uint32_t>(a[1],h);}
            if(a[2]==1)handles_.erase(a[0]);
            break;}
        case 0x110:{
            auto o=lookup(a[0]);
            if(!o){r.value=invalid_handle;break;}
            if(!o->guest){r.value=unsupported;break;}
            uint32_t expected=o->kind==Kind::thread?thread_type_:o->kind==Kind::event?event_type_:semaphore_type_;
            if(a[1]&&(!expected||expected!=a[1])){r.value=0xc0000024;break;}
            if(a[2])memory_.raw_write(a[2],4,4);
            auto& ref=references_[o->guest];
            if(ref.second==UINT32_MAX){r.value=no_memory;break;}
            ref.first=o;++ref.second;
            if(a[2])memory_.store<uint32_t>(a[2],o->guest);
            break;}
        case 0x105:{
            auto i=references_.find(a[0]);if(i==references_.end())throw std::runtime_error("unbalanced object dereference");
            if(!--i->second.second)references_.erase(i);
            break;}
        case 0xce:case 0xf6:case 0xf3:{
            auto o=lookup(a[0]);bool sem=id==0xf3;
            if(!o||o->kind!=(sem?Kind::semaphore:Kind::event)){r.value=invalid_handle;break;}
            auto out=sem?a[2]:id==0xf6?a[1]:0;
            if(out)memory_.raw_write(out,4,4);
            auto previous=state(*o);
            if(sem&&(!a[1]||uint64_t(previous)+a[1]>o->limit)){r.value=limit_exceeded;break;}
            signal(*o,sem?previous+a[1]:id==0xce?0:1);
            if(out)memory_.store<uint32_t>(out,previous);
            break;}
        case 0x70:case 0x74:{
            if(!a[0]||(id==0x70&&(a[1]>1||a[2]>1))||(id==0x74&&(!a[2]||a[1]>a[2])))
                throw std::runtime_error("invalid native dispatcher initializer");
            init_dispatcher(a[0],id==0x70?uint8_t(a[1]):5,id==0x70?a[2]:a[1],a[2]);r.writes_r3=false;break;}
        case 0x8f:case 0x9d:{
            auto o=native(a[0]);if(!o||o->kind!=Kind::event||(id==0x9d&&a[2]))
                throw std::runtime_error("unsupported native event operation");
            r.value=state(*o);signal(*o,id==0x9d?1:0);break;}
        case 0xfd:r.value=wait({lookup(a[0])},true,a[3],a[2]);break;
        case 0xb0:r.value=wait({native(a[0])},true,a[4],a[3]);break;
        case 0xfe:case 0xaf:{
            if(!a[0]||a[0]>64||a[2]>1||!a[1]||uint64_t(a[1])+a[0]*4>GuestMemory::address_limit){r.value=invalid;break;}
            std::vector<Ptr> list;list.reserve(a[0]);
            for(uint32_t i=0;i<a[0];++i){auto p=memory_.load<uint32_t>(a[1]+i*4);list.push_back(id==0xfe?lookup(p):native(p));}
            r.value=wait(list,a[2]==1,id==0xfe?a[5]:a[6],id==0xfe?a[4]:a[5]);break;}
        case 0x5a:{
            if(a[1]||!a[2]){r.value=unsupported;break;}auto ticks=delay_ticks(memory_.load<uint64_t>(a[2]));
            if(ticks>600000000ull){r.value=unsupported;break;}sleep_ticks(ticks);break;}
        case 0xd2:case 0xdf:r.value=open(a,id==0xd2);break;
        case 0xf0:r.value=read_file(a);break;
        case 0xe7:{
            if(!a[0]||!a[1]){r.value=invalid;break;}
            std::string path;
            try{path=object_name(a[0],true);}catch(const std::invalid_argument&){r.value=invalid;break;}
            auto f=files_.find(path);if(f==files_.end()){r.value=not_found;break;}
            uint64_t size;
            try{ReadOnlyDisc file(f->second);size=file.size();}catch(const std::exception&){r.value=io_error;break;}
            network_info(a[1],size);break;}
        case 0xe8:case 0xf7:r.value=file_info(a,id==0xf7);break;
        case 0xdb:{auto o=lookup(a[0]);r.value=iosb(a[1],o&&o->kind==Kind::file?success:invalid_handle,0);break;}
        default:return false;
    }
    return true;
}
}
