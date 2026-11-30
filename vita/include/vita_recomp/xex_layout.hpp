#pragma once
#include "image_loader.hpp"

namespace vita_recomp {
struct XexPageRange { uint32_t size; uint8_t type; };
struct XexImportLibrary { std::string name; std::vector<uint32_t> records; uint32_t version=0; };
struct XexImport { std::string library; uint16_t ordinal; uint32_t value_address,thunk_address; };
struct XexLayout {
    LoadedImage image;
    uint32_t stack_size=0, tls_slots=0;
    uint32_t tls_raw_address=0,tls_data_size=0,tls_raw_size=0;
    uint32_t import_records=0;
    std::vector<XexImportLibrary> libraries;
    std::vector<XexPageRange> ranges;
    std::vector<uint8_t> header_bytes;
};
// Read only public executable-header metadata; no decryption or codegen.
XexLayout read_xex_layout(const uint8_t* xex,size_t length);
// Resolve descriptors from the original mapped image before any variable patches.
std::vector<XexImport> read_xex_imports(const XexLayout&,const GuestMemory&);
struct VariableImport { std::string library; uint16_t ordinal; uint32_t guest_address; };
// All-or-nothing: refuse missing/duplicate variables or invalid pointers.
void bind_xex_variables(const XexLayout&,const std::vector<XexImport>&,
                        const std::vector<VariableImport>&,GuestMemory&,
                        std::vector<VariableImport>* diagnostic_guards=nullptr);
// XEX security descriptors, rather than PE SizeOfImage/section alignment,
// describe the real runtime mapping (64 KiB pages on most 360 titles).
LoadedImage map_xex_image(const XexLayout&,const uint8_t* image,size_t length,GuestMemory& memory);
}
