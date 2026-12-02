#pragma once
#include "kernel_objects.hpp"
#include "platform_abi.hpp"

namespace vita_recomp {
// Asset-independent local saved-game storage. No marketplace licenses/STFS
// or guest-selected host paths. Persistent headers are separate from files.
class KernelContent {
public:
    static constexpr uint32_t record_size=0x134,device_id=1;
    struct Outcome {uint32_t status=0,length=0;};
    KernelContent(GuestMemory& m,KernelObjects& o,PlatformAbi& p):memory_(m),objects_(o),platform_(p){}
    void mount(const std::string& root);
    static bool supports(uint16_t id) noexcept;
    Outcome select_device(uint32_t user,uint32_t type,uint32_t flags,uint64_t bytes,uint32_t out);
    static uint32_t overlapped(uint16_t id,const KernelArgs&);
    Outcome invoke(uint16_t id,const KernelArgs&,uint64_t content_size);
private:
    using Record=std::array<uint8_t,record_size>;
    struct Package {Record record{};std::string key;};
    GuestMemory& memory_;KernelObjects& objects_;PlatformAbi& platform_;
    std::string root_;
    std::map<std::string,std::string> active_;
    bool profile(uint32_t user,uint64_t& xuid)const;
    bool read_package(uint32_t ptr,uint64_t xuid,Package&)const;
    bool decode_package(Record,uint64_t xuid,Package&)const;
    bool load_package(const std::string& key,uint64_t xuid,Package&)const;
    bool list_packages(uint64_t xuid,std::vector<Package>&)const;
    Outcome create(const KernelArgs&,uint64_t content_size);
    Outcome close(const KernelArgs&);
    Outcome creator(const KernelArgs&);
    Outcome create_enum(const KernelArgs&);
    bool capacity(uint64_t& total,uint64_t& free)const;
    std::string read_root(uint32_t ptr)const;
};
}
