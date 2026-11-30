#include "vita_recomp/image_loader.hpp"
#include <array>
#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace vita_recomp {
namespace {
uint16_t u16(const uint8_t* p){return uint16_t(p[0])|uint16_t(p[1])<<8;}
uint32_t u32(const uint8_t* p){return uint32_t(u16(p))|uint32_t(u16(p+2))<<16;}
constexpr uint32_t page=GuestMemory::page_size;
void require(bool yes,const char* msg){if(!yes)throw std::runtime_error(msg);}
struct Section{uint32_t rva,size,flags;};
}
LoadedImage load_mapped_pe(const ReadOnlyDisc& input,GuestMemory& guest) {
    std::array<uint8_t,64> dos{};
    input.read(0,dos.data(),dos.size());
    require(dos[0]=='M'&&dos[1]=='Z',"BAD DOS HEADER");
    const uint32_t pe=u32(dos.data()+60);
    std::array<uint8_t,248> nt{};
    input.read(pe,nt.data(),nt.size());
    require(!std::memcmp(nt.data(),"PE\0\0",4)&&u16(nt.data()+4)==0x1f2&&
            (u16(nt.data()+22)&0x100)&&u16(nt.data()+20)==224&&u16(nt.data()+24)==0x10b&&
            u16(nt.data()+24+68)==14,"NOT XBOX POWERPC PE32");
    const uint8_t* h=nt.data()+24;
    const auto base=u32(h+28), bytes=u32(h+56), entry=u32(h+16), headers=u32(h+60);
    unsigned sections=u16(nt.data()+6);
    const uint64_t tables_end=uint64_t(pe)+nt.size()+40ull*sections;
    require(sections&&sections<=96&&headers>=tables_end&&headers<=bytes&&headers<=input.size()&&
            base&&base%page==0&&bytes&&bytes%page==0&&uint64_t(base)+bytes<=GuestMemory::address_limit&&
            input.size()<=bytes&&entry<bytes,"INVALID PE IMAGE EXTENT");
    std::vector<Section> spans;
    bool executable=false;
    for(unsigned i=0;i<sections;++i) {
        std::array<uint8_t,40> raw{};
        input.read(uint64_t(pe)+nt.size()+40ull*i,raw.data(),40);
        uint32_t rva=u32(raw.data()+12),length=u32(raw.data()+8),flags=u32(raw.data()+36);
        if(!length)continue;
        require(rva>=headers&&rva%page==0&&rva<bytes&&length<=bytes-rva,"INVALID PE SECTION");
        // Section pages cannot overlap. This permits safe read-only mappings.
        uint64_t rounded=(uint64_t(length)+page-1)&~uint64_t(page-1);
        require(rounded<=bytes-rva,"PE SECTION PAGE OUT OF RANGE");
        for(auto s:spans)require(uint64_t(rva)+rounded<=s.rva||uint64_t(s.rva)+s.size<=rva,"OVERLAPPING PE SECTIONS");
        if(entry>=rva&&entry-rva<length&&(flags&0x20000000u))executable=true;
        spans.push_back({rva,uint32_t(rounded),flags});
    }
    require(executable,"ENTRY POINT NOT IN EXECUTABLE SECTION");
    require(guest.commit(base,bytes),"IMAGE DOES NOT FIT GUEST MEMORY BUDGET");
    try {
        // Copy straight to the contiguous guest backing, not another full
        // native image buffer. Unprovided bytes are initially zero.
        input.read(0,guest.raw_write(base,size_t(input.size())),size_t(input.size()));
        require(guest.protect(base,bytes,false),"CANNOT PROTECT IMAGE");
        for(auto s:spans)if(s.flags&0x80000000u)
            require(guest.protect(base+s.rva,s.size,true),"CANNOT PROTECT IMAGE SECTION");
    } catch(...){guest.unmap(base,bytes);throw;}
    return {base,bytes,base+entry};
}
GuestStack allocate_guest_stack(GuestMemory& guest,uint32_t base,uint32_t bytes) {
    require(bytes>=page&&uint64_t(base)+bytes<=UINT32_MAX&&guest.commit(base,bytes),"CANNOT ALLOCATE GUEST STACK");
    const uint32_t sp=base+bytes-64;
    // Initial link/backchain area starts zeroed, with 16-byte alignment.
    return {base,bytes,sp};
}
}
