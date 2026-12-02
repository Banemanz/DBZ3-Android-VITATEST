#pragma once
#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

namespace vita_recomp {
class ReadOnlyDisc {
    int fd_ = -1;
    uint64_t size_ = 0;
    mutable std::vector<uint8_t> cache_;
    mutable uint64_t cache_start_=0;
    mutable size_t cache_valid_=0;
    mutable uint64_t cache_hits_=0,cache_misses_=0,physical_reads_=0;
    bool read_ahead_=false;
    void read_raw(uint64_t offset,void* data,size_t length) const;
public:
    explicit ReadOnlyDisc(const std::string& path);
    ~ReadOnlyDisc();
    ReadOnlyDisc(const ReadOnlyDisc&) = delete;
    ReadOnlyDisc& operator=(const ReadOnlyDisc&) = delete;
    uint64_t size() const { return size_; }
    // Immutable mounted movie files only; keep ordinary ISO hashing and
    // archive reads on the unbuffered path.
    void enable_read_ahead() noexcept {read_ahead_=true;}
    struct ReadStats {uint64_t hits,misses,reads;};
    ReadStats read_stats()const noexcept{return {cache_hits_,cache_misses_,physical_reads_};}

    void read(uint64_t offset, void* data, size_t length) const;
};
struct DiscEntry { std::string path; uint64_t offset; uint32_t size; };
std::vector<DiscEntry> read_xdvdfs(const ReadOnlyDisc& disc);
std::string sha256_range(const ReadOnlyDisc& disc,uint64_t offset,uint64_t length);
struct ImportFile { DiscEntry source; std::string relative_path; };
using Progress = void(*)(void*,const char*,uint64_t,uint64_t);
// Copies only selected files to a new directory, then atomically publishes it.
// No original media modification, license bypass, or overwrite.
void extract_disc_files(const ReadOnlyDisc& disc,
                        const std::vector<ImportFile>& files,
                        const std::string& destination,
                        Progress progress=nullptr, void* userdata=nullptr,
                        const std::string& receipt={});
// Revalidate an existing extraction against original disc bytes before
// publishing the receipt. No original or installed data is overwritten.
void revalidate_disc_files(const ReadOnlyDisc&,const std::vector<ImportFile>&,
                           const std::string& destination,const std::string& receipt,
                           Progress progress=nullptr,void* userdata=nullptr);
bool has_import_receipt(const std::string& destination,const std::string& expected);
} // namespace vita_recomp
