#include "vita_recomp/disc_io.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <set>
#include <limits>
#include <memory>
#ifdef __vita__
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#else
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <cerrno>
#endif

namespace vita_recomp {
namespace {
constexpr size_t sector=2048, chunk=256*1024;
void fail(const std::string& what) { throw std::runtime_error(what); }
int open_read(const char* p) {
#ifdef __vita__
    return sceIoOpen(p,SCE_O_RDONLY,0);
#else
    return ::open(p,O_RDONLY);
#endif
}
void close_fd(int fd) {
#ifdef __vita__
    sceIoClose(fd);
#else
    ::close(fd);
#endif
}
int64_t end_offset(int fd) {
#ifdef __vita__
    return sceIoLseek(fd,0,SCE_SEEK_END);
#else
    return ::lseek(fd,0,SEEK_END);
#endif
}
bool mkdir_new(const std::string& p) {
#ifdef __vita__
    return sceIoMkdir(p.c_str(),0777)>=0;
#else
    return ::mkdir(p.c_str(),0700)==0;
#endif
}
void remove_dir(const std::string& p) {
#ifdef __vita__
    sceIoRmdir(p.c_str());
#else
    ::rmdir(p.c_str());
#endif
}
bool exists(const std::string& p) {
#ifdef __vita__
    SceIoStat s{}; return sceIoGetstat(p.c_str(),&s)>=0;
#else
    struct stat s{}; return lstat(p.c_str(),&s)==0;
#endif
}
std::string lower(std::string s) {
    for(char& c:s) if(c>='A'&&c<='Z') c=char(c-'A'+'a');
    return s;
}
bool safe_name(const std::string& name) {
    if(name.empty()||name=="."||name==".."||name.back()=='.'||name.back()==' ') return false;
    for(unsigned char c:name)
        if(c<32 || c>=127 || std::strchr("/\\:*?\"<>|",c)) return false;
    // DOS reserved names are unsafe when the emulator uses a Windows filesystem.
    std::string stem=lower(name.substr(0,name.find('.')));
    if(stem=="con"||stem=="prn"||stem=="aux"||stem=="nul"||
       (stem.size()==4 && (stem.compare(0,3,"com")==0||stem.compare(0,3,"lpt")==0)&&stem[3]>='1'&&stem[3]<='9')) return false;
    return true;
}
uint16_t le16(const uint8_t* p) { return uint16_t(p[0])|uint16_t(p[1])<<8; }
uint32_t le32(const uint8_t* p) { return uint32_t(le16(p))|uint32_t(le16(p+2))<<16; }

class Xdvdfs {
    const ReadOnlyDisc& disc_;
    uint64_t base_;
    std::vector<DiscEntry> files_;
    std::set<std::string> paths_;
    std::set<uint64_t> dirs_;
    uint64_t directory_bytes_=0;
    uint64_t offset(uint32_t sec,uint32_t length) {
        const uint64_t pos=base_+uint64_t(sec)*sector;
        if(pos>disc_.size() || length>disc_.size()-pos) fail("DISC EXTENT OUT OF RANGE");
        return pos;
    }
    void directory(uint32_t sec,uint32_t length,const std::string& prefix,unsigned depth) {
        if(!length) return;
        if(depth>24 || length>2*1024*1024 ||
           (directory_bytes_+=length)>8*1024*1024 || !dirs_.insert(sec).second)
            fail("INVALID DISC DIRECTORY TREE");
        std::vector<uint8_t> table(length);
        disc_.read(offset(sec,length), table.data(),table.size());
        std::vector<uint32_t> pending{0};
        std::set<uint32_t> visited;
        while(!pending.empty()) {
            uint32_t at=pending.back(); pending.pop_back();
            if(at>length || length-at<14 || !visited.insert(at).second)
                fail("INVALID DISC DIRECTORY LINK");
            const uint8_t* p=table.data()+at;
            const auto l=le16(p),r=le16(p+2);
            if(l==0xffff && r==0xffff) continue;
            if(!p[13] || p[13]>length-at-14) fail("INVALID DISC NAME LENGTH");
            std::string name(reinterpret_cast<const char*>(p+14),p[13]);
            if(!safe_name(name)) fail("UNSAFE DISC PATH");
            std::string path=prefix.empty()?name:prefix+"/"+name;
            if(path.size()>512 || paths_.size()>=16000 || !paths_.insert(lower(path)).second)
                fail("DUPLICATE OR OVERLONG DISC PATH");
            if(l) pending.push_back(uint32_t(l)*4);
            if(r) pending.push_back(uint32_t(r)*4);
            uint32_t start=le32(p+4),size=le32(p+8);
            if(p[12]&0x10) directory(start,size,path,depth+1);
            else files_.push_back({path,offset(start,size),size});
        }
    }
public:
    Xdvdfs(const ReadOnlyDisc& disc,uint64_t base):disc_(disc),base_(base){}
    std::vector<DiscEntry> scan() {
        std::array<uint8_t,32> header{};
        disc_.read(base_+32*sector,header.data(),header.size());
        directory(le32(header.data()+20),le32(header.data()+24),"",0);
        return std::move(files_);
    }
};

struct Sha256 {
    uint32_t h[8]={0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    uint8_t block[64]{};
    uint64_t bytes=0;
    unsigned used=0;
    static uint32_t rr(uint32_t v,unsigned n){return (v>>n)|(v<<(32-n));}
    void compress() {
        static constexpr uint32_t k[64]={
            0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
            0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
            0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
            0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
            0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
            0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
            0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
            0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
        uint32_t w[64];
        for(unsigned i=0;i<16;++i) w[i]=__builtin_bswap32(le32(block+4*i));
        for(unsigned i=16;i<64;++i){
            auto a=w[i-15],b=w[i-2];
            w[i]=w[i-16]+(rr(a,7)^rr(a,18)^(a>>3))+w[i-7]+(rr(b,17)^rr(b,19)^(b>>10));
        }
        uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],j=h[7];
        for(unsigned i=0;i<64;++i){
            auto t=j+(rr(e,6)^rr(e,11)^rr(e,25))+((e&f)^(~e&g))+k[i]+w[i];
            auto u=(rr(a,2)^rr(a,13)^rr(a,22))+((a&b)^(a&c)^(b&c));
            j=g;g=f;f=e;e=d+t;d=c;c=b;b=a;a=t+u;
        }
        h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=j;
    }
    void add(const uint8_t* p,size_t n) {
        bytes+=n;
        while(n){size_t take=std::min(n,size_t(64-used));std::memcpy(block+used,p,take);p+=take;n-=take;used+=unsigned(take);if(used==64){compress();used=0;}}
    }
    std::string finish(){
        uint64_t bits=bytes*8;
        uint8_t padding[64]={0x80};
        add(padding,used<56?56-used:120-used);
        uint8_t len[8];for(unsigned i=0;i<8;++i)len[i]=uint8_t(bits>>(56-8*i));
        add(len,8);
        char hex[65];for(unsigned i=0;i<8;++i)std::snprintf(hex+8*i,9,"%08x",unsigned(h[i]));
        return hex;
    }
};
} // namespace

ReadOnlyDisc::ReadOnlyDisc(const std::string& path) {
    fd_=open_read(path.c_str());
    if(fd_<0) fail("CANNOT OPEN INPUT FILE: "+path);
#ifdef __vita__
    SceIoStat stat{};
    bool regular=sceIoGetstat(path.c_str(),&stat)>=0 && SCE_S_ISREG(stat.st_mode);
#else
    struct stat st{};
    bool regular=fstat(fd_,&st)==0 && S_ISREG(st.st_mode);
#endif
    if(!regular){close_fd(fd_);fd_=-1;fail("INPUT IS NOT A REGULAR FILE");}
    auto n=end_offset(fd_);
    if(n<0) {close_fd(fd_);fd_=-1;fail("CANNOT MEASURE INPUT FILE");}
    size_=uint64_t(n);
}
ReadOnlyDisc::~ReadOnlyDisc(){if(fd_>=0)close_fd(fd_);}
void ReadOnlyDisc::read_raw(uint64_t at,void* data,size_t size) const {
    if(at>size_ || size>size_-at) fail("READ OUTSIDE DISC");
    auto p=static_cast<uint8_t*>(data);
    while(size){
        auto count=std::min(size,chunk);
        if(read_ahead_)++physical_reads_;
#ifdef __vita__
        auto n=sceIoPread(fd_,p,count,static_cast<SceOff>(at));
#else
        auto n=pread(fd_,p,count,static_cast<off_t>(at));
        if(n<0 && errno==EINTR) continue;
#endif
        if(n<=0 || uint64_t(n)>count) fail("DISC READ FAILED");
        size-=size_t(n);at+=uint64_t(n);p+=size_t(n);
    }
}
void ReadOnlyDisc::read(uint64_t at,void* data,size_t size) const {
    if(at>size_||size>size_-at)fail("READ OUTSIDE DISC");
    if(!size)return;
    constexpr size_t window=256*1024;
    // Large requests go directly to the device. A small read crossing
    // a cache boundary follows the exact same error semantics as before.
    if(!read_ahead_||size>window/2){read_raw(at,data,size);return;}
    const uint64_t base=at&~uint64_t(window-1);
    if(size>window-(at-base)){read_raw(at,data,size);return;}
    if(cache_valid_&&at>=cache_start_&&at-cache_start_<=cache_valid_&&size<=cache_valid_-(at-cache_start_)){
        ++cache_hits_;std::memcpy(data,cache_.data()+size_t(at-cache_start_),size);return;
    }
    ++cache_misses_;
    try{
        cache_valid_=0;
        cache_.resize(window);
        const auto n=size_t(std::min<uint64_t>(window,size_-base));
        read_raw(base,cache_.data(),n);cache_start_=base;cache_valid_=n;
        std::memcpy(data,cache_.data()+size_t(at-base),size);
    }catch(const std::exception&){
        // A failure outside the originally requested bytes must not
        // prevent a valid guest read. Discard the speculative window.
        cache_valid_=0;read_raw(at,data,size);
    }
}
std::vector<DiscEntry> read_xdvdfs(const ReadOnlyDisc& d) {
    constexpr uint64_t bases[]={0,0x2080000,0xfd90000,0x18300000};
    char magic[20];
    for(auto base:bases) {
        uint64_t at=base+32*sector;
        if(at> d.size() || d.size()-at<sector) continue;
        d.read(at,magic,sizeof(magic));
        if(!std::memcmp(magic,"MICROSOFT*XBOX*MEDIA",sizeof(magic))) return Xdvdfs(d,base).scan();
    }
    fail("NOT A SUPPORTED XBOX DISC IMAGE");
    return {};
}
std::string sha256_range(const ReadOnlyDisc& disc,uint64_t offset,uint64_t length) {
    if(offset>disc.size() || length>disc.size()-offset || length>UINT64_MAX/8) fail("HASH RANGE INVALID");
    std::vector<uint8_t> buf(chunk);
    Sha256 sha;
    while(length) {
        auto count=size_t(std::min<uint64_t>(length,buf.size()));
        disc.read(offset,buf.data(),count);sha.add(buf.data(),count);offset+=count;length-=count;
    }
    return sha.finish();
}
void extract_disc_files(const ReadOnlyDisc& disc,const std::vector<ImportFile>& files,
                        const std::string& dest,Progress cb,void* ud,const std::string& receipt) {
    if(files.empty()||dest.empty())fail("EMPTY IMPORT");
    uint64_t total=0,done=0;
    std::set<std::string> names;
    for(const auto& f:files) {
        const auto& name=f.relative_path;
        auto slash=name.find('/');
        if(slash==std::string::npos ? !safe_name(name) :
           !safe_name(name.substr(0,slash))||!safe_name(name.substr(slash+1))) fail("UNSAFE IMPORT PATH");
        if(!names.insert(lower(name)).second || f.source.offset>disc.size() ||
          f.source.size>disc.size()-f.source.offset || total>UINT64_MAX-f.source.size) fail("INVALID IMPORT PLAN");
        total+=f.source.size;
    }
    if(names.count("disc-import-v1.txt"))fail("IMPORT PLAN COLLIDES WITH RECEIPT");
    const auto temp=dest+".importing";
    if(exists(dest)||!mkdir_new(temp)) fail("DESTINATION OR INCOMPLETE IMPORT ALREADY EXISTS");
    std::vector<std::string> created,dirs;
    try {
        std::vector<uint8_t> buffer(chunk);
        for(const auto& f:files) {
            const auto slash=f.relative_path.find('/');
            if(slash!=std::string::npos){
                auto dir=temp+"/"+f.relative_path.substr(0,slash);
                if(std::find(dirs.begin(),dirs.end(),dir)==dirs.end()){
                    if(!mkdir_new(dir))fail("CANNOT CREATE DATA DIRECTORY");
                    dirs.push_back(dir);
                }
            }
            const auto path=temp+"/"+f.relative_path;
            created.push_back(path);
            FILE* raw=std::fopen(path.c_str(),"wb");
            if(!raw) fail("CANNOT CREATE OUTPUT FILE");
            std::unique_ptr<FILE,int(*)(FILE*)> out(raw,std::fclose);
            uint64_t offset=0;
            while(offset<f.source.size) {
                size_t n=size_t(std::min<uint64_t>(buffer.size(),f.source.size-offset));
                disc.read(f.source.offset+offset,buffer.data(),n);
                if(std::fwrite(buffer.data(),1,n,out.get())!=n)fail("OUTPUT WRITE FAILED - CHECK FREE SPACE");
                done+=n;offset+=n;
                if(cb)cb(ud,f.relative_path.c_str(),done,total);
            }
            if(std::fclose(out.release()))fail("OUTPUT CLOSE FAILED");
        }
        if(!receipt.empty()){
            auto path=temp+"/disc-import-v1.txt";
            created.push_back(path);
            FILE* f=std::fopen(path.c_str(),"wb");
            if(!f)fail("CANNOT CREATE IMPORT RECEIPT");
            bool wrote=std::fwrite(receipt.data(),1,receipt.size(),f)==receipt.size();
            if(std::fclose(f)||!wrote)fail("CANNOT WRITE IMPORT RECEIPT");
        }
        if(exists(dest)||std::rename(temp.c_str(),dest.c_str()))fail("CANNOT PUBLISH IMPORT");
    } catch(...) {
        for(const auto& p:created)std::remove(p.c_str());
        for(auto it=dirs.rbegin();it!=dirs.rend();++it)remove_dir(*it);
        remove_dir(temp);throw;
    }
}
bool has_import_receipt(const std::string& dest,const std::string& expected){
    if(expected.empty())return false;
    try{
        ReadOnlyDisc file(dest+"/disc-import-v1.txt");
        if(file.size()!=expected.size())return false;
        std::string text(expected.size(),'\0');file.read(0,text.data(),text.size());
        return text==expected;
    }catch(...){return false;}
}
void revalidate_disc_files(const ReadOnlyDisc& disc,const std::vector<ImportFile>& files,
                           const std::string& dest,const std::string& receipt,Progress cb,void* ud){
    if(files.empty()||receipt.empty())fail("EMPTY REVALIDATION");
    uint64_t total=0,done=0;
    std::set<std::string> names;
    for(const auto& f:files){
        const auto& name=f.relative_path;auto slash=name.find('/');
        if(slash==std::string::npos ? !safe_name(name):
           !safe_name(name.substr(0,slash))||!safe_name(name.substr(slash+1)))fail("UNSAFE REVALIDATION PATH");
        if(!names.insert(lower(name)).second||lower(name)=="disc-import-v1.txt"||
           f.source.offset>disc.size()||f.source.size>disc.size()-f.source.offset||
           total>UINT64_MAX-f.source.size)fail("INVALID REVALIDATION PLAN");
        total+=f.source.size;
    }
    std::vector<uint8_t> a(chunk),b(chunk);
    for(const auto& f:files){
        ReadOnlyDisc installed(dest+"/"+f.relative_path);
        if(installed.size()!=f.source.size)fail("INSTALLED DATA SIZE MISMATCH: "+f.relative_path);
        for(uint64_t at=0;at<f.source.size;){
            auto n=size_t(std::min<uint64_t>(chunk,f.source.size-at));
            disc.read(f.source.offset+at,a.data(),n);installed.read(at,b.data(),n);
            if(std::memcmp(a.data(),b.data(),n))fail("INSTALLED DATA DIFFERS FROM DISC: "+f.relative_path);
            at+=n;done+=n;if(cb)cb(ud,f.relative_path.c_str(),done,total);
        }
    }
    const auto path=dest+"/disc-import-v1.txt",temp=path+".pending";
    if(exists(path)||exists(temp))fail("IMPORT RECEIPT OR PENDING FILE ALREADY EXISTS");
    FILE* f=std::fopen(temp.c_str(),"wb");
    if(!f)fail("CANNOT CREATE IMPORT RECEIPT");
    bool wrote=std::fwrite(receipt.data(),1,receipt.size(),f)==receipt.size();
    if(std::fclose(f)||!wrote||exists(path)||std::rename(temp.c_str(),path.c_str())){
        std::remove(temp.c_str());fail("CANNOT PUBLISH IMPORT RECEIPT");
    }
}
} // namespace vita_recomp
