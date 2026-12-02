#pragma once
#include <cstdint>
#include <cstddef>
#include <memory>
#include <string>
namespace vita_recomp {
// Narrow, explicitly mounted writable storage. Never used for original
// media. Flat safe names and bounded file lengths; no delete/rename support.
class SaveFile {
public:
    static constexpr uint64_t max_bytes=32ull*1024*1024;
    static bool prepare_root(const std::string&);
    static std::unique_ptr<SaveFile> open(const std::string& root,const std::string& name,
        uint32_t disposition,bool read,bool write,uint32_t& status,uint32_t& information);
    ~SaveFile();
    SaveFile(const SaveFile&)=delete;
    SaveFile& operator=(const SaveFile&)=delete;
    uint64_t size()const;
    bool readable()const{return read_;}
    bool writable()const{return write_;}
    size_t read(uint64_t offset,void* data,size_t count);
    size_t write(uint64_t offset,const void* data,size_t count);
    bool flush();
private:
    int fd_;
    bool read_,write_;
    explicit SaveFile(int fd,bool read,bool write):fd_(fd),read_(read),write_(write){}
};
}
