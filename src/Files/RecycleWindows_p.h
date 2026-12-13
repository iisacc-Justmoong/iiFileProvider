#pragma once
#include <filesystem>
#include <string>

namespace iiFileProvider::detail {
struct RecycleResult {
    bool succeeded = false;
    std::filesystem::path location;
    std::string message;
};
RecycleResult recycleWindows(const std::filesystem::path& source);
}
