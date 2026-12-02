#include "vita_recomp/data_check.hpp"
#include <cstdio>
#include <cstring>
#ifdef __vita__
#include <psp2/io/stat.h>
#include <psp2/io/fcntl.h>
#else
#include <sys/stat.h>
#include <cerrno>
#endif

namespace vita_recomp {
namespace {
enum class FileType { missing, error, regular, directory, other };
struct FileInfo { FileType type; uint64_t size; };

FileInfo inspect(const std::string& path) {
#ifdef __vita__
    SceIoStat st{};
    // Vita error codes are negative; report absence/permission together here.
    if(sceIoGetstat(path.c_str(),&st)<0) return {FileType::missing,0};
    if(SCE_S_ISDIR(st.st_mode)) return {FileType::directory,0};
    if(SCE_S_ISREG(st.st_mode)) return {FileType::regular,uint64_t(st.st_size)};
#else
    struct stat st{};
    if(stat(path.c_str(),&st)!=0)
        return {errno==ENOENT || errno==ENOTDIR ? FileType::missing : FileType::error,0};
    if(S_ISDIR(st.st_mode)) return {FileType::directory,0};
    if(S_ISREG(st.st_mode)) return {FileType::regular,uint64_t(st.st_size)};
#endif
    return {FileType::other,0};
}
bool simple_component(const std::string& s) {
    return !s.empty() && s!="." && s!=".." &&
        s.find_first_of("/\\:")==std::string::npos && s.find('\0')==std::string::npos;
}
}

DataCheck check_extracted_data(const std::string& root,
                               const std::string& executable,
                               const std::string& data_directory) {
    if(root.empty() || !simple_component(executable) || !simple_component(data_directory))
        return {DataStatus::io_error,0,"INVALID DATA PATH"};
    const std::string image=root+"/"+executable;
    const auto info=inspect(image);
    if(info.type==FileType::missing) return {DataStatus::missing,0,"EXECUTABLE NOT FOUND"};
    if(info.type!=FileType::regular) return {DataStatus::io_error,0,"EXECUTABLE NOT READABLE"};
    uint8_t magic[4]{};
    FILE* f=std::fopen(image.c_str(),"rb");
    if(!f) return {DataStatus::io_error,info.size,"EXECUTABLE OPEN FAILED"};
    const size_t got=std::fread(magic,1,sizeof(magic),f);
    const bool error=std::ferror(f)!=0;
    std::fclose(f);
    if(error) return {DataStatus::io_error,info.size,"EXECUTABLE READ FAILED"};
    if(got!=4 || std::memcmp(magic,"XEX2",4)!=0)
        return {DataStatus::bad_header,info.size,"EXPECTED XEX2 HEADER"};
    const auto data=inspect(root+"/"+data_directory);
    if(data.type!=FileType::directory)
        return {DataStatus::missing_directory,info.size,"DATA DIRECTORY NOT FOUND"};
    return {DataStatus::present,info.size,"LAYOUT PRESENT - NOT VERIFIED"};
}
} // namespace vita_recomp
