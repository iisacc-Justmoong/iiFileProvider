#pragma once

#include "FileCatalog.h"
#include "ObjectSource.h"

#include <cstddef>
#include <cstdint>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace iiFileProvider {

// Exact, credential-free output of FileAuthor::toJson or Authorship::dump.
// An empty document means unknown provenance, never "the importer is creator".
struct ObjectMetadata {
    std::string format;
    std::string payload;
    bool operator==(const ObjectMetadata &) const = default;
};

// Persistent attribution, never a login token or an authentication claim.
struct ObjectAuthor {
    std::string origin;
    std::string subject;
    std::string displayName;
    ObjectMetadata profile;
    bool operator==(const ObjectAuthor &) const = default;
};

struct ObjectRecord {
    std::string key;
    std::int64_t indexKey = 0;
    std::uint64_t version = 0;
    std::string path;
    std::string sha256;
    std::uint64_t size = 0;
    ObjectAuthor author;
    std::string sessionKey;
    std::int64_t recordedAtNs = 0;
    std::string operation;
    bool deleted = false;
    std::string parentValidationKey;
    std::string validationKey;
    ObjectMetadata authorship;
    std::string sourceStamp;
    std::uint32_t schemaVersion = 2;
};

struct ObjectWriteOptions {
    // Omission preserves existing authorship; explicit empty clears to unknown.
    std::optional<ObjectMetadata> authorship;
    std::string sourceStamp;
    std::stop_token cancellation;
};

struct ObjectImport {
    std::filesystem::path source;
    std::string logicalPath;
    ObjectWriteOptions options;
};

// Compact persistent traversal projection, atomically updated with each head.
// Full author documents and journal/payload are fetched on demand; whole-index
// scans neither join history nor copy those potentially large data.
struct ObjectIndexEntry {
    std::string key;
    std::int64_t indexKey=0;
    std::uint64_t version=0;
    std::string path;
    std::string sha256;
    std::uint64_t size=0;
    std::string validationKey;
    std::string sessionKey;
    bool deleted=false;
    std::string authorOrigin;
    std::string authorSubject;
    bool operator==(const ObjectIndexEntry &) const = default;
};

// A reversible binary diff. Hashes address immutable chunk bytes in the package.
// An empty hash denotes absence (insertion/deletion); offset is a byte offset.
struct ObjectChange {
    std::uint64_t offset = 0;
    std::string beforeHash;
    std::string afterHash;
    std::uint64_t beforeSize = 0;
    std::uint64_t afterSize = 0;
};

struct ObjectSession {
    std::string key;
    ObjectAuthor author;
    std::string device;
    std::string description;
    std::int64_t startedAtNs = 0;
    std::int64_t endedAtNs = 0;
};

// Immutable session context. Authentication credentials do not belong here.
struct ObjectSessionContext {
    std::string application, applicationVersion, project, document;
    std::map<std::string, std::string> attributes;
    bool operator==(const ObjectSessionContext &) const = default;
};
struct WorkSessionRecord {
    std::int64_t sequence = 0;
    ObjectSession session;
    ObjectSessionContext context;
};
struct ObjectSessionQuery {
    std::int64_t afterSequence = 0;
    std::size_t limit = 64;
    bool activeOnly = false;
};
struct ObjectJournalQuery {
    std::int64_t afterSequence = 0;
    std::size_t limit = 256;
    std::string objectKey, sessionKey;
};
// Compact projection; payload, author profiles and annotations are fetched only
// on demand. sequence is a persistent keyset cursor, not a wall-clock ordering.
struct ObjectJournalEntry {
    std::int64_t sequence = 0;
    std::string objectKey;
    std::uint64_t version = 0;
    std::string sessionKey;
    std::int64_t recordedAtNs = 0;
    std::string operation, path, sha256;
    std::uint64_t size = 0;
    bool deleted = false;
    std::string validationKey;
};
struct RawMetadata {
    std::string originalName;
    std::string mediaType = "application/octet-stream";
    FileMetadata annotations;
    bool operator==(const RawMetadata &) const = default;
};
struct RawEnvelope {
    ObjectRecord record;
    RawMetadata metadata;
};
struct ObjectDocument {
    ObjectRecord file; // Mutable working object with its own stable identity.
    RawEnvelope original; // Immutable original bytes; annotations may be revised.
};

