#pragma once
#include <filesystem>

namespace iiFileProvider::detail {
#ifndef _WIN32
// Internal POSIX boundary. The caller transfers a trusted, existing root;
// every descendant is opened relative to pinned descriptors without symlinks.
// The returned descriptor belongs to the caller.
int open_lease_directory(const std::filesystem::path& directory,
                         const std::filesystem::path& trusted_root);
#if defined(__APPLE__)
// Open the caller-provided canonical directory directly when the iOS sandbox
// denies reading system ancestors. The returned descriptor is checked against
// its kernel-reported path and current inode; aliases and final symlinks fail.
// The caller owns the descriptor and must close it.
int open_canonical_lease_directory(const std::filesystem::path& directory);
#endif
#endif
}
