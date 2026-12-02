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
    auto obj=std::make_shared<Object>(Kind::thread);obj->guest=p;
    guest_objects_[p]=obj;threads_[p]=obj;bootstrap_thread_=p;
}
uint32_t KernelObjects::register_thread(uint32_t p){
    auto obj=std::make_shared<Object>(Kind::thread);obj->guest=p;
    auto h=handle(obj);
    if(h){guest_objects_[p]=obj;threads_[p]=obj;}
    return h;
}
uint32_t KernelObjects::thread_address(uint32_t h)const {
    auto o=lookup(h);return o&&o->kind==Kind::thread?o->guest:0;
}
bool KernelObjects::reap_thread(uint32_t p){
    auto it=threads_.find(p);
    if(it==threads_.end()||p==bootstrap_thread_||it->second.use_count()!=1)return false;
    threads_.erase(it);guest_objects_.erase(p);return true;
}
void KernelObjects::discard_thread(uint32_t p,uint32_t h){
    handles_.erase(h);threads_.erase(p);guest_objects_.erase(p);
}
void KernelObjects::mount_read_only(const std::string& prefix,const std::string& root,
                                     const std::vector<std::string>& paths){
    auto p=normalize(prefix,false);
    if(p.empty()||p.back()!=':'||p.find('/')!=std::string::npos)throw std::invalid_argument("invalid mount prefix");
    if(volumes_.count(p)||save_roots_.count(p)||links_.count(p))throw std::invalid_argument("duplicate mount prefix");
    // The Xbox runtime exposes the title media through both game: and D:.
    // Establish the DOS drive at mount time; startup may use it before
    // any guest ObCreateSymbolicLink call.
    if(p=="game:"&&!mount_available("d:"))throw std::invalid_argument("duplicate disc drive");
    std::map<std::string,std::string> pending;
    std::map<std::string,std::map<std::string,Entry>> dirs;
    dirs[p];uint64_t total=0;
    for(const auto& rel:paths){
        auto n=normalize(rel,true);
        if(n.find(':')!=std::string::npos||rel.find('\\')!=std::string::npos||rel.front()=='/'||rel.back()=='/')
            throw std::invalid_argument("invalid relative mount path");
        auto absolute=root+"/"+rel;
        ReadOnlyDisc probe(absolute);
        auto bytes=probe.size();
        if(bytes>UINT64_MAX-4095||total>UINT64_MAX-((bytes+4095)&~4095ull))throw std::invalid_argument("mount size overflow");
        total+=(bytes+4095)&~4095ull;
        auto key=p+"/"+n;
        if(files_.count(key)||!pending.emplace(key,absolute).second)throw std::invalid_argument("duplicate mount file");
        std::string parent=p;
        for(size_t start=0;;){
            auto slash=n.find('/',start);bool directory=slash!=std::string::npos;
            auto component=n.substr(start,directory?slash-start:slash);
            auto display=rel.substr(start,directory?slash-start:slash);
            auto& list=dirs[parent];auto it=list.find(component);
            if(it!=list.end()){
                if(!directory||!it->second.directory)throw std::invalid_argument("file/directory collision");
            }else list.emplace(component,Entry{display,directory?0:bytes,directory});
            if(!directory)break;
            parent+="/"+component;dirs[parent];start=slash+1;
        }
    }
    std::map<std::string,std::vector<Entry>> packed;
    for(auto& dir:dirs){
        auto& list=packed[dir.first];
        for(auto& entry:dir.second)list.push_back(std::move(entry.second));
    }
    files_.merge(pending);directories_.merge(packed);volumes_[p]=total;
    if(p=="game:")links_.emplace("d:",p);

}
void KernelObjects::mount_save(const std::string& prefix,const std::string& root){
    auto p=normalize(prefix,false);
    if(p.empty()||p.back()!=':'||p.find('/')!=std::string::npos||volumes_.count(p)||save_roots_.count(p)||links_.count(p))
        throw std::invalid_argument("invalid save mount");
    if(!SaveFile::prepare_root(root))throw std::runtime_error("cannot prepare separate save folder");
    save_roots_[p]=root;
}
bool KernelObjects::mount_available(const std::string& prefix)const{
    try{
        auto p=normalize(prefix,false);
        return !p.empty()&&p.back()==':'&&p.find('/')==std::string::npos&&!volumes_.count(p)&&!save_roots_.count(p)&&!links_.count(p);
    }catch(const std::invalid_argument&){return false;}
}
std::string KernelObjects::resolve_path(std::string path)const{
    if(path.rfind("\\??\\",0)==0)path.erase(0,4);
    // Only the virtual CD device is exposed: it maps to the verified
    // read-only mount, never a host absolute device/path.
    for(auto& c:path){if(c=='\\')c='/';if(c>='A'&&c<='Z')c+=32;}
    constexpr const char* cd="/device/cdrom0";
    constexpr size_t cdlen=14;
    if(path.compare(0,cdlen,cd)==0&&(path.size()==cdlen||path[cdlen]=='/')){
        if(!volumes_.count("game:"))throw std::invalid_argument("disc not mounted");
        path="game:"+path.substr(cdlen);
    }
    auto value=normalize(path,true);
    if(value.size()>1&&value.back()=='/')value.pop_back();
    auto slash=value.find('/');
    auto link=links_.find(value.substr(0,slash));
    if(link!=links_.end())value=link->second+(slash==std::string::npos?"":value.substr(slash));
    return value;
}
uint32_t KernelObjects::create_symbolic_link(uint32_t name,uint32_t target){
    try{
        auto alias=ansi_name(name);
        if(alias.rfind("\\??\\",0)==0)alias.erase(0,4);
        alias=normalize(alias,false);
        if(alias.empty()||alias.size()>32||alias.back()!=':'||alias.find_first_of("/\\")!=std::string::npos||
           alias.find(':')!=alias.size()-1||!mount_available(alias))return invalid;
        auto dest=resolve_path(ansi_name(target));
        auto prefix=dest.substr(0,dest.find('/'));
        // Flatten to the real mounted path at creation, preventing alias
        // cycles, arbitrary host namespace access or mutable link chains.
        if(!volumes_.count(prefix)&&!save_roots_.count(prefix))return not_found;
        if(volumes_.count(prefix)&&!directories_.count(dest)&&!files_.count(dest))return not_found;
        if(links_.size()>=64)return no_memory;
        links_.emplace(alias,dest);return success;
    }catch(const std::invalid_argument&){return invalid;}
}
uint32_t KernelObjects::delete_symbolic_link(uint32_t name){
    try{
        auto alias=ansi_name(name);
        if(alias.rfind("\\??\\",0)==0)alias.erase(0,4);
        return links_.erase(normalize(alias,false))?success:not_found;
    }catch(const std::invalid_argument&){return invalid;}
}
bool KernelObjects::is_title_object(uint32_t value)const{
    if(lookup(value))return true;
    auto i=guest_objects_.find(value);return i!=guest_objects_.end()&&!i->second.expired();
}
bool KernelObjects::unmount_save(const std::string& prefix,const std::string& root){
    auto p=normalize(prefix,false);auto it=save_roots_.find(p);
    if(it==save_roots_.end()||it->second!=root)return false;
    // A caller must close its files before removing the package namespace.
    for(auto& h:handles_)if(h.second->save&&h.second->path.rfind(p+"/",0)==0)return false;
    // Retain no aliases into an unmounted save package.
    for(auto i=links_.begin();i!=links_.end();){
        if(i->second==p||i->second.rfind(p+"/",0)==0)i=links_.erase(i);else ++i;
    }
    save_roots_.erase(it);return true;
}
uint32_t KernelObjects::create_enumerator(size_t width,uint32_t per_call,std::vector<uint8_t> records){
    if(!width||width>4096||!per_call||per_call>64||records.size()%width||records.size()/width>256)return 0;
    auto o=std::make_shared<Object>(Kind::enumerator);
    o->records=std::move(records);o->record_size=width;o->per_call=per_call;
    return handle(o);
}
uint32_t KernelObjects::enumerate(uint32_t h,uint32_t buffer,uint32_t capacity,uint32_t& count){
    count=0;auto o=lookup(h);
    if(!o||o->kind!=Kind::enumerator)return 6; // ERROR_INVALID_HANDLE
    if(!buffer)return 87;
    auto remaining=o->records.size()/o->record_size-o->record_cursor;
    if(!remaining)return 18; // ERROR_NO_MORE_FILES
    size_t n=std::min<size_t>(remaining,o->per_call);
    size_t bytes=n*o->record_size;
    if(bytes>capacity)return 122; // do not advance on short buffer
    memory_.write(buffer,o->records.data()+o->record_cursor*o->record_size,bytes);
    o->record_cursor+=n;count=uint32_t(n);return 0;
}
uint32_t KernelObjects::create_listener(uint64_t mask,uint32_t version){
    if(version>10)return 0;
    auto o=std::make_shared<Object>(Kind::listener);o->notify_mask=mask;o->notify_version=version;
    return handle(o);
}
bool KernelObjects::notify_next(uint32_t h,uint32_t match,uint32_t id_out,uint32_t param_out){
    if(param_out)memory_.check_write(param_out,4,4);
    if(!id_out){if(param_out)memory_.store<uint32_t>(param_out,0);return false;}
    memory_.check_write(id_out,4,4);
    auto o=lookup(h);uint32_t id=0,param=0;bool got=false;
    if(o&&o->kind==Kind::listener){
        auto it=match?std::find_if(o->notifications.begin(),o->notifications.end(),
            [&](auto n){return n.first==match;}):o->notifications.begin();
        if(it!=o->notifications.end()){id=it->first;param=it->second;o->notifications.erase(it);got=true;}
    }
    memory_.store<uint32_t>(id_out,id);if(param_out)memory_.store<uint32_t>(param_out,param);
    return got;
}
bool KernelObjects::post_notification(uint32_t id,uint32_t param){
    if(!id)return false;
    auto mask=uint64_t(1)<<((id>>25)&63);auto version=(id>>16)&511;
    std::set<Object*> listeners;
    for(auto& h:handles_){
        auto& o=*h.second;
        if(o.kind==Kind::listener&&(o.notify_mask&mask)&&version<=o.notify_version)listeners.insert(&o);
    }
    for(auto o:listeners)if(o->notifications.size()>=128)return false;
    for(auto o:listeners)o->notifications.emplace_back(id,param);
    return true;
}
std::function<void(bool)> KernelObjects::completion_event(uint32_t h){
    if(!h)return [](bool){};
    auto o=lookup(h);if(!o||o->kind!=Kind::event)return {};
    return [this,o](bool value){signal(*o,value?1:0);};
}
uint32_t KernelObjects::handle(Ptr object){
    if(!object||handles_.size()>=4096||next_handle_>=0xfffffffc)return 0;
    auto h=next_handle_;next_handle_+=4;handles_.emplace(h,std::move(object));return h;
}
KernelObjects::Ptr KernelObjects::lookup(uint32_t h)const {
    if(h==0xfffffffe){
        auto it=threads_.find(scheduler_?scheduler_->current():bootstrap_thread_);
        return it==threads_.end()?nullptr:it->second;
    }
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
    if(type!=0&&type!=1&&type!=5&&type!=8&&type!=9)return {};
    auto o=std::make_shared<Object>(type==5?Kind::semaphore:type>=8?Kind::timer:Kind::event);
    o->guest=p;o->limit=type==5?memory_.load<uint32_t>(p+16):1;
    return o;
}
uint32_t KernelObjects::state(const Object& o)const{
    if(o.kind==Kind::file)return 1;
    if(o.kind==Kind::listener)return !o.notifications.empty();
    return memory_.load<uint32_t>(o.guest+4);
}
void KernelObjects::signal(Object& o,uint32_t s){
    if(o.kind!=Kind::event&&o.kind!=Kind::semaphore&&o.kind!=Kind::timer)throw std::logic_error("invalid dispatcher object");
    memory_.store<uint32_t>(o.guest+4,s);
}
std::string KernelObjects::object_name(uint32_t attrs,bool path) const {
    if(!attrs)return {};
    memory_.check_read(attrs,12,4);
    const auto root=memory_.load<uint32_t>(attrs);
    auto desc=memory_.load<uint32_t>(attrs+4);
    if(!desc)return {};
    auto name=ansi_name(desc);
    if(root&&root!=0xfffffffd){
        // Xbox permits an object-attributes root to be an open directory.
        // Only registered catalog paths are reachable; no absolute path,
        // drive change or traversal is allowed through this handle.
        auto dir=lookup(root);
        if(!path||!dir||dir->kind!=Kind::file||!dir->directory||!directories_.count(dir->path)||
           name.empty()||name.front()=='/'||name.front()=='\\'||name.find(':')!=std::string::npos)
            throw std::invalid_argument("invalid relative directory root");
        auto rel=normalize(std::move(name),true);
        if(rel.back()=='/')rel.pop_back();
        return dir->path+"/"+rel;
    }
    return path?resolve_path(std::move(name)):normalize(name,false);
}
std::string KernelObjects::ansi_name(uint32_t desc)const{
    if(!desc)return {};
    memory_.check_read(desc,8,4);
    auto len=memory_.load<uint16_t>(desc),max=memory_.load<uint16_t>(desc+2);
    auto ptr=memory_.load<uint32_t>(desc+4);
    if(len>max||len>1024||(!ptr&&len))throw std::invalid_argument("invalid ANSI descriptor");
    if(!len)return {};
    return memory_.read_string(ptr,len);
}
uint32_t KernelObjects::wait(const std::vector<Ptr>& objects,bool any,uint32_t time,uint32_t alertable){
    if(objects.empty()||objects.size()>64)return invalid;
    if(alertable&&(!scheduler_||!apc_pending_))return unsupported;
    const uint32_t waiter=scheduler_?scheduler_->current():0;
    std::set<const Object*> unique;std::set<uint32_t> addresses;
    for(auto& o:objects){
        if(!o||o->kind==Kind::enumerator)return invalid_handle;
        if(!unique.insert(o.get()).second||(o->guest&&!addresses.insert(o->guest).second))return invalid;
    }
    auto consume=[&](Object& o){
        if(o.kind==Kind::semaphore)signal(o,state(o)-1);
        else if((o.kind==Kind::event&&memory_.load<uint8_t>(o.guest)==1)||
                (o.kind==Kind::timer&&memory_.load<uint8_t>(o.guest)==9))signal(o,0);
    };
    auto ready=[&]()->std::optional<uint32_t>{
        if(alertable&&apc_pending_(waiter))return 0xc0;
        if(any){
            for(size_t i=0;i<objects.size();++i)if(state(*objects[i])){consume(*objects[i]);return uint32_t(i);}
        }else if(std::all_of(objects.begin(),objects.end(),[&](const Ptr& o){return state(*o)!=0;})){
            for(auto& o:objects)consume(*o);
            return success;
        }
        return {};
    };
    if(auto r=ready())return *r;
    GuestScheduler::Deadline deadline;
    if(time)deadline=GuestScheduler::after_ticks(delay_ticks(memory_.load<uint64_t>(time)));
    if(scheduler_)return scheduler_->wait(ready,deadline);
    if(!time)return unsupported;
    auto ticks=delay_ticks(memory_.load<uint64_t>(time));
    if(ticks>600000000ull)return unsupported;
    sleep_ticks(ticks);return timeout;
}
uint32_t KernelObjects::iosb(uint32_t a,uint32_t s,uint32_t bytes){
    if(a){memory_.check_write(a,8,4);memory_.store<uint32_t>(a,s);memory_.store<uint32_t>(a+4,bytes);}
    return s;
}
uint32_t KernelObjects::open(const KernelArgs& a,bool create){
    if(!a[0]||!a[2])return iosb(a[3],invalid,0);
    memory_.check_write(a[0],4,4);if(a[3])memory_.check_write(a[3],8,4);
    memory_.store<uint32_t>(a[0],UINT32_MAX);
    uint32_t disposition=create?a[7]:1,options=create?a[8]:a[4];
    std::string path;
    try{path=object_name(a[2],true);}catch(const std::invalid_argument&){return iosb(a[3],invalid,0);}
    auto slash=path.find('/');
    auto root=save_roots_.find(path.substr(0,slash));
    if(root!=save_roots_.end()){
        if(slash==std::string::npos||(options&(1u|0x1000u))||(a[1]&0x10010004u))return iosb(a[3],denied,0);
        bool read=(a[1]&0x80000001u)!=0,write=(a[1]&0x40000002u)!=0;
        // Reserve handle capacity before opening a create/overwrite request.
        if(handles_.size()>=4096||next_handle_>=0xfffffffc)return iosb(a[3],no_memory,0);
        uint32_t status=0,information=0;
        auto obj=std::make_shared<Object>(Kind::file);obj->path=path;
        obj->save=SaveFile::open(root->second,path.substr(slash+1),disposition,read,write,status,information);
        if(!obj->save)return iosb(a[3],status,0);
        auto h=handle(obj);if(!h)return iosb(a[3],no_memory,0);
        memory_.store<uint32_t>(a[0],h);return iosb(a[3],success,information);
    }
    // All original-media paths remain read-only.
    if((a[1]&0x500d0116u)||(disposition!=1&&disposition!=3)||(options&0x1000u))
        return iosb(a[3],denied,0);
    auto f=files_.find(path);bool directory=directories_.count(path)!=0;
    if(f==files_.end()&&!directory)return iosb(a[3],not_found,0);
    if((directory&&(options&0x40u))||(!directory&&(options&1u)))return iosb(a[3],directory?0xc00000ba:0xc0000103,0);
    auto obj=std::make_shared<Object>(Kind::file);obj->directory=directory;obj->path=path;
    if(!directory){
        try{obj->file=std::make_unique<ReadOnlyDisc>(f->second);}catch(const std::exception&){return iosb(a[3],io_error,0);}
    }
    auto h=handle(obj);if(!h)return iosb(a[3],no_memory,0);
    memory_.store<uint32_t>(a[0],h);
    obj->movie=obj->file&&path.size()>=4&&path.compare(path.size()-4,4,".sfd")==0;
    if(obj->movie){
        obj->file->enable_read_ahead();
        if(movie_observer_)try{movie_observer_(path,h,obj->file->size());}catch(...){}
    }
    return iosb(a[3],success,1); // FILE_OPENED
}
uint32_t KernelObjects::read_file(const KernelArgs& a,bool scatter,bool write){
    if(a[4])memory_.check_write(a[4],8,4);
    auto f=lookup(a[0]);auto ev=a[1]?lookup(a[1]):nullptr;
    if(!f||f->kind!=Kind::file||(a[1]&&(!ev||ev->kind!=Kind::event)))return iosb(a[4],invalid_handle,0);
    if(f->directory)return iosb(a[4],0xc00000ba,0);
    if((write&&(!f->save||!f->save->writable()))||(!write&&f->save&&!f->save->readable()))
        return iosb(a[4],denied,0);
    uint32_t routine=a[2]&~1u;
    if(routine&&(!apc_valid_||!apc_valid_(routine)))return iosb(a[4],unsupported,0);
    auto complete=[&](uint32_t status,uint32_t done){
        if(f->movie&&!write){
            ++f->movie_reads;f->movie_bytes+=done;
            if(movie_io_observer_&&(f->movie_reads<=4||f->movie_reads%128==0||status!=success))
                try{movie_io_observer_(a[0],f->movie_reads,f->movie_bytes,f->position,f->file->read_stats(),false);}catch(...){}
        }
        iosb(a[4],status,done);
        if(ev)signal(*ev,1);
        if(routine&&!apc_queue_(routine,a[3],a[4],0))return uint32_t(unsupported);
        return status;
    };
    if(!a[6])return complete(success,0);
    uint64_t offset=a[7]?memory_.load<uint64_t>(a[7]):UINT64_MAX;
    if(offset==UINT64_MAX)offset=f->position;
    // Some callers specify FILE_USE_FILE_POINTER_POSITION (-2).
    if(offset==UINT64_MAX-1)offset=f->position;
    uint32_t n=a[6];
    if(write){
        if(offset>SaveFile::max_bytes||n>SaveFile::max_bytes-offset)return iosb(a[4],0xc000007f,0);
    }else{
        auto size=f->file_size();
        if(offset>=size)return complete(eof,0);
        n=uint32_t(std::min<uint64_t>(n,size-offset));
    }
    // Build an explicit scatter list, or one logical contiguous range.
    // Snapshot the segment array before touching any destination bytes.
    std::vector<std::pair<uint32_t,uint32_t>> ranges;
    if(scatter){
        uint64_t count=(uint64_t(n)+4095)/4096;
        if(count>16384||uint64_t(a[5])+count*4>GuestMemory::address_limit)return iosb(a[4],invalid,0);
        for(uint32_t i=0,remaining=n;i<count;++i){
            auto p=memory_.load<uint32_t>(a[5]+i*4);
            auto bytes=std::min<uint32_t>(4096,remaining);
            if(!p||(p&4095))return iosb(a[4],invalid,0);
            ranges.emplace_back(p,bytes);remaining-=bytes;
        }
    }else ranges.emplace_back(a[5],n);
    for(auto span:ranges){
        if(uint64_t(span.first)+span.second>GuestMemory::address_limit)return iosb(a[4],invalid,0);
        for(uint64_t p=span.first;p<uint64_t(span.first)+span.second;){
            if(write)memory_.check_read(uint32_t(p),1);else memory_.check_write(uint32_t(p),1);
            p=std::min<uint64_t>((p&~4095ull)+4096,uint64_t(span.first)+span.second);
        }
    }
    std::array<uint8_t,16384> buffer{};
    uint32_t done=0;
    try{
        for(auto span:ranges){
            for(uint32_t at=0;at<span.second;){
                auto count=std::min<uint32_t>(span.second-at,buffer.size());
                if(write){
                    memory_.read(span.first+at,buffer.data(),count);
                    count=uint32_t(f->save->write(offset+done,buffer.data(),count));
                }else{
                    if(f->save){
                        count=uint32_t(f->save->read(offset+done,buffer.data(),count));
                        if(!count){f->position=offset+done;return complete(done?success:eof,done);}
                    }else f->file->read(offset+done,buffer.data(),count);
                    memory_.write(span.first+at,buffer.data(),count);
                }
                at+=count;done+=count;
            }
        }
    }catch(const std::exception&){f->position=offset+done;return complete(io_error,done);}
    f->position=offset+done;
    return complete(success,done);
}
void KernelObjects::network_info(uint32_t a,uint64_t size){
    std::array<uint8_t,56> zero{};memory_.write(a,zero.data(),zero.size());
    // Size from the actual backing file; timestamps unavailable via portable
    // read-only stream ABI, zero explicitly represents unspecified values.
    memory_.store<uint64_t>(a+32,(size+4095)&~4095ull);
    memory_.store<uint64_t>(a+40,size);memory_.store<uint32_t>(a+48,1);
}
uint32_t KernelObjects::file_info(const KernelArgs& a,bool set){
    if(a[1])memory_.check_write(a[1],8,4);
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
        auto size=f->file_size();memory_.store<uint64_t>(a[2],(size+4095)&~4095ull);
        memory_.store<uint64_t>(a[2]+8,size);memory_.store<uint32_t>(a[2]+16,1);memory_.store<uint8_t>(a[2]+21,f->directory?1:0);
        return iosb(a[1],success,24);
    }
    if(a[4]==34){if(a[3]<56)return iosb(a[1],0xc0000004,0);network_info(a[2],f->file_size());if(f->save)memory_.store<uint32_t>(a[2]+48,0x80);if(f->directory)memory_.store<uint32_t>(a[2]+48,0x11);return iosb(a[1],success,56);}
    if(a[4]==17){if(a[3]<4)return iosb(a[1],0xc0000004,0);memory_.store<uint32_t>(a[2],0);return iosb(a[1],success,4);}
    return iosb(a[1],0xc0000003,0);
}
// ASCII wildcard matcher with bounded backtracking to the last '*'.
static bool wildcard(const std::string& pattern,const std::string& name){
    size_t i=0,j=0,star=std::string::npos,match=0;
    while(j<name.size()){
        if(i<pattern.size()&&(pattern[i]=='?'||pattern[i]==name[j])){++i;++j;}
        else if(i<pattern.size()&&pattern[i]=='*'){star=i++;match=j;}
        else if(star!=std::string::npos){i=star+1;j=++match;}
        else return false;
    }
    while(i<pattern.size()&&pattern[i]=='*')++i;
    return i==pattern.size();
}
uint32_t KernelObjects::directory_info(const KernelArgs& a){
    auto obj=lookup(a[0]);auto event=a[1]?lookup(a[1]):nullptr;
    if(!obj||obj->kind!=Kind::file||(a[1]&&(!event||event->kind!=Kind::event)))return iosb(a[4],invalid_handle,0);
    if(!obj->directory)return iosb(a[4],0xc0000103,0);
    if(a[2]&~1u)return iosb(a[4],unsupported,0);
    if(a[4])memory_.check_write(a[4],8,4);
    if(a[6]<64)return iosb(a[4],0xc0000004,0);
    if(a[7]){
        try{
            auto p=normalize(ansi_name(a[7]),false);
            if(p.find_first_of("/\\:")!=std::string::npos)return iosb(a[4],invalid,0);
            obj->pattern=p.empty()?"*":p;obj->dir_cursor=0;
        }catch(const std::invalid_argument&){return iosb(a[4],invalid,0);}
    }else if(a[8])obj->dir_cursor=0;
    const auto& list=directories_.at(obj->path);
    size_t i=obj->dir_cursor;
    for(;i<list.size();++i)if(wildcard(obj->pattern,normalize(list[i].name,false)))break;
    if(i==list.size()){if(event)signal(*event,1);return iosb(a[4],a[7]?0xc000000f:0x80000006,0);}
    const auto& e=list[i];auto bytes=uint32_t(64+e.name.size());
    if(a[6]<bytes)return iosb(a[4],0x80000005,0);
    std::array<uint8_t,64> zero{};memory_.write(a[5],zero.data(),zero.size());
    memory_.store<uint32_t>(a[5]+4,uint32_t(i+1));
    memory_.store<uint64_t>(a[5]+40,e.bytes);memory_.store<uint64_t>(a[5]+48,(e.bytes+4095)&~4095ull);
    memory_.store<uint32_t>(a[5]+56,e.directory?0x11:1);
    memory_.store<uint32_t>(a[5]+60,uint32_t(e.name.size()));
    memory_.write(a[5]+64,e.name.data(),e.name.size());obj->dir_cursor=i+1;
    auto status=iosb(a[4],success,bytes);if(event)signal(*event,1);return status;
}
uint32_t KernelObjects::volume_info(const KernelArgs& a){
    auto obj=lookup(a[0]);
    if(!obj||obj->kind!=Kind::file)return iosb(a[1],invalid_handle,0);
    if(a[1])memory_.check_write(a[1],8,4);
    unsigned bytes=0;const std::string fs=obj->save?"VITA-SAVE":"VITA-RO";
    switch(a[4]){case 1:bytes=17;break;case 3:bytes=24;break;case 4:bytes=8;break;case 5:bytes=12+fs.size();break;default:return iosb(a[1],0xc0000003,0);}
    if(a[3]<bytes)return iosb(a[1],0xc0000004,0);
    std::array<uint8_t,24> zero{};memory_.write(a[2],zero.data(),bytes);
    if(a[4]==3){
        if(obj->save)return iosb(a[1],unsupported,0);
        auto volume=obj->path.substr(0,obj->path.find('/'));
        memory_.store<uint64_t>(a[2],volumes_.at(volume)/4096);
        memory_.store<uint32_t>(a[2]+16,8);memory_.store<uint32_t>(a[2]+20,512);
    }else if(a[4]==4){
        memory_.store<uint32_t>(a[2],0x22);memory_.store<uint32_t>(a[2]+4,obj->save?0:2); // read-only device
    }else if(a[4]==5){
        memory_.store<uint32_t>(a[2],obj->save?2:0x80002);memory_.store<uint32_t>(a[2]+4,255);
        memory_.store<uint32_t>(a[2]+8,uint32_t(fs.size()));memory_.write(a[2]+12,fs.data(),fs.size());
    }
    return iosb(a[1],success,bytes);
}
bool KernelObjects::invoke(uint16_t id,const KernelArgs& a,Result& r){
    r={};
    switch(id){
        case 0xd1:case 0xd5:{
            if(!a[0]||(id==0xd1&&(a[2]>1||a[3]>1))||(id==0xd5&&(!a[3]||a[2]>a[3]||a[3]>INT32_MAX))){r.value=invalid;break;}
            memory_.check_write(a[0],4,4);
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
        case 0xcf:{
            auto obj=lookup(a[0]);
            if(obj&&obj->movie&&movie_io_observer_)try{
                movie_io_observer_(a[0],obj->movie_reads,obj->movie_bytes,obj->position,obj->file->read_stats(),true);
            }catch(...){}
            r.value=handles_.erase(a[0])?success:invalid_handle;break;
        }
        case 0xda:{
            if(a[2]>1){r.value=invalid;break;}
            if(a[1])memory_.check_write(a[1],4,4);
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
            if(a[2])memory_.check_write(a[2],4,4);
            auto& ref=references_[o->guest];
            if(ref.second==UINT32_MAX){r.value=no_memory;break;}
            ref.first=o;++ref.second;
            if(a[2])memory_.store<uint32_t>(a[2],o->guest);
            break;}
        case 0x10f:{
            // Only managed guest object pointers can retain ownership.
            // Never create an object from an arbitrary guest structure.
            auto i=guest_objects_.find(a[0]);auto o=i==guest_objects_.end()?Ptr{}:i->second.lock();
            if(!o)throw std::runtime_error("invalid managed object reference");
            auto& ref=references_[a[0]];
            if(ref.second==UINT32_MAX)throw std::runtime_error("object reference overflow");
            ref.first=o;++ref.second;r.writes_r3=false;break;}
        case 0x105:{
            auto i=references_.find(a[0]);if(i==references_.end())throw std::runtime_error("unbalanced object dereference");
            if(!--i->second.second)references_.erase(i);
            break;}
        case 0xce:case 0xf6:case 0xf3:{
            auto o=lookup(a[0]);bool sem=id==0xf3;
            if(!o||o->kind!=(sem?Kind::semaphore:Kind::event)){r.value=invalid_handle;break;}
            auto out=sem?a[2]:id==0xf6?a[1]:0;
            if(out)memory_.check_write(out,4,4);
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
            if(!a[2]||(a[1]&&(!scheduler_||!apc_pending_))){r.value=unsupported;break;}
            auto ticks=delay_ticks(memory_.load<uint64_t>(a[2]));
            if(scheduler_){
                const auto waiter=scheduler_->current();
                if(!ticks&&!a[1]){scheduler_->yield();break;}
                r.value=scheduler_->wait([&]()->std::optional<uint32_t>{
                    if(a[1]&&apc_pending_(waiter))return 0xc0;
                    return {};
                },GuestScheduler::after_ticks(ticks),success);break;
            }
            if(ticks>600000000ull){r.value=unsupported;break;}sleep_ticks(ticks);break;}
        case 0xd2:case 0xdf:r.value=open(a,id==0xd2);break;
        case 0xf0:case 0xf1:case 0xff:case 0x100:r.value=read_file(a,id==0xf1||id==0x100,id==0xff||id==0x100);break;
        case 0xe4:r.value=directory_info(a);break;
        case 0xef:r.value=volume_info(a);break;
        case 0xe7:{
            if(!a[0]||!a[1]){r.value=invalid;break;}
            std::string path;
            try{path=object_name(a[0],true);}catch(const std::invalid_argument&){r.value=invalid;break;}
            auto f=files_.find(path);if(f==files_.end()){
                if(directories_.count(path)){network_info(a[1],0);memory_.store<uint32_t>(a[1]+48,0x11);break;}
                auto slash=path.find('/');auto root=save_roots_.find(path.substr(0,slash));
                if(root!=save_roots_.end()&&slash!=std::string::npos){
                    uint32_t status=0,info=0;
                    auto save=SaveFile::open(root->second,path.substr(slash+1),1,true,false,status,info);
                    if(save){network_info(a[1],save->size());memory_.store<uint32_t>(a[1]+48,0x80);}
                    r.value=status;break;
                }
                r.value=not_found;break;}
            uint64_t size;
            try{ReadOnlyDisc file(f->second);size=file.size();}catch(const std::exception&){r.value=io_error;break;}
            network_info(a[1],size);break;}
        case 0xe8:case 0xf7:r.value=file_info(a,id==0xf7);break;
        case 0xdb:{auto o=lookup(a[0]);r.value=iosb(a[1],!o||o->kind!=Kind::file?invalid_handle:o->save&&!o->save->flush()?io_error:success,0);break;}
        default:return false;
    }
    return true;
}
}
