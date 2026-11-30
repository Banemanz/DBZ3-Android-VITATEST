#include "vita_recomp/save_file.hpp"
#include <algorithm>
#include <stdexcept>
#include <cstring>
#ifdef __vita__
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#endif
namespace vita_recomp {
namespace {
constexpr uint32_t invalid=0xc000000d,denied=0xc0000022,missing=0xc0000034,exists=0xc0000035,io_error=0xc0000185;
bool safe(const std::string& n){
    if(n.empty()||n.size()>96||n=="."||n==".."||n.back()=='.'||n.back()==' ')return false;
    for(unsigned char c:n)if(!((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='.'||c=='_'||c=='-'))return false;
    auto stem=n.substr(0,n.find('.'));
    if(stem=="con"||stem=="prn"||stem=="aux"||stem=="nul")return false;
    return !(stem.size()==4&&(stem.rfind("com",0)==0||stem.rfind("lpt",0)==0)&&stem[3]>='1'&&stem[3]<='9');
}
void close_file(int fd){
#ifdef __vita__
    sceIoClose(fd);
#else
    close(fd);
#endif
}
}
bool SaveFile::prepare_root(const std::string& path){
    if(path.empty())return false;
#ifdef __vita__
    sceIoMkdir(path.c_str(),0777);
    SceIoStat st{};return sceIoGetstat(path.c_str(),&st)>=0&&SCE_S_ISDIR(st.st_mode);
#else
    mkdir(path.c_str(),0700);
    struct stat st{};return lstat(path.c_str(),&st)==0&&S_ISDIR(st.st_mode);
#endif
}
std::unique_ptr<SaveFile> SaveFile::open(const std::string& root,const std::string& name,
    uint32_t disposition,bool read,bool write,uint32_t& status,uint32_t& information){
    status=invalid;information=0;
    if(!safe(name)||(!read&&!write)||disposition<1||disposition>5)return {};
    const bool create=disposition==2||disposition==3||disposition==5;
    const bool truncate=disposition==4||disposition==5;
    bool present=false;uint64_t existing_size=0;
#ifdef __vita__
    const auto path=root+"/"+name;
    SceIoStat st{};
    if(sceIoGetstat(path.c_str(),&st)>=0){
        if(!SCE_S_ISREG(st.st_mode)){status=denied;return {};}
        present=true;existing_size=st.st_size;
    }
#else
    int dir=openat(AT_FDCWD,root.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW);
    if(dir<0){status=denied;return {};}
    struct stat st{};
    if(fstatat(dir,name.c_str(),&st,AT_SYMLINK_NOFOLLOW)==0){
        if(!S_ISREG(st.st_mode)||st.st_nlink!=1){close(dir);status=denied;return {};}
        present=true;existing_size=uint64_t(st.st_size);
    }else if(errno!=ENOENT){close(dir);status=denied;return {};}
#endif
    if((present&&disposition==2)||(!present&&!create)||existing_size>max_bytes||((!present||truncate)&&!write)){
        status=existing_size>max_bytes||(((!present&&create)||truncate)&&!write)?denied:present?exists:missing;
#ifndef __vita__
        close(dir);
#endif
        return {};
    }
    int fd=-1;
#ifdef __vita__
    int flags=read&&write?SCE_O_RDWR:write?SCE_O_WRONLY:SCE_O_RDONLY;
    if(!present)flags|=SCE_O_CREAT|SCE_O_EXCL;
    if(truncate)flags|=SCE_O_TRUNC;
    fd=sceIoOpen(path.c_str(),flags,0666);
#else
    int flags=(read&&write?O_RDWR:write?O_WRONLY:O_RDONLY)|O_NOFOLLOW;
    if(!present)flags|=O_CREAT|O_EXCL;
    // Check the opened inode before truncation; do not follow special files.
    fd=openat(dir,name.c_str(),flags|O_NONBLOCK,0600);close(dir);
    if(fd>=0){
        struct stat opened{};
        if(fstat(fd,&opened)<0||!S_ISREG(opened.st_mode)||opened.st_nlink!=1||
           (present&&(opened.st_ino!=st.st_ino||opened.st_dev!=st.st_dev))||
           (truncate&&ftruncate(fd,0)<0)){close(fd);fd=-1;}
    }
#endif
    if(fd<0){status=io_error;return {};}
    status=0;information=!present?2:truncate?3:1;
    return std::unique_ptr<SaveFile>(new SaveFile(fd,read,write));
}
SaveFile::~SaveFile(){close_file(fd_);}
uint64_t SaveFile::size()const{
#ifdef __vita__
    auto n=sceIoLseek(fd_,0,SCE_SEEK_END);
#else
    struct stat st{};auto n=fstat(fd_,&st)==0?st.st_size:-1;
#endif
    if(n<0||uint64_t(n)>max_bytes)throw std::runtime_error("invalid save length");
    return uint64_t(n);
}
size_t SaveFile::read(uint64_t at,void* data,size_t count){
    if(!read_||at>max_bytes||count>max_bytes-at)throw std::runtime_error("invalid save read");
#ifdef __vita__
    int n=sceIoPread(fd_,data,count,at);
#else
    ssize_t n;do{n=pread(fd_,data,count,off_t(at));}while(n<0&&errno==EINTR);
#endif
    if(n<0||size_t(n)>count)throw std::runtime_error("save read failed");
    return size_t(n);
}
size_t SaveFile::write(uint64_t at,const void* data,size_t count){
    if(!write_||at>max_bytes||count>max_bytes-at)throw std::runtime_error("invalid save write");
#ifdef __vita__
    int n=sceIoPwrite(fd_,data,count,at);
#else
    ssize_t n;do{n=pwrite(fd_,data,count,off_t(at));}while(n<0&&errno==EINTR);
#endif
    if(n<=0||size_t(n)>count)throw std::runtime_error("save write failed");
    return size_t(n);
}
bool SaveFile::flush(){
#ifdef __vita__
    return sceIoSyncByFd(fd_,0)>=0;
#else
    return fsync(fd_)==0;
#endif
}
}
