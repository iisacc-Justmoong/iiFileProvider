#include "TestWorkspace.h"
#include "ObjectStore.h"
#include "OntologyFileSystem.h"
#include <sqlite3.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>

using namespace iiFileProvider;
namespace fs = std::filesystem;

namespace {
void require(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}
void sql(sqlite3 *db, const char *statement) {
    char *message = nullptr;
    if (sqlite3_exec(db, statement, nullptr, nullptr, &message) != SQLITE_OK) {
        const std::string error = message ? message : "fixture SQL failed";
        sqlite3_free(message);
        throw std::runtime_error(error);
    }
}
using Database = std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)>;
Database openDatabase(const fs::path &path) {
    sqlite3 *raw = nullptr;
    const auto encoded = path.u8string();
    const auto status = sqlite3_open_v2(reinterpret_cast<const char *>(encoded.c_str()), &raw,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX, nullptr);
    Database db(raw, sqlite3_close_v2);
    require(status == SQLITE_OK, "cannot open synthetic database");
    sqlite3_busy_timeout(db.get(), 5000);
    return db;
}
void write(const fs::path &path, const std::string &data) {
    std::ofstream out(path, std::ios::binary);
    require(bool(out), "cannot open synthetic source");
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    require(bool(out), "cannot write synthetic source");
}
std::string read(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    require(bool(in), "cannot read synthetic file");
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
template<class F> void rejects(F work) {
    bool failed = false;
    try { work(); } catch (const std::exception &) { failed = true; }
    require(failed, "logical snapshot must reject this request");
}

// Model a legacy deletion without touching any external store. The deleted
// chunk is unreferenced, so its bytes are not part of any logical history.
void leaveDeletedBytes(const fs::path &database, const std::string &marker) {
    auto db = openDatabase(database);
    sql(db.get(), "PRAGMA secure_delete=OFF");
    sqlite3_stmt *raw = nullptr;
    require(sqlite3_prepare_v2(db.get(), "INSERT INTO chunks(sha256,data) VALUES('fixture-unreferenced',?)",
                               -1, &raw, nullptr) == SQLITE_OK, "cannot prepare fixture insert");
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement(raw, sqlite3_finalize);
    std::string bytes;
    for (int i = 0; i < 20000; ++i) bytes += marker;
    require(sqlite3_bind_blob(raw, 1, bytes.data(), static_cast<int>(bytes.size()), SQLITE_TRANSIENT) == SQLITE_OK,
            "cannot bind synthetic deleted content");
    require(sqlite3_step(raw) == SQLITE_DONE, "cannot insert synthetic deleted content");
    statement.reset();
    sql(db.get(), "DELETE FROM chunks WHERE sha256='fixture-unreferenced'");
}
}

