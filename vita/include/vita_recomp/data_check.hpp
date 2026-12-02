#pragma once
#include <cstdint>
#include <string>

namespace vita_recomp {

enum class DataStatus {
    missing, io_error, bad_header, missing_directory, present
};
struct DataCheck {
    DataStatus status = DataStatus::missing;
    uint64_t executable_bytes = 0;
    std::string detail;
};

// Presence check only. The original import/version validation is still needed
// before executing any title. Never decrypt, copy or modify source data here.
DataCheck check_extracted_data(const std::string& root,
                               const std::string& executable,
                               const std::string& data_directory);
} // namespace vita_recomp
