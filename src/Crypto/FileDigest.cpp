#include "FileDigest.h"
#include "Sha256_p.h"
#include <iiFileProviderNative.h>
#include <algorithm>

namespace iiFileProvider::native {
struct Digest::State { detail::Sha256 hash; };
Digest::Digest() : state_(std::make_unique<State>()) {}
Digest::~Digest() = default;
void Digest::update(std::string_view bytes) {
    state_->hash.update(std::as_bytes(std::span(bytes)));
}
std::string Digest::hex() const { return state_->hash.hexDigest(); }

std::string sha256File(const std::filesystem::path& path, std::stop_token stop) {
    return sha256FileChecked(path,[stop]{return stop.stop_requested();});
}
std::string sha256FileChecked(const std::filesystem::path& path,const std::function<bool()>& cancelled) {
    if ((cancelled && cancelled())) throw FileError("File digest cancelled");
    auto input = File::openRead(path);
    detail::Sha256 hash;
    std::array<char, 65536> buffer{};
    auto remaining = input->size();
    while (remaining) {
        if ((cancelled && cancelled())) throw FileError("File digest cancelled");
        const auto count = input->read(buffer.data(), std::min<std::uint64_t>(remaining, buffer.size()));
        if (count <= 0) throw FileError("Unexpected end of file during digest");
        hash.update(std::as_bytes(std::span(buffer.data(), static_cast<std::size_t>(count))));
        remaining -= static_cast<std::uint64_t>(count);
    }
    if ((cancelled && cancelled()) || input->read(buffer.data(), 1) != 0)
        throw FileError("File digest interrupted or length changed");
    return hash.hexDigest();
}
}
