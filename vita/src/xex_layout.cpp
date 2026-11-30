#include "vita_recomp/xex_layout.hpp"
#include <cstring>
#include <stdexcept>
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
        else if(key==0x20104){need(inside(value,16),"TRUNCATED XEX TLS");out.tls_slots=be(data+value);}
        else if(key==0x103ff){
            need(inside(value,12),"TRUNCATED XEX IMPORT TABLE");
            const auto size=be(data+value),strings=be(data+value+4);
            need(size>=12&&inside(value,size)&&strings<=size-12,"INVALID IMPORT TABLE SIZE");
            uint32_t off=12+strings;
            while(off<size){
                need(size-off>=40,"TRUNCATED IMPORT LIBRARY");
                const auto sz=be(data+value+off);
                const auto records=be16(data+value+off+38);
                need(sz>=40&&sz<=size-off&&uint64_t(records)*4<=sz-40,"INVALID IMPORT LIBRARY");
                need(out.import_records<=UINT32_MAX-records,"IMPORT COUNT OVERFLOW");
                out.import_records+=records;off+=sz;
            }
        }
    }
    need(out.image.entry>=out.image.base&&uint64_t(out.image.entry)<uint64_t(out.image.base)+out.image.size&&
         !(out.image.entry&3),"INVALID XEX ENTRY POINT");
    uint64_t offset=out.image.entry-out.image.base;
    for(auto r:out.ranges){if(offset<r.size){need(r.type==1,"ENTRY NOT IN CODE PAGES");break;}offset-=r.size;}
    return out;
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
