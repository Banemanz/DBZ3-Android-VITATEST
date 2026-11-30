#include "vita_recomp/owned_image.hpp"
#include "xex_image.h"
#include <stdexcept>
namespace vita_recomp {
XexLayout load_verified_owned_image(const std::string& path,GuestMemory& mem){
    ReadOnlyDisc file(path);
    if(file.size()!=4890624||sha256_range(file,0,file.size())!="b40bba40cfd6c90cb269ebf5020818924f43109bcc86827a3cc37124c052a26b")
        throw std::runtime_error("IMAGE NOT THE SUPPORTED US EXECUTABLE");
    std::vector<uint8_t> bytes(size_t(file.size()));
    file.read(0,bytes.data(),bytes.size());
    auto layout=read_xex_layout(bytes.data(),bytes.size());
    if(layout.image.size>24*1024*1024)throw std::runtime_error("IMAGE EXCEEDS BOOT BUDGET");
    auto decoded=dragonfury::ReadXexImage(bytes.data(),bytes.size());
    if(!decoded.error.empty()||decoded.pe.empty())throw std::runtime_error("ORIGINAL XEX IMAGE LOAD FAILED");
    map_xex_image(layout,decoded.pe.data(),decoded.pe.size(),mem);
    return layout;
}
}
