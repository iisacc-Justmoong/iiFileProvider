#pragma once
#include "FileOperations.h"
#include <vector>
#include <optional>

namespace iiFileProvider::fsio {
/// Canonical spelling for comparing and searching catalog entries. This
/// never changes the byte-exact path used to open the original file. Invalid
/// UTF-8 is rejected, since replacing an invalid sequence can alias two names.
[[nodiscard]] IIFILEPROVIDER_NATIVE_EXPORT std::string normalizeName(std::string_view name, bool caseFold=false, bool decomposed=false);
/// Unicode letter/number words with combining marks removed for prefix search.
[[nodiscard]] IIFILEPROVIDER_NATIVE_EXPORT std::vector<std::string> searchTerms(std::string_view text);

/// A byte-exact UTF-8 filename filter. Enumeration never traverses links and
/// never hides special files unless the caller explicitly requests a type.
struct Listing {
    enum class Kind { entries, directories, files };
    std::string prefix, suffix;
    Kind kind = Kind::entries;
    bool hidden = false, rejectLinks = false;
};

/// Owns a native path, not a handle. Status is sampled at each call. Use
/// confined handles for writes, as metadata checks alone cannot prevent a
/// concurrent replacement. Empty canonical names indicate failed resolution.
class IIFILEPROVIDER_NATIVE_EXPORT PathInfo final {
    std::filesystem::path value_;
public:
    explicit PathInfo(std::string_view name) : value_(path(name)) {}
    /// The reference is valid only for this value's lifetime.
    [[nodiscard]] const std::filesystem::path& nativePath() const noexcept { return value_; }
    [[nodiscard]] std::string spelling() const { return text(value_); }
    [[nodiscard]] std::string name() const { return text(value_.filename()); }
    [[nodiscard]] std::string stem() const { return text(value_.stem()); }
    [[nodiscard]] std::string suffix() const;
    [[nodiscard]] std::string canonical() const;
    [[nodiscard]] std::string absolute() const;
    [[nodiscard]] std::string parent() const;
    [[nodiscard]] bool root() const;
    [[nodiscard]] bool linked() const;
    [[nodiscard]] bool exists() const;
    [[nodiscard]] bool regular() const;
    [[nodiscard]] bool directory() const;
    [[nodiscard]] std::int64_t bytes() const;
    /// Metadata change timestamp with native precision. Only compare it on
    /// the same file and platform. Failure to inspect an entry has no stamp.
    [[nodiscard]] std::optional<std::int64_t> changeStamp() const;
    /// UTC milliseconds since Unix epoch. Missing, redirected and unreadable
    /// entries have no timestamp and must never masquerade as the epoch.
    [[nodiscard]] std::optional<std::int64_t> modifiedMillis() const;
    [[nodiscard]] std::filesystem::perms permissions() const;
    /// Preserve every component so an authorization check sees '..' and links.
    [[nodiscard]] std::string join(std::string_view part) const;
    [[nodiscard]] std::string relative(std::string_view child) const;
    /// Sorted one-level results. Incomplete enumeration throws, avoiding
    /// decisions based on a truncated directory snapshot.
    [[nodiscard]] std::vector<PathInfo> children(const Listing& filter = {}) const;
    [[nodiscard]] std::vector<std::string> names(const Listing& filter = {}) const;
};

/// Creation is routed through the same provider as every atomic publication.
[[nodiscard]] IIFILEPROVIDER_NATIVE_EXPORT bool ensureDirectory(std::string_view name);
/// Reserve one new child in an existing directory. Only a true result gives
/// the caller ownership for rollback. A concurrent winner is never adopted.
[[nodiscard]] inline bool createDirectoryExclusive(std::string_view name) {
    std::error_code error;
    return std::filesystem::create_directory(path(name),error)&&!error;
}
/// Do not follow symlinks while applying permissions or removing entries.
[[nodiscard]] IIFILEPROVIDER_NATIVE_EXPORT bool setMode(std::string_view name, std::filesystem::perms mode);
[[nodiscard]] IIFILEPROVIDER_NATIVE_EXPORT bool removeFile(std::string_view name);
} // namespace iiFileProvider::fsio