// A caller pins the exact current head before proposing a path-occupant change.
// All three fields are required; a matching path alone is never authorization.
struct ObjectRevisionGuard {
    std::string key;
    std::uint64_t version = 0;
    std::string validationKey;
};

// Evidence that two independent object identities occupied the same logical
// path in this operation. It does not assert causation, derivation or identity.
struct ObjectReplacementEvent {
    std::int64_t sequence = 0;
    std::string path;
    std::string previousKey;
    std::uint64_t previousVersion = 0; // Published tombstone version.
    std::string previousValidationKey;
    std::string replacementKey;
    std::uint64_t replacementVersion = 0; // Initial working-object version.
    std::string replacementValidationKey;
    std::string sessionKey;
    std::string validationKey;
    bool operator==(const ObjectReplacementEvent &) const = default;
};

// The committed former head, independent successor and their evidence. Both
// immutable originals remain accessible by their respective working keys.
struct ObjectReplacement {
    ObjectRecord previous;
    ObjectDocument replacement;
    ObjectReplacementEvent event;
};
struct MetadataChange {
    std::string pointer; // JSON Pointer relative to the FileMetadata document.
    std::optional<std::string> beforeJson, afterJson; // Absence differs from null.
};

// Optional caller-owned observation data. Wait on change and re-read the
// fields; finished reports termination, not success. Byte counts describe
// database pages, not transport or validation progress.
struct ObjectSnapshotProgress {
    std::atomic<std::uint64_t> completedBytes{0}, totalBytes{0};
    std::atomic<std::uint64_t> change{0};
    std::atomic<bool> finished{false};
};
// Bounds, cancellation and progress storage belong to the caller. Progress,
// when supplied, must remain alive and exclusively assigned to this operation
// until snapshot() returns; atomic readers may observe it concurrently.
struct ObjectSnapshotOptions {
    std::uint64_t maximumBytes = 0;
    std::chrono::milliseconds timeout{0};
    std::stop_token cancellation;
    ObjectSnapshotProgress *progress = nullptr;
};

