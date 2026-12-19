#include "TestWorkspace.h"
#include "ObjectStore.h"
#include "OntologyFileSystem.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <stdexcept>

using namespace iiFileProvider;
namespace fs = std::filesystem;

namespace {
void require(bool value, const char *message) {
    if (!value) throw std::runtime_error(message);
}
template<class F> void rejects(F work) {
    bool failed = false;
    try { work(); } catch (const std::exception &) { failed = true; }
    require(failed, "operation must reject invalid or cancelled snapshots");
}
void write(const fs::path &path, const std::string &data) {
    std::ofstream file(path, std::ios::binary);
    require(bool(file), "cannot open synthetic payload");
    file.write(data.data(), static_cast<std::streamsize>(data.size()));
    require(bool(file), "cannot write synthetic payload");
}
std::string read(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    require(bool(file), "cannot read synthetic payload");
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
}

int main() try {
    const auto root = provider_test::root(OBJECT_TEST_DIRECTORY) / ("object-consistent-snapshot-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    require(fs::create_directory(root), "cannot create fixture");
    const auto staging = root / "staging";
    require(fs::create_directory(staging), "cannot create staging");
    write(staging / "unrelated", "retain me");
    std::string original;
    for (int i = 0; i < 8; ++i) original.append(1024 * 1024, static_cast<char>('a' + i));
    original.append(127, 'z');
    const std::string updated(700123, 'z');
    write(root / "original", original); write(root / "updated", updated);

    {
    ObjectStore writer(root / "source", "snapshot-fixture", ObjectStore::Access::Create, 0);
    const auto session = writer.beginSession({"local:test", "editor", "Editor"}, "device", "snapshot");
    RawMetadata raw; raw.originalName = "original";
    const auto document = writer.importDocument(root / "original", "Files/original", raw, session.key);
    OntologyFileSystem graph(writer);
    const auto subject = OntologyResource::entity("fixture:subject");
    const OntologyProperty property{"fixture:label", "Label", OntologyValueKind::Text, {}, {}, true, false};
    const auto revision = graph.apply({property, OntologyEntity{"fixture:subject", "Subject", {}},
        OntologyAssertion{subject, property.key, OntologyValue::text("before"), true}}, 0, session.key);
    require(revision == 1, "initial ontology revision");

    ObjectStore other(root / "source", "snapshot-fixture", ObjectStore::Access::ReadWrite, 0);
    OntologyFileSystem otherGraph(other);
    require(fs::exists(root / "source/objects.sqlite3-wal") && fs::file_size(root / "source/objects.sqlite3-wal") > 0,
        "committed source must include an uncheckpointed WAL");
    ObjectSnapshotOptions options;
    options.maximumBytes = 64ull * 1024 * 1024;
    options.timeout = std::chrono::seconds(30);
    ObjectSnapshotProgress progress; options.progress = &progress;
    fs::path capturedPath;
    {
        auto pending = std::async(std::launch::async, [&] { return writer.snapshot(staging, options); });
        while (!progress.completedBytes.load(std::memory_order_acquire) &&
               pending.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready) {}
        if (!progress.completedBytes.load(std::memory_order_acquire)) (void)pending.get();
        require(progress.completedBytes.load() > 0 && progress.totalBytes.load() > 0,
            "capture must publish an initial copy step before the other writer");
        const auto revised = other.reviseFile(document.file.key, root / "updated", document.file.version, session.key);
        require(revised.version == 2, "subsequent revision");
        require(otherGraph.apply({OntologyAssertion{subject, property.key, OntologyValue::text("before"), false},
            OntologyAssertion{subject, property.key, OntologyValue::text("after"), true}}, revision, session.key) == 2,
            "subsequent ontology update");
        const bool commitsBeforeCaptureReturned = pending.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready;
        const auto copiedAtCommit = progress.completedBytes.load(std::memory_order_acquire);
        const auto totalAtCommit = progress.totalBytes.load(std::memory_order_acquire);
        auto snapshot = pending.get();
        require(progress.finished.load(std::memory_order_acquire) && progress.change.load() > 0,
            "snapshot termination must be observable without a callback");
        std::cout << "subsequent commits before capture returned: " << commitsBeforeCaptureReturned << '\n';
        std::cout << "copy bytes when subsequent commits finished: " << copiedAtCommit << '/' << totalAtCommit << '\n';
        capturedPath = snapshot.directory();
        require(fs::is_directory(capturedPath), "captured package must exist");
        require(snapshot.databaseBytes() > 1024 * 1024 && snapshot.databaseBytes() <= options.maximumBytes,
            "bounded snapshot size");
        require(!fs::exists(capturedPath / "objects.sqlite3-wal") && !fs::exists(capturedPath / "objects.sqlite3-shm"),
            "captured package must not depend on live WAL sidecars");
        {
            ObjectStore captured(capturedPath, "snapshot-fixture", ObjectStore::Access::ReadOnly);
            OntologyFileSystem capturedGraph(captured);
            require(captured.lookup(document.file.key)->version == 1 && captured.validate(document.file.key, 1),
                "captured object history must precede concurrent commit");
            require(captured.history(document.file.key).size() == 1 && capturedGraph.revision() == revision,
                "object history and ontology must share one transaction");
            const auto facts = capturedGraph.statements(subject);
            require(facts.size() == 1 && facts.front().value == OntologyValue::text("before"),
                "captured semantic fact must precede concurrent commit");
            captured.extract(document.file.key, 1, root / "captured-file");
            captured.extract(document.original.record.key, 1, root / "captured-original");
            require(read(root / "captured-file") == original && read(root / "captured-original") == original,
                "captured payloads and immutable original must remain valid");
        }
        require(other.lookup(document.file.key)->version == 2 && otherGraph.revision() == 2,
            "snapshot must not block or undo the other committed writer");
        write(capturedPath / "unrelated", "not owned by snapshot");
    }
    require(fs::is_directory(capturedPath) && read(capturedPath / "unrelated") == "not owned by snapshot",
        "cleanup must not remove an unrelated file");
    require(!fs::exists(capturedPath / "objects.sqlite3"), "owned database must be removed");
    fs::remove(capturedPath / "unrelated"); fs::remove(capturedPath);
    require(read(staging / "unrelated") == "retain me", "other staging contents must remain");

    ObjectSnapshotOptions limited; limited.maximumBytes = 1; limited.timeout = std::chrono::seconds(1);
    rejects([&] { (void)writer.snapshot(staging, limited); });
    std::stop_source cancelled; cancelled.request_stop();
    ObjectSnapshotProgress earlyProgress; limited.progress = &earlyProgress;
    limited.maximumBytes = 64ull * 1024 * 1024; limited.cancellation = cancelled.get_token();
    rejects([&] { (void)writer.snapshot(staging, limited); });
    require(earlyProgress.finished.load(std::memory_order_acquire) && earlyProgress.change.load() > 0,
        "early failure must wake a progress observer");
    std::stop_source during;
    ObjectSnapshotProgress midProgress;
    limited.timeout = std::chrono::seconds(30); limited.cancellation = during.get_token();
    limited.progress = &midProgress;
    auto interrupted = std::async(std::launch::async, [&] { return writer.snapshot(staging, limited); });
    while (!midProgress.completedBytes.load(std::memory_order_acquire) &&
           interrupted.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready) {}
    require(midProgress.completedBytes.load() > 0, "capture must report progress before a cancellation request");
    const auto copiedAtCancel = midProgress.completedBytes.load(std::memory_order_acquire);
    const auto totalAtCancel = midProgress.totalBytes.load(std::memory_order_acquire);
    during.request_stop();
    bool stoppedDuringCopy = false;
    try { auto completed = interrupted.get(); }
    catch (const std::exception &error) {
        require(std::string(error.what()).find("cancelled") != std::string::npos, "unexpected capture failure");
        stoppedDuringCopy = true;
    }
    require(midProgress.finished.load(std::memory_order_acquire), "cancelled or completed capture must notify termination");
    std::cout << "cancellation observed during capture: " << stoppedDuringCopy << '\n';
    std::cout << "copy bytes when cancellation requested: " << copiedAtCancel << '/' << totalAtCancel << '\n';
    for (const auto &entry : fs::directory_iterator(staging))
        require(!entry.path().filename().string().starts_with(".iiobject-snapshot-"),
            "failed capture must remove its own temporary directory");
    {
        ObjectStore readOnly(root / "source", "snapshot-fixture", ObjectStore::Access::ReadOnly);
        ObjectSnapshotOptions readOptions; readOptions.maximumBytes = 64ull * 1024 * 1024;
        readOptions.timeout = std::chrono::seconds(30);
        auto readSnapshot = readOnly.snapshot(staging, readOptions);
        ObjectStore captured(readSnapshot.directory(), "snapshot-fixture", ObjectStore::Access::ReadOnly);
        require(captured.lookup(document.file.key)->version == 2 && captured.validate(document.file.key, 2),
            "read-only source must capture its committed current version");
    }
    require(other.lookup(document.file.key)->version == 2 && otherGraph.revision() == 2,
        "rejected captures must preserve source state");
    require(read(staging / "unrelated") == "retain me", "rejected captures must preserve unrelated staging contents");
    }
    fs::remove_all(root);
    std::cout << "Object, history, WAL and ontology snapshot consistency verified\n";
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n'; return 1;
}
