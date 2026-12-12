#pragma once
#include <filesystem>

namespace iiFileProvider::native::detail {
// An ordinary absolute Windows path can exceed MAX_PATH after a staging name
// is appended. Use the extended namespace for long drive and UNC paths while
// leaving short paths and already-qualified device paths unchanged.
inline std::filesystem::path extendedForIo(const std::filesystem::path &input) {
#ifdef _WIN32
    auto absolute = std::filesystem::absolute(input);
    absolute.make_preferred();
    const auto value = absolute.native();
    if (value.size() < 200 || value.starts_with(L"\\\\?\\") || value.starts_with(L"\\\\.\\"))
        return input;
    absolute = absolute.lexically_normal();
    const auto normalized = absolute.native();
    if (normalized.starts_with(L"\\\\"))
        return std::filesystem::path(L"\\\\?\\UNC\\" + normalized.substr(2));
    if (normalized.size() >= 3 && normalized[1] == L':' && normalized[2] == L'\\')
        return std::filesystem::path(L"\\\\?\\" + normalized);
#endif
    return input;
}
// Preserve the namespace required for extended-length Windows I/O after the
// filesystem has resolved aliases to a canonical, absolute path.
inline std::filesystem::path canonicalForIo(const std::filesystem::path &input) {
    const auto ioInput = extendedForIo(input);
    auto canonical = std::filesystem::canonical(ioInput);
#ifdef _WIN32
    if (ioInput.native().starts_with(L"\\\\?\\")) {
        canonical.make_preferred();
        const auto value = canonical.native();
        if (!value.starts_with(L"\\\\?\\")) {
            if (value.starts_with(L"\\\\")) canonical = std::filesystem::path(L"\\\\?\\UNC\\" + value.substr(2));
            else if (value.size() >= 3 && value[1] == L':' && value[2] == L'\\')
                canonical = std::filesystem::path(L"\\\\?\\" + value);
        }
    }
#endif
    return canonical;
}
}
