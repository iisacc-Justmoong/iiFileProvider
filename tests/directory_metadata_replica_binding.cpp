#include "DirectoryMetadataIndex.h"
#include "TestWorkspace.h"
#include <iiFileProviderNative.h>
#include <iiFileProviderPresentation.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#ifndef IISDK_IMPORT_IIFILEPROVIDER_REPLICA_BINDING
#error "Replica binding consumers must receive the provider capability marker"
#endif

namespace fs = std::filesystem;
using iiFileProvider::DirectoryMetadataIndex;
using iiFileProvider::ReplicaMetadataProof;

/// A failed assertion must terminate the isolated contract test.
static void check(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
/// Rejection preserves evidence instead of silently adopting a conflicting file.
template<class F> static void rejects(F work) {
    bool rejected = false;
    try { work(); } catch (const std::exception &) { rejected = true; }
    check(rejected, "operation should have been rejected");
}
/// Fixture writes deliberately bypass the metadata API.
static void writeFile(const fs::path &path, const std::string &value) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc); out << value;
    check(bool(out), "fixture write failed");
}
/// Read exact bytes so the test observes preservation rather than JSON equivalence.
static std::string readFile(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

int main(int argc, char **argv) try {
    const auto base = provider_test::root(argc > 1 ? fs::path(argv[1]) : fs::current_path());
    const auto root = base / ("replica-binding-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto host = root / "host", client = root / "client";
    fs::create_directories(host / "Files"); fs::create_directories(client / "Files");
    const std::string asset = "Files/report.txt", payload = "original classified payload";
    writeFile(host / asset, payload); writeFile(client / asset, payload);
    std::string document, hostIdentity;
    {
        DirectoryMetadataIndex source(host, DirectoryMetadataIndex::Access::Create);
        document = source.observeAsset(asset); hostIdentity = source.inspectAsset(asset).identity;
    }
    const auto companion = client / "Files/report.txt.iisacc.json";
    writeFile(companion, document);
    ReplicaMetadataProof proof{std::string(64, 'a'), "host-peer", "container-id", "authority-id",
        std::string(64, '1'), std::string(64, '2'), iiFileProvider::native::sha256(payload),
        iiFileProvider::native::sha256(document), payload.size(), document.size()};
    DirectoryMetadataIndex receiver(client, DirectoryMetadataIndex::Access::Create);
    rejects([&] { (void)receiver.read(asset); });
    auto wrong = proof; wrong.assetHash = std::string(64, '0');
    rejects([&] { receiver.acceptReplicaBinding(asset, wrong); });
    wrong = proof; wrong.documentHash = std::string(64, '0');
    rejects([&] { receiver.acceptReplicaBinding(asset, wrong); });
    wrong = proof; ++wrong.assetSize;
    rejects([&] { receiver.acceptReplicaBinding(asset, wrong); });
    std::stop_source cancelled; cancelled.request_stop();
    rejects([&] { receiver.acceptReplicaBinding(asset, proof, cancelled.get_token()); });
    check(!receiver.contains(asset) && readFile(companion) == document && readFile(client / asset) == payload,
          "rejected proof modified the files or index");
    receiver.acceptReplicaBinding(asset, proof);
    receiver.acceptReplicaBinding(asset, proof);
#ifndef _WIN32
    const auto bindingDirectory = client / ".iisacc-file-provider/replica-bindings";
    const auto bindingFile = bindingDirectory / (iiFileProvider::native::sha256(asset) + ".json");
    const auto publicPermissions = fs::perms::group_all | fs::perms::others_all;
    check((fs::status(bindingDirectory).permissions() & publicPermissions) == fs::perms::none &&
          (fs::status(bindingFile).permissions() & publicPermissions) == fs::perms::none,
          "local binding exposed account or host identifiers to other users");
    const auto heldBinding = bindingDirectory / "held-binding.tmp";
    fs::rename(bindingFile, heldBinding); fs::create_symlink(heldBinding, bindingFile);
    rejects([&] { (void)receiver.read(asset); });
    fs::remove(bindingFile); fs::rename(heldBinding, bindingFile);
#endif
    check(receiver.read(asset) == document && receiver.contains(asset), "verified replica was not readable");
    const auto state = receiver.inspectAsset(asset);
    check(!state.identity.empty() && state.identity != hostIdentity, "fixture did not have a distinct local identity");
    check(receiver.currentHash(asset) == proof.assetHash, "verified current digest was not preserved");
    (void)iiFileProvider::native::Presentation::prepare(client / asset);
    check(receiver.read(asset) == document, "provider-owned preview invalidated the verified owner");
    check(receiver.currentHash(asset) == proof.assetHash, "provider-owned preview invalidated the verified hash");
    receiver.acceptReplicaBinding(asset, proof);
    const auto chunk = receiver.readAsset(asset, 0, payload.size());
    check(std::string(reinterpret_cast<const char *>(chunk.bytes.data()), chunk.bytes.size()) == payload,
          "verified replica returned different bytes");
    check(readFile(companion) == document, "replica binding rewrote the shared document");
    wrong = proof; wrong.accountScope = std::string(64, 'b');
    rejects([&] { receiver.acceptReplicaBinding(asset, wrong); });
    wrong = proof; wrong.authority = "other-authority";
    rejects([&] { receiver.acceptReplicaBinding(asset, wrong); });
    rejects([&] { receiver.put(asset, document + " ", document); });
    rejects([&] { (void)receiver.erase(asset, document); });
    rejects([&] { (void)receiver.indexAsset(asset); });
    check(receiver.read(asset) == document && readFile(client / asset) == payload,
          "a rejected remote mutation damaged its files");
    {
        DirectoryMetadataIndex reopened(client, DirectoryMetadataIndex::Access::ReadOnly);
        check(reopened.inspectAsset(asset).identity == state.identity,
              "metadata-only inspection lost the same native file after preview");
        rejects([&] { (void)reopened.currentHash(asset); });
        check(reopened.read(asset) == document, "binding was not durable across reopen");
        check(reopened.currentHash(asset) == proof.assetHash, "reopened binding lost its verified digest");
    }
    writeFile(companion, document + " ");
    rejects([&] { (void)receiver.read(asset); });
    rejects([&] { (void)receiver.inspectAsset(asset); });
    writeFile(companion, document);
    check(receiver.read(asset) == document, "restoring the exact verified document did not restore the binding");
    const auto originalModified = fs::last_write_time(client / asset);
    writeFile(client / asset, std::string(payload.size(), 'x'));
    fs::last_write_time(client / asset, originalModified);
    // Even a fresh, internally valid preview must never replace the authenticated
    // complete-file digest when the actual asset was externally modified.
    (void)iiFileProvider::native::Presentation::prepare(client / asset);
    rejects([&] { (void)receiver.read(asset); });
    rejects([&] { (void)receiver.currentHash(asset); });
    writeFile(client / asset, payload);
    rejects([&] { (void)receiver.read(asset); });
    fs::rename(client / asset, client / "Files/held-original.txt");
    writeFile(client / asset, "unrelated replacement");
    rejects([&] { (void)receiver.read(asset); });
    rejects([&] { (void)receiver.readAsset(asset); });
    check(readFile(client / "Files/held-original.txt") == payload && readFile(companion) == document,
          "replacement mismatch modified the original or its classification");
    std::cout << "replica metadata binding contract passed\n";
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n'; return 1;
}
