#pragma once
#include "disc_io.hpp"
#include "save_file.hpp"
#include "guest_memory.hpp"
#include "guest_scheduler.hpp"
#include <array>
#include <map>
#include <memory>
#include <vector>
#include <deque>

namespace vita_recomp {
using KernelArgs=std::array<uint32_t,11>;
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
    void movie_observer(std::function<void(const std::string&,uint32_t,uint64_t)> cb){movie_observer_=std::move(cb);}
    using MovieIoObserver=std::function<void(uint32_t,uint64_t,uint64_t,uint64_t,ReadOnlyDisc::ReadStats,bool)>;
    void movie_io_observer(MovieIoObserver cb){movie_io_observer_=std::move(cb);}
    void mount_save(const std::string& prefix,const std::string& root);
    bool unmount_save(const std::string& prefix,const std::string& root);
    bool mount_available(const std::string& prefix)const;
    uint32_t create_symbolic_link(uint32_t name,uint32_t target);
    uint32_t delete_symbolic_link(uint32_t name);
    bool is_title_object(uint32_t value)const;
    // Special XAM handles share NtClose/duplicate/wait lifetime rules.
    uint32_t create_enumerator(size_t record_size,uint32_t per_call,std::vector<uint8_t> records);
    uint32_t enumerate(uint32_t handle,uint32_t buffer,uint32_t capacity,uint32_t& count);
    uint32_t create_listener(uint64_t mask,uint32_t max_version);
    bool notify_next(uint32_t handle,uint32_t match,uint32_t id_out,uint32_t param_out);
    bool post_notification(uint32_t id,uint32_t param);
    // Retain the actual event object for a pending completion, even when
    // the original handle is closed. Null handle is a valid no-op.
    std::function<void(bool)> completion_event(uint32_t handle);
    struct Result {uint32_t value=0;bool writes_r3=true;};
    bool invoke(uint16_t ordinal,const KernelArgs& a,Result& r);
private:
    std::function<void(const std::string&,uint32_t,uint64_t)> movie_observer_;
    MovieIoObserver movie_io_observer_;
    enum class Kind {event,semaphore,thread,file,timer,enumerator,listener};
    struct Object {
        Kind kind;
        uint32_t guest=0,limit=0;
        uint64_t position=0;
        std::string path,pattern="*";
        size_t dir_cursor=0;
        bool directory=false,movie=false;
        uint64_t movie_reads=0,movie_bytes=0;
        size_t record_size=0,record_cursor=0;
        uint32_t per_call=0,notify_version=0;
        uint64_t notify_mask=0;
        std::vector<uint8_t> records;
        std::deque<std::pair<uint32_t,uint32_t>> notifications;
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
    std::map<std::string,std::string> save_roots_,links_;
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
    std::string resolve_path(std::string)const;
    void network_info(uint32_t address,uint64_t size);
    uint32_t file_info(const KernelArgs&,bool set);
    uint32_t iosb(uint32_t address,uint32_t status,uint32_t bytes);
};
}
