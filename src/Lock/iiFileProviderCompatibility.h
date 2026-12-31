#pragma once
#include <filesystem>
#include <iiFileProviderNative.h>
#include <memory>
#include <string_view>

namespace iiFileProvider::native {
// Interoperates with the existing FileProvider .iisacc-lock protocol across processes.
class IIFILEPROVIDER_NATIVE_EXPORT FileWriteLock final {
public:
  explicit FileWriteLock(const std::filesystem::path &destination);
  ~FileWriteLock();
  FileWriteLock(const FileWriteLock &) = delete;
  FileWriteLock &operator=(const FileWriteLock &) = delete;

private:
  friend class FileLease;
  enum class Naming { output, exact };
  FileWriteLock(const std::filesystem::path&, Naming);
  struct Private;
  std::unique_ptr<Private> p_;
};
/// Exclusive process lease for an explicitly named lock file. Acquisition is
/// non-blocking. The caller chooses its retry budget and serializes access.
/// Retiring a lease removes only the file it acquired, never a replacement.
class IIFILEPROVIDER_NATIVE_EXPORT FileLease final {
public:
  explicit FileLease(std::filesystem::path path) : path_(std::move(path)) {}
  FileLease(const FileLease&) = delete;
  FileLease& operator=(const FileLease&) = delete;
  [[nodiscard]] bool acquire();
  void release() noexcept { held_.reset(); }
  /// Borrow the exact lock path for diagnostics while the lease exists.
  [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }
  [[nodiscard]] bool owned() const noexcept { return bool(held_); }
  /// Meaningful only after a failed acquisition.
  [[nodiscard]] FileCode failure() const noexcept { return failure_; }
private:
  std::filesystem::path path_;
  std::unique_ptr<FileWriteLock> held_;
  FileCode failure_{FileCode::IoFailure};
};
IIFILEPROVIDER_NATIVE_EXPORT void writeCompatible(const std::filesystem::path &, std::string_view);
} // namespace iiFileProvider::native
