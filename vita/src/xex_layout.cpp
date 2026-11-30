#include "vita_recomp/xex_layout.hpp"
#include <cstring>
#include <stdexcept>
#include <map>
#include <set>
namespace vita_recomp {
namespace {
uint32_t be(const uint8_t* p){return uint32_t(p[0])<<24|uint32_t(p[1])<<16|uint32_t(p[2])<<8|p[3];}
uint16_t be16(const uint8_t* p){return uint16_t(uint16_t(p[0])<<8|p[1]);}
void need(bool cond,const char* what){if(!cond)throw std::runtime_error(what);}
}
XexLayout read_xex_layout(const uint8_t* data,size_t n) {
    need(data&&n>=24&&!std::memcmp(data,"XEX2",4),"INVALID XEX HEADER");
    const auto limit=be(data+8),security=be(data+16),count=be(data+20);
    need(limit<=n&&limit>=24&&uint64_t(security)+0x184<=limit&&24ull+8ull*count<=limit,"TRUNCATED XEX HEADER");
    auto inside=[&](uint32_t at,uint64_t bytes){return uint64_t(at)+bytes<=limit;};
    XexLayout out;
    out.image.base=be(data+security+0x110);out.image.size=be(data+security+4);
    const uint32_t page_bytes=(be(data+security+0x10c)&0x10000000u)?4096:65536;
    const auto descriptors=be(data+security+0x180);
    need(descriptors>0&&uint64_t(security)+0x184+24ull*descriptors<=limit,"INVALID XEX PAGE TABLE");
    need(out.image.size&&out.image.base%page_bytes==0&&out.image.size%page_bytes==0&&
         uint64_t(out.image.base)+out.image.size<=GuestMemory::address_limit,"INVALID XEX IMAGE RANGE");
    uint64_t bytes=0;
    for(uint32_t i=0;i<descriptors;++i){
        const auto word=be(data+security+0x184+24*i);
        const uint32_t type=word&15,pages=word>>4;
        uint64_t extent=uint64_t(pages)*page_bytes;
        need(type>=1&&type<=3&&pages&&extent<=out.image.size-bytes,"INVALID XEX PAGE DESCRIPTOR");
        out.ranges.push_back({uint32_t(extent),uint8_t(type)});bytes+=extent;
    }
    need(bytes==out.image.size,"XEX PAGE TABLE IMAGE SIZE MISMATCH");
    for(uint32_t i=0;i<count;++i){
        auto key=be(data+24+8*i),value=be(data+28+8*i);
        if(key==0x10100)out.image.entry=value;
        else if(key==0x20200)out.stack_size=value;
        else if(key==0x20104){need(inside(value,16),"TRUNCATED XEX TLS");out.tls_slots=be(data+value);
            out.tls_raw_address=be(data+value+4);out.tls_data_size=be(data+value+8);out.tls_raw_size=be(data+value+12);
            need(out.tls_raw_size<=out.tls_data_size,"INVALID TLS DATA SIZE");}
        else if(key==0x103ff){
            need(inside(value,12),"TRUNCATED XEX IMPORT TABLE");
            const auto size=be(data+value),strings=be(data+value+4);
            need(size>=12&&inside(value,size)&&strings<=size-12,"INVALID IMPORT TABLE SIZE");
            const auto string_count=be(data+value+8);
            need(string_count<=strings&&!(strings&3),"INVALID IMPORT STRING TABLE");
            std::vector<std::string> names;
            uint32_t pos=0;
            for(uint32_t j=0;j<string_count;++j){
                need(pos<strings,"TRUNCATED IMPORT NAME");
                const auto* start=data+value+12+pos;
                const auto* end=static_cast<const uint8_t*>(std::memchr(start,0,strings-pos));
                need(end&&end>start,"INVALID IMPORT NAME");
                names.emplace_back(reinterpret_cast<const char*>(start),size_t(end-start));
                pos=(pos+uint32_t(end-start)+4)&~3u;
            }
            uint32_t off=12+strings;
            while(off<size){
                need(size-off>=40,"TRUNCATED IMPORT LIBRARY");
                const auto sz=be(data+value+off);
                const auto records=be16(data+value+off+38);
                need(sz>=40&&sz<=size-off&&uint64_t(records)*4<=sz-40,"INVALID IMPORT LIBRARY");
                need(out.import_records<=UINT32_MAX-records,"IMPORT COUNT OVERFLOW");
                const auto index=be16(data+value+off+36)&0xff;
                need(size_t(index)<names.size(),"INVALID IMPORT LIBRARY NAME INDEX");
                XexImportLibrary library{names[index],{},be(data+value+off+28)};
                for(uint32_t j=0;j<records;++j){
                    auto a=be(data+value+off+40+4*j);
                    need(!a||(!(a&3)&&a>=out.image.base&&uint64_t(a)+4<=uint64_t(out.image.base)+out.image.size),
                         "IMPORT RECORD OUTSIDE IMAGE");
                    library.records.push_back(a);
                }
                out.libraries.push_back(std::move(library));
                out.import_records+=records;off+=sz;
            }
        }
    }
    need(out.image.entry>=out.image.base&&uint64_t(out.image.entry)<uint64_t(out.image.base)+out.image.size&&
         !(out.image.entry&3),"INVALID XEX ENTRY POINT");
    uint64_t offset=out.image.entry-out.image.base;
    for(auto r:out.ranges){if(offset<r.size){need(r.type==1,"ENTRY NOT IN CODE PAGES");break;}offset-=r.size;}
    out.header_bytes.assign(data,data+limit);
    return out;
}
std::vector<XexImport> read_xex_imports(const XexLayout& layout,const GuestMemory& mem){
    std::vector<XexImport> result;
    std::set<uint32_t> addresses;
    std::set<std::string> libraries;
    for(const auto& lib:layout.libraries){
        need(libraries.insert(lib.name).second,"DUPLICATE IMPORT LIBRARY");
        std::map<uint16_t,XexImport> pairs;
        for(uint32_t address:lib.records){
            if(!address)continue;
            need(!(address&3)&&address>=layout.image.base&&
                 uint64_t(address)+4<=uint64_t(layout.image.base)+layout.image.size&&addresses.insert(address).second,
                 "INVALID OR DUPLICATE IMPORT RECORD");
            uint32_t value=mem.load<uint32_t>(address);
            uint16_t ordinal=uint16_t(value);
            auto& p=pairs.try_emplace(ordinal,XexImport{lib.name,ordinal,0,0}).first->second;
            uint32_t type=value>>24;
            if(type==0){need(!p.value_address,"DUPLICATE IMPORT VALUE");p.value_address=address;}
            else if(type==1){need(!p.thunk_address,"DUPLICATE IMPORT THUNK");p.thunk_address=address;}
            else need(false,"UNKNOWN IMPORT RECORD TYPE");
        }
        for(auto& kv:pairs){need(kv.second.value_address,"MISSING IMPORT VALUE RECORD");result.push_back(std::move(kv.second));}
    }
    return result;
}
void bind_xex_variables(const XexLayout& l,const std::vector<XexImport>& imports,
                        const std::vector<VariableImport>& variables,GuestMemory& mem,
                        std::vector<VariableImport>* diagnostic_guards){
    using Key=std::pair<std::string,uint16_t>;
    std::map<Key,uint32_t> exports;
    for(const auto& v:variables){
        need(v.guest_address&&!(v.guest_address&3)&&exports.emplace(Key{v.library,v.ordinal},v.guest_address).second,
             "INVALID VARIABLE EXPORT");
        mem.raw_read(v.guest_address,4,4);
    }
    // Validate every patch and target before making any modification.
    struct Patch{uint32_t addr,target;bool writable;};
    std::vector<Patch> patches;
    std::set<uint32_t> addresses;
    std::vector<VariableImport> guards;
    for(const auto& i:imports)if(!i.thunk_address){
        auto v=exports.find({i.library,i.ordinal});
        if(v==exports.end()){
            need(diagnostic_guards&&guards.size()<256,"UNRESOLVED VARIABLE IMPORT");
            uint32_t guard=0x6df00000u+uint32_t(guards.size())*GuestMemory::page_size;
            bool inaccessible=false;
            try{(void)mem.raw_read(guard,4,4);}
            catch(const Fault& fault){inaccessible=fault.code()==FaultCode::unmapped;}
            need(inaccessible,"VARIABLE GUARD NOT UNMAPPED");
            guards.push_back({i.library,i.ordinal,guard});
            v=exports.emplace(Key{i.library,i.ordinal},guard).first;
        }
        need(i.value_address>=l.image.base&&!(i.value_address&3)&&
             uint64_t(i.value_address)+4<=uint64_t(l.image.base)+l.image.size&&addresses.insert(i.value_address).second,
             "INVALID VARIABLE SLOT");
        need(mem.load<uint32_t>(i.value_address)>>24==0&&
             uint16_t(mem.load<uint32_t>(i.value_address))==i.ordinal,"VARIABLE SLOT NO LONGER ORIGINAL");
        uint64_t off=i.value_address-l.image.base;
        bool found=false;
        for(auto r:l.ranges){
            if(off<r.size){patches.push_back({i.value_address,v->second,r.type==2});found=true;break;}
            off-=r.size;
        }
        need(found,"VARIABLE SLOT OUTSIDE SECURITY PAGES");
    }
    for(const auto& p:patches){
        uint32_t page=p.addr&~uint32_t(GuestMemory::page_size-1);
        need(mem.protect(page,GuestMemory::page_size,true),"CANNOT WRITE IMPORT SLOT");
        mem.store<uint32_t>(p.addr,p.target);
        need(mem.protect(page,GuestMemory::page_size,p.writable),"CANNOT RESTORE IMPORT PROTECTION");
    }
    if(diagnostic_guards)*diagnostic_guards=std::move(guards);
}
LoadedImage map_xex_image(const XexLayout& layout,const uint8_t* image,size_t len,GuestMemory& mem) {
    const auto i=layout.image;
    need(image&&len==i.size&&len>=64&&image[0]=='M'&&image[1]=='Z',"DECODED XEX IMAGE SIZE OR HEADER MISMATCH");
    // Require the PE's Xbox architecture and image base before mapping.
    auto le16=[](const uint8_t* p){return uint16_t(p[0])|uint16_t(p[1])<<8;};
    auto le32=[&](const uint8_t* p){return uint32_t(le16(p))|uint32_t(le16(p+2))<<16;};
    uint32_t pe=le32(image+60);
    need(uint64_t(pe)+248<=len&&!std::memcmp(image+pe,"PE\0\0",4)&&le16(image+pe+4)==0x1f2&&
         le16(image+pe+24)==0x10b&&le16(image+pe+24+68)==14&&le32(image+pe+24+28)==i.base&&
         uint64_t(le32(image+pe+24+16))+i.base==i.entry,"DECODED PE DOES NOT MATCH XEX LAYOUT");
    uint64_t covered=0;
    for(auto r:layout.ranges){
        need(r.size&&!(r.size%GuestMemory::page_size)&&r.type>=1&&r.type<=3&&r.size<=i.size-covered,"INVALID XEX MAPPING");
        covered+=r.size;
    }
    need(covered==i.size&&mem.commit(i.base,i.size),"XEX IMAGE DOES NOT FIT GUEST MEMORY");
    try{
        mem.write(i.base,image,len);
        uint32_t at=i.base;
        for(auto r:layout.ranges){need(mem.protect(at,r.size,r.type==2),"CANNOT PROTECT XEX PAGE");at+=r.size;}
    }catch(...){mem.unmap(i.base,i.size);throw;}
    return i;
}
}
