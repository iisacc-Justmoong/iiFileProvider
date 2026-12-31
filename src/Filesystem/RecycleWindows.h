#pragma once
#include <filesystem>
#include <string>
#include <iiFileProviderNativeExport.h>

namespace iiFileProvider::native {
struct RecycleResult {
    bool succeeded = false;
    std::filesystem::path location;
    std::string message;
};
/// Require a per-item confirmation of recycling. Never substitute permanent
/// deletion if the shell cannot supply a Recycle Bin entry.
[[nodiscard]] IIFILEPROVIDER_NATIVE_EXPORT RecycleResult recycleWindows(const std::filesystem::path& source);
}
