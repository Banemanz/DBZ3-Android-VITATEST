#pragma once
#include "disc_io.hpp"
#include "save_file.hpp"
#include "guest_memory.hpp"
#include "guest_scheduler.hpp"
#include <array>
#include <map>
#include <memory>
#include <vector>

namespace vita_recomp {
using KernelArgs=std::array<uint32_t,9>;
// Serialized guest execution token; waits cooperate with native guest workers.
class KernelObjects {
public:
    explicit KernelObjects(GuestMemory& memory):memory_(memory){}
    void set_bootstrap_thread(uint32_t address);
    void scheduler(GuestScheduler& scheduler){scheduler_=&scheduler;}
    void apc_provider(std::function<bool(uint32_t)> pending,std::function<bool(uint32_t)> valid,
                      std::function<bool(uint32_t,uint32_t,uint32_t,uint32_t)> queue){
        apc_pending_=std::move(pending);apc_valid_=std::move(valid);apc_queue_=std::move(queue);
    }
    uint32_t register_thread(uint32_t address);
    uint32_t thread_address(uint32_t handle)const;
    bool reap_thread(uint32_t address);
    void discard_thread(uint32_t address,uint32_t handle);
    void object_types(uint32_t thread,uint32_t event,uint32_t semaphore){thread_type_=thread;event_type_=event;semaphore_type_=semaphore;}
    // Register only explicit relative paths. Guest input never becomes a
    // host path, and changing a guest symbolic link cannot escape this mount.
    void mount_read_only(const std::string& prefix,const std::string& root,
                         const std::vector<std::string>& relative_paths);
    void mount_save(const std::string& prefix,const std::string& root);
    struct Result {uint32_t value=0;bool writes_r3=true;};
    bool invoke(uint16_t ordinal,const KernelArgs& a,Result& r);
private:
    enum class Kind {event,semaphore,thread,file,timer};
    struct Object {
        Kind kind;
        uint32_t guest=0,limit=0;
        uint64_t position=0;
        std::string path,pattern="*";
        size_t dir_cursor=0;
        bool directory=false;
        std::unique_ptr<ReadOnlyDisc> file;
        std::unique_ptr<SaveFile> save;
        uint64_t file_size()const{return directory?0:save?save->size():file->size();}
        GuestMemory* owned_memory=nullptr;
        explicit Object(Kind k):kind(k){}
        ~Object(){if(owned_memory)owned_memory->unmap(guest,GuestMemory::page_size);}
    };
    using Ptr=std::shared_ptr<Object>;
    GuestMemory& memory_;
    std::map<uint32_t,Ptr> handles_;
    std::map<std::string,std::weak_ptr<Object>> names_;
    std::map<uint32_t,std::weak_ptr<Object>> guest_objects_;
    struct Entry {std::string name;uint64_t bytes=0;bool directory=false;};
    std::map<std::string,std::string> files_;
    std::map<std::string,std::vector<Entry>> directories_;
    std::map<std::string,uint64_t> volumes_;
    std::map<std::string,std::string> save_roots_;
    std::map<uint32_t,std::pair<Ptr,uint32_t>> references_;
    uint32_t thread_type_=0,event_type_=0,semaphore_type_=0;
    std::map<uint32_t,Ptr> threads_;
    GuestScheduler* scheduler_=nullptr;
    std::function<bool(uint32_t)> apc_pending_,apc_valid_;
    std::function<bool(uint32_t,uint32_t,uint32_t,uint32_t)> apc_queue_;
    uint32_t bootstrap_thread_=0;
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
    uint32_t read_file(const KernelArgs&,bool scatter=false,bool write=false);
    uint32_t directory_info(const KernelArgs&);
    uint32_t volume_info(const KernelArgs&);
    std::string ansi_name(uint32_t)const;
    void network_info(uint32_t address,uint64_t size);
    uint32_t file_info(const KernelArgs&,bool set);
    uint32_t iosb(uint32_t address,uint32_t status,uint32_t bytes);
};
}