// Owns one private, standalone SQLite snapshot. Callers must close every reader
// of directory() before destroying this handle. It neither authenticates nor
// merges the snapshot. Destruction attempts to remove this operation's reserved
// SQLite filenames; unknown files prevent directory removal and are preserved.
// Cleanup is best effort and may leave the private directory after an I/O error.
class ObjectStoreSnapshot final {
public:
    ~ObjectStoreSnapshot();
    ObjectStoreSnapshot(ObjectStoreSnapshot &&) noexcept;
    ObjectStoreSnapshot &operator=(ObjectStoreSnapshot &&) noexcept;
    ObjectStoreSnapshot(const ObjectStoreSnapshot &) = delete;
    ObjectStoreSnapshot &operator=(const ObjectStoreSnapshot &) = delete;
    [[nodiscard]] const std::filesystem::path &directory() const;
    [[nodiscard]] std::uint64_t databaseBytes() const;
private:
    friend class ObjectStore;
    class Impl;
    explicit ObjectStoreSnapshot(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

// Qt-independent C++23 storage owner. The directory contains a transactional
// SQLite object package; the source tree remains an ordinary, unmodified tree.
// One instance serializes its connection. Separate instances support WAL readers.
class ObjectStore final {
public:
    enum class Access { ReadOnly, ReadWrite, Create };
    static constexpr std::size_t chunkBytes = 1024 * 1024;
    static constexpr std::size_t maximumBatchFiles = 256;
    static constexpr std::uint64_t maximumBatchBytes = 16ull * 1024 * 1024;
    static constexpr std::size_t maximumBatchMetadataBytes = 16 * 1024 * 1024;
    static constexpr int defaultWalAutoCheckpointPages = 1000;
    explicit ObjectStore(const std::filesystem::path &directory,
                         std::string containerKey, bool create = false);
    ObjectStore(const std::filesystem::path &directory, std::string containerKey,
                bool create, int walAutoCheckpointPages);
    // ReadOnly accepts schemas 3/4/5 and never migrates or configures writer
    // checkpoints. Journal/RAW/session-context APIs require schema >=4. A writer
    // migrates earlier packages transactionally, preserving legacy record hashes.
    ObjectStore(const std::filesystem::path &directory, std::string containerKey,
                Access access, int walAutoCheckpointPages = defaultWalAutoCheckpointPages);
    ~ObjectStore();
    ObjectStore(const ObjectStore &) = delete;
    ObjectStore &operator=(const ObjectStore &) = delete;

    ObjectSession beginSession(ObjectAuthor author, std::string device, std::string description);
    ObjectSession beginSession(ObjectAuthor author, std::string device, std::string description,
                               const ObjectSessionContext &context);
    void endSession(const std::string &sessionKey);
    ObjectSession session(const std::string &sessionKey) const;
    WorkSessionRecord workSession(const std::string &sessionKey) const;
    std::vector<WorkSessionRecord> sessions(const ObjectSessionQuery &query = {}) const;
    std::vector<ObjectJournalEntry> journal(const ObjectJournalQuery &query = {}) const;
    const std::filesystem::path &directory() const noexcept;
    const std::string &containerKey() const noexcept;
    Access access() const noexcept; // Create normalizes to ReadWrite capability.

    // Capture one committed SQLite read transaction, including WAL content,
    // into a unique private directory below an existing absolute staging path.
    // The caller supplies trusted staging and must not replace reserved names.
    // The size bound covers the resulting database, not transient SQLite files.
    // Other connections can continue writing; later commits do not enter the
    // captured view. No source object, identity, history or payload is changed.
    // A failed/cancelled capture returns no handle. Cleanup is best effort;
    // inaccessible owned files can remain for the caller to inspect.
    [[nodiscard]] ObjectStoreSnapshot snapshot(const std::filesystem::path &stagingDirectory,
                                                const ObjectSnapshotOptions &options) const;

    // Rebuild a captured, committed schema-4/5 package from its logical SQLite
    // contents. Deleted free-page bytes are not copied into the returned file;
    // retained records, tombstones and histories remain. If extension tables
    // exist, their values and row identities and the provider rowid-to-key
    // bindings they could reference must match; unverifiable or changed data
    // rejects the capture. Unknown virtual tables cannot be verified here.
    // This does not authenticate, transfer, merge, or validate every payload.
    // Physical and logical temporary databases can coexist and may require
    // additional SQLite workspace. Progress reports completion only after the
    // whole operation; cancellation and timeout are cooperative during SQLite.
    // The same trusted staging, lifetime and best-effort cleanup contract as
    // snapshot() applies. Legacy schema 3 and SQLite before 3.27 are rejected.
    [[nodiscard]] ObjectStoreSnapshot logicalSnapshot(const std::filesystem::path &stagingDirectory,
                                                       const ObjectSnapshotOptions &options) const;

    // Captures any original byte file, including camera RAW, without decoding or
    // changing it. Captured payload is immutable; only metadata/move/erase may
    // produce further revisions. extract() returns the original bytes.
    ObjectRecord wrapRaw(const std::filesystem::path &source, std::string logicalPath,
                         const RawMetadata &metadata, const std::string &sessionKey,
                         const ObjectWriteOptions &options = {});
    RawEnvelope rawEnvelope(const std::string &key, std::uint64_t version = 0) const;
    // Atomically capture an immutable RAW original and a mutable working object.
    // Both reference the same immutable chunks, without a second payload ingest.
    // The reserved .originals/<working-key> path retains the original after moves
    // and deletion. Consumers should use original() rather than that path.
    ObjectDocument importDocument(const std::filesystem::path &source, std::string logicalPath,
        const RawMetadata &metadata, const std::string &sessionKey,
        const ObjectWriteOptions &options = {});

    // Atomically retire one guarded live document and capture a distinct new
    // document at its path. The caller must independently establish that a
    // replacement is appropriate and coordinate any separate catalog. Source
    // identity is checked against a pinned snapshot and again before commit;
    // the filesystem and SQLite are not one global atomic transaction.
    ObjectReplacement replaceDocument(const std::filesystem::path &source, std::string logicalPath,
        const ObjectRevisionGuard &expectedPrevious, const ObjectSourceIdentity &expectedSource,
        const RawMetadata &metadata, const std::string &sessionKey, const ObjectWriteOptions &options = {});

    // Page only explicitly recorded path-occupant events. Legacy packages and
    // writes made through other APIs need not have such evidence. Each returned
    // event is checked against both object journals and its own validation key.
    std::vector<ObjectReplacementEvent> replacements(std::int64_t afterSequence = 0,
                                                       std::size_t limit = 64) const;

    // Find an explicitly recorded event by its new object's ID. Return no
    // event for older packages or unrelated IDs; reject inconsistent evidence.
    std::optional<ObjectReplacementEvent> replacementFor(const std::string &replacementKey) const;

    // Validate the referenced historical metadata and event linkage. With
    // payload=true also validate both originals and the two content revisions;
    // hashes detect inconsistency but do not authenticate an author or intent.
    bool validateReplacement(std::int64_t sequence, bool payload = false) const;
    RawEnvelope original(const std::string &documentKey) const;
    ObjectRecord reviseMetadata(const std::string &key, const FileMetadata &metadata,
                               std::uint64_t expectedVersion, const std::string &sessionKey);
    std::vector<MetadataChange> metadataDiff(const std::string &key, std::uint64_t version) const;

    ObjectRecord importFile(const std::filesystem::path &source, std::string logicalPath,
                            const std::string &sessionKey, const ObjectWriteOptions &options = {});
    // Small-file ingestion: at most 256 files / 16 MiB payload and 16 MiB
    // author/provenance JSON (including repeated actor profiles), one commit.
    // Bounded workers read payloads; the owning thread publishes in input order.
    // All records become visible together; any failure rolls back the batch.
    std::vector<ObjectRecord> importFiles(const std::vector<ObjectImport> &files,
                                          const std::string &sessionKey);
    ObjectRecord reviseFile(const std::string &key, const std::filesystem::path &source,
                            std::uint64_t expectedVersion, const std::string &sessionKey,
                            const ObjectWriteOptions &options = {});
    ObjectRecord move(const std::string &key, std::string logicalPath,
                      std::uint64_t expectedVersion, const std::string &sessionKey);
    // Rebind a caller-verified native relocation without rereading payload.
    // sourceStamp is caller metadata; it is not a content-verification proof.
    ObjectRecord move(const std::string &key, std::string logicalPath,
        std::uint64_t expectedVersion, const std::string &sessionKey, const ObjectWriteOptions &options);
    ObjectRecord erase(const std::string &key, std::uint64_t expectedVersion,
                       const std::string &sessionKey);
    /// Permanently remove a guarded tombstoned document and its original,
    /// retaining content blocks still referenced by any other object. This does
    /// not delete a native working file; callers coordinate that separately.
    void purgeDocument(const std::string &key, std::uint64_t expectedVersion,
                       std::stop_token cancellation = {});

    std::optional<ObjectRecord> lookup(const std::string &key) const;
    std::optional<ObjectRecord> lookupPath(const std::string &logicalPath) const;
    // Keyset pagination: no recursive filesystem scan and no OFFSET pagination.
    std::vector<ObjectRecord> scan(std::int64_t afterIndexKey = 0, std::size_t limit = 256,
                                  bool includeDeleted = false) const;
    std::vector<ObjectIndexEntry> index(std::int64_t afterIndexKey = 0, std::size_t limit = 1024,
                                       bool includeDeleted = false) const;
    std::vector<ObjectRecord> history(const std::string &key, std::uint64_t afterVersion = 0,
                                     std::size_t limit = 256) const;
    std::vector<ObjectChange> diff(const std::string &key, std::uint64_t version) const;
    // Schema/integrity evidence only; not a signature or authorization credential.
    bool validate(const std::string &key, std::uint64_t version, bool payload = true) const;
    // Exclusive creation: never overwrites an existing file or restores a tombstone.
    void extract(const std::string &key, std::uint64_t version,
                 const std::filesystem::path &destination) const;
    std::uint64_t count(bool includeDeleted = false) const;

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace iiFileProvider
