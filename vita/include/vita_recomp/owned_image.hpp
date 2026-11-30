#pragma once
#include "xex_layout.hpp"

namespace vita_recomp {
#ifdef VITA_RECOMP_OWNED_IMAGE
// Call only after exact-version validation (the same hash as Android).
// The decoder is the existing repository's loader, not recreated game logic.
XexLayout load_verified_owned_image(const std::string& path,GuestMemory& memory);
#endif
}
