#pragma once

#include <cstdio>
#include <string>
#include <vector>

namespace vita_recomp {

// The diagnostic remains usable if the emulated filesystem cannot save logs.
struct ProbeReport {
    unsigned passed = 0;
    unsigned failed = 0;
    std::vector<std::string> lines;
    void append(const char* line) { lines.emplace_back(line); }
};

} // namespace vita_recomp
