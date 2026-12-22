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

/// One committed metadata document, ordered by its owner's revision. The
/// document contains metadata only; no native file contents are retained.
struct DirectoryMetadataRevision final {
    std::uint64_t revision = 0;
    std::string path;
    std::string document;
};

/// Completed changes from one bounded scan of caller-selected directories.
/// A failure is reported as an exception; changes already committed for other
/// files remain valid and the caller may retry the remaining work.
struct DirectoryMetadataReconciliation final {
    std::size_t removed = 0;
    std::size_t relocated = 0;
};

/// Exact metadata evidence for one temporarily detached file. The caller owns
/// both strings and must keep them until the surrounding operation is resolved.
struct DirectoryMetadataErasure final {
    std::string asset;
    std::string expected;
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

/// Evidence that an upper-layer authenticated protocol has already bound a
/// committed asset and document to one host, account scope, and container.
/// These strings are not credentials or a signature; the caller must verify
/// the authenticated authority, the journal revisions, and absence of pending
/// local changes before presenting them to a DirectoryMetadataIndex.
struct ReplicaMetadataProof final {
    std::string accountScope, hostPeer, container, authority;
    std::string assetRevision, documentRevision, assetHash, documentHash;
    std::uint64_t assetSize = 0, documentSize = 0;
};

/// One request to the local replica-edit journal. Stage requires an exact
/// previous confirmed document or previously staged document. Acknowledge
/// requires the exact currently confirmed document and preserves the archived
/// history. None of the actions authenticates the remote account or host.
struct ReplicaEditRequest final {
    enum class Action { Stage, Inspect, Page, Acknowledge };
    Action action = Action::Inspect;
    std::string asset, document, expected, cursor;
    std::size_t limit = 128;
};

/// A bounded journal response. A found draft is always returned for recovery;
/// applicable and base are set only when the current local files still match
/// the authenticated binding. acknowledged confirms a matching archive or
/// idempotent retry. Page cursors are opaque and not snapshots.
struct ReplicaEditResult final {
    bool found = false;
    bool applicable = false;
    std::string asset, document, confirmedDocument;
    std::optional<ReplicaMetadataProof> base;
    std::vector<std::string> assets;
    std::optional<std::string> next;
    bool acknowledged = false;
};

/// A host's caller-authenticated metadata proposal. operation and context are
/// opaque SHA-256 identifiers; they are consistency keys, not credentials.
/// Prepare requires exact prior and proposed documents and the caller's prior
/// native observation. Complete requires a durable host-journal receipt.
struct HostMetadataEditRequest final {
    enum class Action { Prepare, Inspect, Publish, Complete, Abort };
    Action action = Action::Inspect;
    std::string asset, operation, context, expected, document, receipt;
    DirectoryAssetState original;
};

/// An interrupted or conflicting operation retains both documents. Completed
/// and Aborted describe archived evidence; the caller authenticates authority
/// and verifies the external host journal before requesting completion.
struct HostMetadataEditResult final {
    enum class Phase { Absent, Prepared, Published, Completed, Aborted, Conflict };
    Phase phase = Phase::Absent;
    std::string expected, document, receipt;
};

/// A caller-authenticated replacement of one already-bound replica document.
/// The accepted proof must describe the same host and original asset. Operation
/// is a consistency identifier and does not itself authenticate the caller.
struct ReplicaRebindRequest final {
    enum class Action { Prepare, Inspect, Publish, Bind, Finalize, Complete, Abort };
    Action action = Action::Inspect;
    std::string asset, operation, document;
    ReplicaMetadataProof accepted;
};

/// A rebind retains the prior document and proof through interruption. Published
/// remains unavailable to ordinary reads until the new binding is verified.
struct ReplicaRebindResult final {
    enum class Phase { Absent, Prepared, Published, Bound, Completed, Aborted, Conflict };
    Phase phase = Phase::Absent;
    std::string previousDocument, document, documentIdentity;
    std::optional<ReplicaMetadataProof> previous, accepted;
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
    /// Register an already authenticated, committed replica pair as read-only.
    /// The caller owns authentication, accepted revision checks, and transfer
    /// coordination. This method independently hashes the resident original
    /// and document, rechecks their local identity, and stores only a private
    /// local binding. It never changes the replicated metadata document.
    /// Existing local owners, conflicting bindings, incomplete transfers and
    /// redirected or changing files fail without adopting their contents.
    void acceptReplicaBinding(const std::string &relativeAsset, const ReplicaMetadataProof &proof,
                              std::stop_token cancellation = {});
    /// Advance a bound, unchanged replica to a newly authenticated host
    /// document. The caller verifies the host journal and supplies the exact
    /// previous proof/document; the index verifies both local payloads and
    /// preserves the previous private binding for interrupted retries.
    /// No account authentication or remote commit is performed here.
    void advanceReplicaBinding(const std::string &relativeAsset,const ReplicaMetadataProof &previous,
                               const std::string &previousDocument,const ReplicaMetadataProof &accepted,
                               std::stop_token cancellation = {});
    /// Stage, inspect, page, or acknowledge local replica metadata edits. A
    /// stage never changes the original, confirmed document, or host binding;
    /// acknowledgement archives a head only after verified local rebinding.
    /// The caller authenticates the host and must not present a staged edit
    /// as an acknowledged remote revision. Mutations serialize through the
    /// provider writer lease; read-only indexes reject them.
    [[nodiscard]] ReplicaEditResult replicaEdit(const ReplicaEditRequest &request);
    /// Prepare, inspect, conditionally publish, complete, or abort one host
    /// metadata edit. Pending operations block ordinary metadata access. The
    /// caller owns authentication, journal ordering, recovery and concurrency
    /// with components that bypass this index. Unsupported atomic exchange
    /// fails closed and preserves the proposal and prior document.
    [[nodiscard]] HostMetadataEditResult hostMetadataEdit(const HostMetadataEditRequest &request);
    /// Validate a proposed host document against its exact prior owner and
    /// revision without opening files, authenticating a caller, or writing an
    /// intent. Invalid documents or changed ownership throw an exception.
    static void validateHostMetadataEdit(const std::string &relativeAsset,const std::string &expected,
                                         const std::string &document);
    /// Preserve, conditionally install and rebind one host-confirmed replica
    /// document. Bind hashes the original without holding the writer lease and
    /// retains the access barrier; Finalize releases that barrier only while
    /// the verified native state is unchanged. Complete combines both steps.
    /// The caller authenticates the host and journal; local evidence is
    /// retained on interruption, conflict and unsupported file systems.
    [[nodiscard]] ReplicaRebindResult replicaRebind(const ReplicaRebindRequest &request,
                                                    std::stop_token cancellation = {});
    /// Report whether the exact asset address has an active host intent,
    /// including interrupted or conflicting intents. This is not account
    /// authentication or a replacement for the caller's coordination lock.
    [[nodiscard]] bool hostMetadataEditPending(const std::string &relativeAsset) const;
    /// Report any active host intent in a direct root without opening an
    /// index. Root-wide gating avoids aliases on case-insensitive or Unicode
    /// normalizing filesystems. Unknown entries also count as pending.
    [[nodiscard]] static bool hostMetadataEditsPending(const std::filesystem::path &root);
    /// Report whether this exact address has a private replica ownership record
    /// without opening or creating an index. This is only a conservative
    /// routing hint: the caller must still authenticate and revalidate it.
    /// Malformed or redirected records are errors, not an absent binding.
    [[nodiscard]] static bool replicaBindingPresentAt(const std::filesystem::path &root,
                                                       const std::string &relativeAsset);
    /// Hash one requested resident file with a bounded streaming buffer and
    /// publish the digest with its adjacent metadata. SQLite stores only the
    /// metadata address. Cancellation or a changed file publishes no digest.
    [[nodiscard]] std::string indexAsset(const std::string &relativeAsset,
                                         std::stop_token cancellation = {});
    /// Return the stored SHA-256 only when its observed native state still
    /// matches the current file. This metadata check does not read its bytes.
    /// After a replica's preview changes native state, read() must first
    /// complete revalidation; otherwise this method reports an error.
    [[nodiscard]] std::optional<std::string> currentHash(const std::string &relativeAsset) const;
    /// After a native move within this root, move or update the associated
    /// document and path only if the expected document and file identity match.
    /// A separate filesystem/SQLite crash can require later reconciliation.
    [[nodiscard]] std::string relocateAsset(const std::string &previousAsset,
        const std::string &currentAsset,const std::string &expected);
    /// Return the indexed local metadata bytes, or no value if not indexed.
    /// Missing, redirected, invalid, or wrongly owned documents are errors.
    /// Read an indexed document. If an already verified replica has a current
    /// preview but a changed native state, stream and verify the complete asset
    /// before returning; this can take time proportional to the file's size.
    /// The index mutex is released during streaming and all evidence is checked
    /// again before an instance-local observation is retained. No files are
    /// changed, and a changed or redirected pair is rejected.
    [[nodiscard]] std::optional<std::string> read(const std::string &relativeAsset) const;
    /// Check only the path index; this neither opens nor validates a document.
    [[nodiscard]] bool contains(const std::string &relativeAsset) const;
    /// List only relative metadata addresses in deterministic order, never JSON.
    [[nodiscard]] std::vector<std::string> paths() const;
    /// Page through addresses without opening metadata documents or payloads.
    /// Restart after a directory/index change; the cursor is not a snapshot.
    [[nodiscard]] DirectoryMetadataPage pathsPage(const std::string &after = {},std::size_t limit = 256) const;
    /// Read a bounded page of the selected file's committed metadata history.
    /// Existing indexes begin retaining history when first changed after this
    /// capability is installed; unavailable earlier revisions are not invented.
    /// The current owner is revalidated, and no native payload is retained.
    [[nodiscard]] std::vector<DirectoryMetadataRevision> history(const std::string &relativeAsset,
        std::uint64_t afterRevision = 0, std::size_t limit = 256) const;
    /// Reconcile missing indexed assets within complete, direct relative roots.
    /// A unique native identity and matching document reconnect a move; an
    /// absent owner and its exact metadata are removed only after a full scan.
    /// The caller supplies authority, coordinates other storage layers, and
    /// must not use this operation on an independently writable replica.
    /// Pending edits, redirected paths, ambiguity and incomplete scans fail
    /// closed. Non-cooperating external writers are not globally serialized.
    [[nodiscard]] DirectoryMetadataReconciliation reconcileMissing(
        const std::vector<std::string> &relativeRoots, std::stop_token cancellation = {});
    /// Inspect a selected indexed asset's native identity and size without
    /// opening its payload. A changed/redirected metadata document is rejected.
    /// A reported native state does not certify the current content digest;
    /// a changed replica must be revalidated by read() before consuming it.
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
    /// Temporarily detach a verified document while retaining its full metadata
    /// history. A caller can restore the same document with put() if its native
    /// file operation fails. This never removes the asset or another owner.
    bool prepareErasure(const std::string &relativeAsset, const std::string &expected);
    /// After all selected native assets and documents have disappeared, remove
    /// their retained metadata histories in one SQLite transaction. Conflicts,
    /// active edits, replicas and reappearing assets fail without partial purge.
    /// This method never removes a native file and does not authenticate callers.
    void finalizeErasures(const std::vector<DirectoryMetadataErasure> &entries);

private:
    /// Shared compare-and-remove implementation; the caller selects whether a
    /// later coordinated finalization must retain the metadata history.
    bool eraseImpl(const std::string &relativeAsset,const std::string &expected,bool retainHistory);
    /// Internal continuation permits only the exact retained rebind intent;
    /// public callers cannot bypass the active-operation barrier.
    void advanceReplicaBindingImpl(const std::string &relativeAsset,const ReplicaMetadataProof &previous,
                                   const std::string &previousDocument,const ReplicaMetadataProof &accepted,
                                   std::stop_token cancellation,const std::string &rebindOperation);
    class Impl;
    std::unique_ptr<Impl> d;
};

} // namespace iiFileProvider
