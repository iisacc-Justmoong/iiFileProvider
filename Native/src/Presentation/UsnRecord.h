#pragma once
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

namespace iiFileProvider::native::detail {
// Decode the fixed USN field of a single FSCTL_READ_FILE_USN_DATA reply.
// The caller owns the returned bytes for this call; no external resource or
// mutable state is accessed. The documented V2/V3 records are little-endian.
// Unknown versions, truncated records and nonpositive sequences have no
// usable token, allowing the caller to retain its timestamp fallback.
[[nodiscard]] inline std::optional<std::int64_t> readFileUsn(std::span<const unsigned char> bytes) noexcept {
    if(bytes.size()<8)return std::nullopt;
    const auto number=[&](std::size_t offset,unsigned count) {
        std::uint64_t result=0;
        for(unsigned i=0;i<count;++i)result|=std::uint64_t(bytes[offset+i])<<(8*i);
        return result;
    };
    const auto length=number(0,4),version=number(4,2);
    const std::size_t fixed=version==2 ? 60 : version==3 ? 76 : 0;
    const std::size_t offset=version==2 ? 24 : 40;
    if(!fixed || length<fixed || length>bytes.size())return std::nullopt;
    const auto sequence=number(offset,8);
    if(!sequence || sequence>static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        return std::nullopt;
    return static_cast<std::int64_t>(sequence);
}
}
