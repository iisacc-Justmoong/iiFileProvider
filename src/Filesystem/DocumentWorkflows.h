#pragma once

#include "iiFileProviderNativeExport.h"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace iiFileProvider::native {

/// A value-owned diagnostic. An empty code and message accompany success; a
/// failed operation has a stable machine-readable code and descriptive message.
struct DocumentResult {
    bool ok = false;
    std::string code;
    std::string message;
};

/// A checked destination description. No file is opened by constructing it.
struct NamedDestinationResult : DocumentResult {
    std::filesystem::path path;
    std::string format;
    bool overwrite = false;
};

/// Validates an application-selected save destination without file I/O.
/// Calls are independent and thread-safe; directory must be absolute and
/// normalized, and name is one portable filename component, not a path.
class IIFILEPROVIDER_NATIVE_EXPORT NamedSaveDestination final {
public:
    /// Returns checked caller-supplied naming and overwrite policy as values;
    /// no path is created and no external state is accessed or retained.
    [[nodiscard]] NamedDestinationResult execute(const std::filesystem::path& directory,
        std::string_view name, std::string_view format, bool overwrite) const;
};

/// Validates an application-selected export destination without file I/O.
/// This distinct type prevents a caller from confusing save and export intent.
class IIFILEPROVIDER_NATIVE_EXPORT NamedExportDestination final {
public:
    /// Returns checked export naming and overwrite policy without opening a
    /// file or interpreting the requested output format.
    [[nodiscard]] NamedDestinationResult execute(const std::filesystem::path& directory,
        std::string_view name, std::string_view format, bool overwrite) const;
};

/// Lock mode for a caller-provided regular lock file. Locks coordinate only
/// participants using the same file; they do not lock a document's contents.
/// All modes are nonblocking so an orchestration layer can schedule retries.
enum class DocumentLock { Shared, Exclusive };
/// A lease has one execution entry point for acquisition and explicit release.
enum class DocumentLeaseAction { Acquire, Release };

/// All resources are explicit and owned by the caller. A bookmark contains an
/// Apple security-scoped bookmark whose resolved path must equal document. An
/// inputDescriptor, Android content URI or Windows FutureAccessList token is
/// an alternative to a path; document must then be empty. Android receives the
/// current thread's JNIEnv and a borrowed ContentResolver jobject for the call.
/// Windows requires a borrowed IStorageItemAccessList ABI pointer and an
/// app-initialized COM worker thread for token retrieval.
/// lockFile is an existing regular file shared by participating clients.
struct DocumentLeaseRequest {
    std::filesystem::path document;
    std::filesystem::path lockFile;
    DocumentLock lock = DocumentLock::Shared;
    std::vector<std::byte> bookmark;
    int inputDescriptor = -1;
    std::string androidUri, windowsToken, androidMode;
    void* androidEnvironment = nullptr;
    void* androidResolver = nullptr;
    void* windowsAccessList = nullptr;
    bool writeAccess = false;
    DocumentLeaseAction action = DocumentLeaseAction::Acquire;
    /// Optional UTF-8 failure to relay through Android's reliable close channel.
    std::string releaseError;
    /// After EOF, explicitly request Android provider peer-error inspection.
    bool releaseCheckPeer = false;
};

/// The descriptor is borrowed from the live lease and must not be closed by
/// the caller. It becomes invalid when the lease is destroyed. Duplicating a
/// descriptor shares its underlying file offset with the original descriptor.
struct DocumentLeaseResult : DocumentResult { int descriptor = -1; };

