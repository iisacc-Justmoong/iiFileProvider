#pragma once
#include <iiFileProviderNative.h>
#include <stop_token>

namespace iiFileProvider::fsio {
/// Stored paths and transport names are UTF-8. No locale or working directory
/// is consulted during conversion. Reject embedded terminators before I/O.
[[nodiscard]] inline std::filesystem::path path(std::string_view value) {
    if(value.contains('\0')) throw native::FileError("Embedded path terminator",native::FileCode::InvalidPath);
    return std::filesystem::path(std::u8string(value.begin(),value.end()));
}
/// Forward slash is the storage separator on every host.
[[nodiscard]] inline std::string text(const std::filesystem::path& value) {
    auto bytes=value.generic_u8string();
    return std::string(bytes.begin(),bytes.end());
}
/// Read a filesystem entry without following symbolic links or Windows
/// reparse points. Missing, inaccessible and special entries are rejected.
[[nodiscard]] IIFILEPROVIDER_NATIVE_EXPORT bool ordinary(
    const std::filesystem::path& value,bool directory=false);
/// Validate an existing ordinary root and all existing path components.
/// Missing descendants are permitted for staged creates. This is a point-in-
/// time check. The caller must serialize tree mutation or use scoped handles.
[[nodiscard]] IIFILEPROVIDER_NATIVE_EXPORT bool confined(const std::filesystem::path& root,
                                                         const std::filesystem::path& child);
/// Copy a bounded regular file through an atomic stage, rejecting duplicate
/// destinations by default. A short read, cancellation or failed publication
/// discards only the stage. Directory creation stays with the caller.
[[nodiscard]] IIFILEPROVIDER_NATIVE_EXPORT bool copyFile(
    const std::filesystem::path& from,const std::filesystem::path& to,bool replace=false,
    std::uint64_t limit=UINT64_MAX,std::stop_token stop={});
} // namespace iiFileProvider::fsio
