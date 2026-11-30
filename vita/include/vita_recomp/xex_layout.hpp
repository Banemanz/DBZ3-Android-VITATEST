#pragma once
#include "image_loader.hpp"

namespace vita_recomp {
struct XexPageRange { uint32_t size; uint8_t type; };
struct XexLayout {
    LoadedImage image;
    uint32_t stack_size=0, tls_slots=0;
    uint32_t import_records=0;
    std::vector<XexPageRange> ranges;
};
// Read only public executable-header metadata; no decryption or codegen.
XexLayout read_xex_layout(const uint8_t* xex,size_t length);
// XEX security descriptors, rather than PE SizeOfImage/section alignment,
// describe the real runtime mapping (64 KiB pages on most 360 titles).
LoadedImage map_xex_image(const XexLayout&,const uint8_t* image,size_t length,GuestMemory& memory);
}
