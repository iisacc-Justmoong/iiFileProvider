#pragma once
#include <iiFileProviderNativeExport.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <string_view>
#include <stop_token>
#include <string>

namespace iiFileProvider::native {
/// Append bytes from one ordered inventory without retaining the files.
/// Each digest belongs to a single writer. Observing the hex fingerprint
/// does not finish the stream or change the next update.
class IIFILEPROVIDER_NATIVE_EXPORT Digest final {
    struct State;
    std::unique_ptr<State> state_;
public:
    Digest();
    ~Digest();
    Digest(const Digest&) = delete;
    Digest& operator=(const Digest&) = delete;
    void update(std::string_view bytes);
    [[nodiscard]] std::string hex() const;
};
/// Hash the exact length of one open file through a fixed-size buffer. The
/// caller supplies read authority and cancellation. Interrupted or incomplete
/// reads throw FileError and never return the digest of a prefix.
[[nodiscard]] IIFILEPROVIDER_NATIVE_EXPORT std::string sha256File(
    const std::filesystem::path& path, std::stop_token stop = {});
/// A caller-owned cancellation probe may integrate a non-token event loop.
/// It runs on the calling thread at every read boundary and is never stored.
[[nodiscard]] IIFILEPROVIDER_NATIVE_EXPORT std::string sha256FileChecked(
    const std::filesystem::path& path,const std::function<bool()>& cancelled);
}
