#pragma once
#include "disc_io.hpp"
#include <string>
namespace vita_recomp {
enum class MovieInstallState { missing, original, cache_candidate, cache_verified };
struct InstalledMovie {std::string original,prepared;MovieInstallState state=MovieInstallState::missing;};
// Original media is never mutated; cache validation happens only when
// the player opens it, not every menu refresh. Receipt binds both files.
InstalledMovie installed_movie(const std::string& directory,const std::string& basename,bool verify=false);
}
