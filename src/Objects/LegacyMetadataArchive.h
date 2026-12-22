#pragma once

#include <cstdint>
#include <filesystem>
#include <stop_token>
#include <string>

namespace iiFileProvider {

/// Counts for a completed, independently verified metadata projection.
/// The archive contains legacy table values and chunk digests/sizes, never
/// chunk payloads. The caller owns both source and destination lifetimes.
struct LegacyMetadataArchiveResult final {
    std::uint64_t tables = 0;
    std::uint64_t rows = 0;
    std::uint64_t chunks = 0;
};

/// Build a metadata-only representation of a quiescent legacy ObjectStore.
/// The source must be an absolute, direct, schema-5 SQLite file with no
/// pending WAL; the destination must be a new file under a direct existing
/// parent. No source file is modified or deleted. The caller must stop old
/// writers independently: this operation cannot detect idle old connections.
/// A failure or cancellation never declares the output complete; an output
/// file left behind belongs to the caller's private staging area.
class LegacyMetadataArchive final {
public:
    [[nodiscard]] static LegacyMetadataArchiveResult create(
        const std::filesystem::path &sourceDatabase,
        const std::filesystem::path &destinationDatabase,
        const std::string &expectedContainer,
        const std::string &sourceLabel,
        std::stop_token cancellation = {});
};

} // namespace iiFileProvider
