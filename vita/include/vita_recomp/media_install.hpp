#pragma once
#include "disc_io.hpp"

namespace vita_recomp {
// Compatibility with the existing open-source Android importer's documented
// US disc layout. No generated title source or asset is included.
bool installed_media_ready(const std::string& directory, std::string& detail);
void import_owned_media(const std::string& iso,const std::string& destination,
                        Progress progress=nullptr,void* userdata=nullptr);
}
