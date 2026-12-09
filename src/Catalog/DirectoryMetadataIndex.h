#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace iiFileProvider {

/// One bounded page of metadata addresses. The optional cursor is meaningful
/// only until the caller observes a change to the directory or index.
struct DirectoryMetadataPage final {
    std::vector<std::string> paths;
    std::optional<std::string> next;
};

/// Metadata-only observation of one current native file. The identity and
/// version are opaque local tokens; neither is a content hash or credential.
struct DirectoryAssetState final {
    std::string identity;
    std::string contentVersion;
    std::uint64_t size = 0;
};

/// A bounded range read directly from a current native file. The version is an
/// opaque native identity/state token, not a checksum or historical revision.
struct DirectoryAssetRange final {
    std::vector<std::byte> bytes;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    std::string identity;
    std::string contentVersion;
    bool eof = false;
};

/// Owns a path-only SQLite index for metadata documents beside native files.
/// The JSON document is the authority; its corresponding payload is not copied.
/// Independent writers coordinate using a provider-owned filesystem lease.
class DirectoryMetadataIndex final {
public:
    /// Controls whether an existing index is read, edited, or explicitly created.
    enum class Access { ReadOnly, ReadWrite, Create };
    /// Open a direct, absolute root. Create does not adopt an unknown database.
    explicit DirectoryMetadataIndex(const std::filesystem::path &root, Access access = Access::ReadOnly);
    /// Close this instance's SQLite connection after in-flight calls finish.
    ~DirectoryMetadataIndex();
    DirectoryMetadataIndex(const DirectoryMetadataIndex &) = delete;
    DirectoryMetadataIndex &operator=(const DirectoryMetadataIndex &) = delete;

    /// Publish one schema-1 document next to an existing file or project package.
    /// An update requires the exact previously read bytes; omission only permits
    /// exclusive creation or an idempotent repeat of the same document.
    void put(const std::string &relativeAsset, const std::string &document,
             const std::optional<std::string> &expected = {});
    /// Register one requested resident file with a fresh identity-bound local
    /// document. Repeated observations preserve that document; an unverified
    /// existing document or a different native file is a conflict.
    [[nodiscard]] std::string observeAsset(const std::string &relativeAsset);
    /// Hash one requested resident file with a bounded streaming buffer and
    /// publish the digest with its adjacent metadata. SQLite stores only the
    /// metadata address. Cancellation or a changed file publishes no digest.
    [[nodiscard]] std::string indexAsset(const std::string &relativeAsset,
                                         std::stop_token cancellation = {});
    /// Return the stored SHA-256 only when its observed native state still
    /// matches the current file. This metadata check does not read its bytes.
    [[nodiscard]] std::optional<std::string> currentHash(const std::string &relativeAsset) const;
    /// After a native move within this root, move or update the associated
    /// document and path only if the expected document and file identity match.
    /// A separate filesystem/SQLite crash can require later reconciliation.
    [[nodiscard]] std::string relocateAsset(const std::string &previousAsset,
        const std::string &currentAsset,const std::string &expected);
    /// Return the indexed local metadata bytes, or no value if not indexed.
    /// Missing, redirected, invalid, or wrongly owned documents are errors.
    [[nodiscard]] std::optional<std::string> read(const std::string &relativeAsset) const;
    /// Check only the path index; this neither opens nor validates a document.
    [[nodiscard]] bool contains(const std::string &relativeAsset) const;
    /// List only relative metadata addresses in deterministic order, never JSON.
    [[nodiscard]] std::vector<std::string> paths() const;
    /// Page through addresses without opening metadata documents or payloads.
    /// Restart after a directory/index change; the cursor is not a snapshot.
    [[nodiscard]] DirectoryMetadataPage pathsPage(const std::string &after = {},std::size_t limit = 256) const;
    /// Inspect a selected indexed asset's native identity and size without
    /// opening its payload. A changed/redirected metadata document is rejected.
    [[nodiscard]] DirectoryAssetState inspectAsset(const std::string &relativeAsset) const;
    /// After a caller-controlled atomic replacement, inspect the new resident
    /// state without accepting it as the old owner. The caller must have read
    /// and verified expected before replacing and hold its own operation lock.
    [[nodiscard]] DirectoryAssetState inspectReplacement(const std::string &relativeAsset,
                                                          const std::string &expected) const;
    /// Rebind only the exact expected metadata document to the exact candidate
    /// state observed after that explicit replacement; clear its old digest.
    /// This does not prove who performed the replacement or read file payloads.
    [[nodiscard]] std::string rebindReplacement(const std::string &relativeAsset,
        const std::string &expected,const DirectoryAssetState &candidate);
    /// Read at most 1 MiB from the current indexed asset on demand. A supplied
    /// version must still match; changed or redirected files are rejected.
    [[nodiscard]] DirectoryAssetRange readAsset(const std::string &relativeAsset,
        std::uint64_t offset = 0,std::size_t maximumBytes = 256 * 1024,
        const std::string &expectedContentVersion = {}) const;
    /// Remove the indexed metadata document only when its bytes match expected.
    /// This never removes the original file; absent metadata is an idempotent no-op.
    bool erase(const std::string &relativeAsset, const std::string &expected);

private:
    class Impl;
    std::unique_ptr<Impl> d;
};

} // namespace iiFileProvider
