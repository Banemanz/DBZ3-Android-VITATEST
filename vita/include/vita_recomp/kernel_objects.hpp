#pragma once
#include "disc_io.hpp"
#include "guest_memory.hpp"
#include <array>
#include <map>
#include <memory>
#include <vector>

namespace vita_recomp {
using KernelArgs=std::array<uint32_t,9>;
// Single guest executor. Signal/consume operations are atomic with respect
// to this executor; real guest worker scheduling is still a separate task.
class KernelObjects {
public:
    explicit KernelObjects(GuestMemory& memory):memory_(memory){}
    void set_bootstrap_thread(uint32_t address);
    void object_types(uint32_t thread,uint32_t event,uint32_t semaphore){thread_type_=thread;event_type_=event;semaphore_type_=semaphore;}
    // Register only explicit relative paths. Guest input never becomes a
    // host path, and changing a guest symbolic link cannot escape this mount.
    void mount_read_only(const std::string& prefix,const std::string& root,
                         const std::vector<std::string>& relative_paths);
    struct Result {uint32_t value=0;bool writes_r3=true;};
    bool invoke(uint16_t ordinal,const KernelArgs& a,Result& r);
private:
    enum class Kind {event,semaphore,thread,file};
    struct Object {
        Kind kind;
        uint32_t guest=0,limit=0;
        uint64_t position=0;
        std::unique_ptr<ReadOnlyDisc> file;
        GuestMemory* owned_memory=nullptr;
        explicit Object(Kind k):kind(k){}
        ~Object(){if(owned_memory)owned_memory->unmap(guest,GuestMemory::page_size);}
    };
    using Ptr=std::shared_ptr<Object>;
    GuestMemory& memory_;
    std::map<uint32_t,Ptr> handles_;
    std::map<std::string,std::weak_ptr<Object>> names_;
    std::map<uint32_t,std::weak_ptr<Object>> guest_objects_;
    std::map<std::string,std::string> files_;
    std::map<uint32_t,std::pair<Ptr,uint32_t>> references_;
    uint32_t thread_type_=0,event_type_=0,semaphore_type_=0;
    Ptr thread_;
    uint32_t next_handle_=0xf8000100,next_object_=0x6e000000;
    uint32_t handle(Ptr);
    Ptr lookup(uint32_t)const;
    Ptr native(uint32_t);
    Ptr make_dispatcher(Kind,uint32_t,uint32_t);
    void init_dispatcher(uint32_t address,uint8_t type,uint32_t state,uint32_t limit=0);
    uint32_t state(const Object&) const;
    void signal(Object&,uint32_t);
    std::string object_name(uint32_t attrs,bool path=false) const;
    uint32_t wait(const std::vector<Ptr>&,bool any,uint32_t timeout,uint32_t alertable);
    uint32_t open(const KernelArgs&,bool create);
    uint32_t read_file(const KernelArgs&);
    void network_info(uint32_t address,uint64_t size);
    uint32_t file_info(const KernelArgs&,bool set);
    uint32_t iosb(uint32_t address,uint32_t status,uint32_t bytes);
};
}