/// A successful acquisition pins the lock and optional OS grant until this
/// object's destruction. Execute with Release to observe close/unlock failures;
/// destruction is a no-throw fallback and cannot return diagnostics. Each
/// instance is single-use after success; failed acquisitions can be retried.
/// No callbacks or background threads are used. The caller serializes use.
class IIFILEPROVIDER_NATIVE_EXPORT ScopedDocumentAccessLease final {
public:
    /// Creates an inactive lease without touching external resources.
    ScopedDocumentAccessLease();
    /// Releases the held lock and balances any successful OS security grant.
    ~ScopedDocumentAccessLease();
    ScopedDocumentAccessLease(const ScopedDocumentAccessLease&) = delete;
    ScopedDocumentAccessLease& operator=(const ScopedDocumentAccessLease&) = delete;
    /// Acquires both resources, or explicitly releases them and reports close
    /// errors. A failed acquisition leaves neither resource held.
    [[nodiscard]] DocumentLeaseResult execute(const DocumentLeaseRequest& request);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/// Write outcome; bytesWritten remains meaningful even when a write fails.
struct StreamedWriteResult : DocumentResult { std::uint64_t bytesWritten = 0; };

/// Writes one caller-owned chunk to an explicitly supplied file or pipe
/// descriptor. The descriptor remains open and owned by the caller; its current
/// offset advances. It does not flush, close, or publish. Calls on one descriptor
/// must be externally serialized. A failure can follow a partial write.
class IIFILEPROVIDER_NATIVE_EXPORT StreamedFilePublication final {
public:
    /// Writes all possible bytes and reports the count even on failure; the
    /// borrowed descriptor and byte span remain owned by their caller.
    [[nodiscard]] StreamedWriteResult execute(int descriptor, std::span<const std::byte> bytes) const;
};

/// Atomically publishes a completed regular staging file to an absolute path.
/// The caller flushes and closes its writer first and grants authority over both
/// paths. No cross-filesystem copy fallback or preview operation occurs. Failure
/// preserves the stage; callers coordinate replacement and any directory sync.
class IIFILEPROVIDER_NATIVE_EXPORT AtomicOutputCommit final {
public:
    /// Attempts a single same-filesystem publication and reports conflicts or
    /// errors. It never owns, deletes, or retries a failed stage.
    [[nodiscard]] DocumentResult execute(const std::filesystem::path& stage,
        const std::filesystem::path& destination, bool overwrite) const;
};

/// A bounded snapshot; a hash mismatch is a failed result but retains the
/// observed size and digest for diagnostics. A successful observation does not
/// lock the path or ensure it cannot be changed immediately afterward.
struct LinkedAssetProbeResult : DocumentResult {
    std::uint64_t size = 0;
    std::string sha256;
    bool matches = false;
};

/// Reads an explicit regular file using bounded memory and calculates SHA-256.
/// The final path component must not be a symlink. Concurrent modifications
/// detected through size or timestamp are reported, not silently accepted.
class IIFILEPROVIDER_NATIVE_EXPORT LinkedAssetFileProbe final {
public:
    /// Hashes at most maximumBytes and optionally compares a caller-provided
    /// lowercase SHA-256; neither the file nor its metadata is modified.
    [[nodiscard]] LinkedAssetProbeResult execute(const std::filesystem::path& path,
        std::uint64_t maximumBytes, std::optional<std::string> expectedSha256 = {}) const;
};

/// Selects one externally orchestrated preset read or write.
enum class PresetAction { Read, Write };
/// Selects exact opaque bytes or the integrity-checked common version 1 format.
enum class PresetEncoding { Raw, Versioned };

/// Complete preset request. Write requires a distinct, absent stage path and
/// writes at most maximumBytes of caller-owned bytes. Raw reads take name and
/// format from this request; versioned reads recover them from the envelope.
struct PresetRequest {
    PresetAction action = PresetAction::Read;
    PresetEncoding encoding = PresetEncoding::Raw;
    std::filesystem::path path, stage;
    std::string name, format;
    std::vector<std::byte> bytes;
    std::uint64_t maximumBytes = 0;
    bool overwrite = false;
};

/// On success contains the exact payload and metadata. Failure never returns
/// partially decoded content as a successful preset.
struct PresetResult : DocumentResult {
    std::string name, format;
    std::vector<std::byte> bytes;
};

/// Reads or atomically writes an explicitly located preset. Version 1 wraps
/// arbitrary payload bytes in an integrity-checked metadata envelope. A write
/// owns only the newly created stage and removes it on failure; it never creates
/// parent directories. External orchestration supplies lock and concurrency.
class IIFILEPROVIDER_NATIVE_EXPORT PresetFileStore final {
public:
    /// Executes the request with its explicit byte bound and paths. Failures
    /// return diagnostics; the destination remains unchanged before commit.
    [[nodiscard]] PresetResult execute(const PresetRequest& request) const;
};
} // namespace iiFileProvider::native