int main() try {
    const auto root = provider_test::root(OBJECT_TEST_DIRECTORY) / ("object-logical-snapshot-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    require(fs::create_directory(root), "cannot create fixture root");
    const auto staging = root / "staging";
    require(fs::create_directory(staging), "cannot create staging");
    write(staging / "unrelated", "preserve");
    write(root / "original", "live original payload");
    write(root / "updated", "live revised payload");
    const std::string marker = "SYNTHETIC-UNALLOCATED-ONLY-8f2c691d3e7a4b1f";
    {
        ObjectStore writer(root / "source", "logical-fixture", ObjectStore::Access::Create, 0);
        const auto session = writer.beginSession({"local:test", "owner", "Owner"}, "device", "logical snapshot");
        RawMetadata raw; raw.originalName = "original";
        const auto document = writer.importDocument(root / "original", "Files/live", raw, session.key);
        const auto revised = writer.reviseFile(document.file.key, root / "updated", document.file.version, session.key);
        OntologyFileSystem graph(writer);
        const auto subject = OntologyResource::entity("fixture:logical-subject");
        const OntologyProperty property{"fixture:label", "Label", OntologyValueKind::Text, {}, {}, true, false};
        const auto revision = graph.apply({property, OntologyEntity{"fixture:logical-subject", "Subject", {}},
            OntologyAssertion{subject, property.key, OntologyValue::text("live fact"), true}}, 0, session.key);
        leaveDeletedBytes(root / "source/objects.sqlite3", marker);

        ObjectSnapshotOptions options;
        options.maximumBytes = 64ull * 1024 * 1024;
        options.timeout = std::chrono::seconds(30);
        {
            auto physical = writer.snapshot(staging, options);
            require(read(physical.directory() / "objects.sqlite3").find(marker) != std::string::npos,
                    "fixture must retain deleted bytes in the physical backup");
        }
        ObjectSnapshotProgress progress; options.progress = &progress;
        fs::path logicalPath;
        std::uint64_t sourceVersionAfterCapture = 0;
        {
            auto logical = writer.logicalSnapshot(staging, options);
            logicalPath = logical.directory();
            require(progress.finished.load(std::memory_order_acquire), "logical snapshot must report completion");
            require(logical.databaseBytes() > 0 && logical.databaseBytes() <= options.maximumBytes,
                    "logical snapshot size must be bounded");
            require(read(logicalPath / "objects.sqlite3").find(marker) == std::string::npos,
                    "logical snapshot must exclude unallocated deleted bytes");
            require(!fs::exists(logicalPath / "objects.sqlite3-wal") && !fs::exists(logicalPath / "objects.sqlite3-shm"),
                    "logical snapshot must be standalone");
            sourceVersionAfterCapture = writer.reviseFile(document.file.key, root / "original", revised.version, session.key).version;
            require(sourceVersionAfterCapture == revised.version + 1, "source must remain writable after capture");
            ObjectStore captured(logicalPath, "logical-fixture", ObjectStore::Access::ReadOnly);
            OntologyFileSystem capturedGraph(captured);
            const auto current = captured.lookup(document.file.key);
            require(current && current->version == revised.version && captured.validate(current->key, current->version, true),
                    "logical snapshot must preserve the live history and payload");
            require(captured.history(current->key).size() == 2 && capturedGraph.revision() == revision,
                    "logical snapshot must preserve object and ontology revisions");
            const auto facts = capturedGraph.statements(subject);
            require(facts.size() == 1 && facts.front().value == OntologyValue::text("live fact"),
                    "logical snapshot must preserve committed semantic facts");
            captured.extract(document.file.key, document.file.version, root / "captured-first");
            captured.extract(document.file.key, revised.version, root / "captured-revised");
            captured.extract(document.original.record.key, 1, root / "captured-original");
            require(read(root / "captured-first") == "live original payload" &&
                    read(root / "captured-revised") == "live revised payload" &&
                    read(root / "captured-original") == "live original payload",
                    "logical snapshot must preserve both revisions and the original");
            write(logicalPath / "unrelated", "not owned");
        }
        require(fs::is_directory(logicalPath) && read(logicalPath / "unrelated") == "not owned",
                "logical snapshot cleanup must preserve unrelated files");
        require(!fs::exists(logicalPath / "objects.sqlite3"), "logical snapshot must remove its own database");
        fs::remove(logicalPath / "unrelated"); fs::remove(logicalPath);
        std::stop_source cancelled; cancelled.request_stop();
        ObjectSnapshotProgress cancelledProgress;
        auto invalid = options; invalid.progress = &cancelledProgress; invalid.cancellation = cancelled.get_token();
        rejects([&] { (void)writer.logicalSnapshot(staging, invalid); });
        require(cancelledProgress.finished.load(std::memory_order_acquire), "cancelled snapshot must notify completion");
        invalid.cancellation = {}; invalid.maximumBytes = 1;
        rejects([&] { (void)writer.logicalSnapshot(staging, invalid); });
        require(writer.lookup(document.file.key)->version == sourceVersionAfterCapture &&
                writer.validate(document.file.key, sourceVersionAfterCapture, true),
                "rejected logical snapshots must preserve the source");
        require(read(staging / "unrelated") == "preserve", "staging neighbor must be preserved");
        for (const auto &entry : fs::directory_iterator(staging))
            require(!entry.path().filename().string().starts_with(".iiobject-snapshot-"),
                    "failed logical snapshots must remove owned workspaces");
    }
    {
        ObjectStore legacy(root / "legacy", "legacy-fixture", ObjectStore::Access::Create);
    }
    {
        auto db = openDatabase(root / "legacy/objects.sqlite3");
        sql(db.get(), "PRAGMA user_version=3");
    }
    {
        ObjectStore legacy(root / "legacy", "legacy-fixture", ObjectStore::Access::ReadOnly);
        ObjectSnapshotOptions options; options.maximumBytes = 16ull * 1024 * 1024; options.timeout = std::chrono::seconds(10);
        rejects([&] { (void)legacy.logicalSnapshot(staging, options); });
    }
    ObjectRecord schemaFourRecord;
    {
        ObjectStore legacy(root / "legacy-four", "legacy-four-fixture", ObjectStore::Access::Create);
        const auto session = legacy.beginSession({"local:test", "owner", "Owner"}, "device", "schema four");
        RawMetadata raw; raw.originalName = "original";
        schemaFourRecord = legacy.wrapRaw(root / "original", "Files/raw", raw, session.key);
    }
    {
        auto db = openDatabase(root / "legacy-four/objects.sqlite3");
        sql(db.get(), "DROP TABLE ontology_directory_properties; DROP TABLE ontology_directories; "
            "DROP TABLE ontology_journal; DROP TABLE ontology_commits; DROP TABLE ontology_statements; "
            "DROP TABLE ontology_types; DROP TABLE ontology_nodes; DROP TABLE ontology_properties; "
            "DROP TABLE ontology_parents; DROP TABLE ontology_classes; DROP TABLE ontology_state; "
            "DROP INDEX ontology_file_object; PRAGMA user_version=4;");
    }
    {
        ObjectStore legacy(root / "legacy-four", "legacy-four-fixture", ObjectStore::Access::ReadOnly);
        ObjectSnapshotOptions options; options.maximumBytes = 16ull * 1024 * 1024; options.timeout = std::chrono::seconds(10);
        auto logical = legacy.logicalSnapshot(staging, options);
        ObjectStore captured(logical.directory(), "legacy-four-fixture", ObjectStore::Access::ReadOnly);
        require(captured.validate(schemaFourRecord.key, 1, true) && captured.journal().size() == 1,
                "schema 4 logical snapshot must preserve RAW payload and materialized journal");
    }
    fs::remove_all(root);
    std::cout << "Logical object snapshot excludes unallocated bytes and preserves live history\n";
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n'; return 1;
}
