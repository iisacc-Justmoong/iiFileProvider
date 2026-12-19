#include "TestWorkspace.h"
#include "ObjectStore.h"
#include <sqlite3.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

using namespace iiFileProvider;
namespace fs = std::filesystem;

namespace {
void require(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}
using Database = std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)>;

// Only synthetic fixture databases are opened; each connection is closed
// before the snapshot owner is destroyed.
Database open(const fs::path &path, int flags) {
    sqlite3 *connection = nullptr;
    const auto name = path.u8string();
    const auto status = sqlite3_open_v2(reinterpret_cast<const char *>(name.c_str()), &connection,
                                         flags | SQLITE_OPEN_FULLMUTEX, nullptr);
    Database result(connection, sqlite3_close_v2);
    require(status == SQLITE_OK, "cannot open fixture database");
    sqlite3_busy_timeout(connection, 5000);
    return result;
}
void execute(sqlite3 *db, const char *sql) {
    char *error = nullptr;
    const auto status = sqlite3_exec(db, sql, nullptr, nullptr, &error);
    const std::string message = error ? error : "fixture SQL failed";
    sqlite3_free(error);
    if (status != SQLITE_OK) throw std::runtime_error(message);
}
std::vector<std::string> rows(sqlite3 *db, const char *sql) {
    sqlite3_stmt *statement = nullptr;
    require(sqlite3_prepare_v2(db, sql, -1, &statement, nullptr) == SQLITE_OK, "cannot query fixture rows");
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> guard(statement, sqlite3_finalize);
    std::vector<std::string> result;
    for (;;) {
        const auto status = sqlite3_step(statement);
        if (status == SQLITE_DONE) return result;
        require(status == SQLITE_ROW, "cannot read fixture rows");
        std::string value;
        for (int i = 0; i < sqlite3_column_count(statement); ++i) {
            if (i) value += '|';
            const auto *text = sqlite3_column_text(statement, i);
            if (text) value.append(reinterpret_cast<const char *>(text), sqlite3_column_bytes(statement, i));
        }
        result.push_back(std::move(value));
    }
}
}

int main() try {
    const auto root = provider_test::root(OBJECT_TEST_DIRECTORY) / ("object-logical-extensions-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    require(fs::create_directory(root), "cannot create fixture root");
    struct Cleanup { fs::path root; ~Cleanup() { std::error_code error; fs::remove_all(root, error); } } cleanup{root};
    const auto staging = root / "staging";
    require(fs::create_directory(staging), "cannot create staging");
    { std::ofstream source(root / "asset", std::ios::binary); source << "fixture payload"; require(bool(source), "cannot write fixture"); }

    ObjectStore store(root / "store", "extension-fixture", ObjectStore::Access::Create);
    const auto session = store.beginSession({"local:test", "owner", "Owner"}, "fixture", "extension snapshot");
    const auto object = store.importFile(root / "asset", "files/asset", session.key);
    {
        auto db = open(root / "store/objects.sqlite3", SQLITE_OPEN_READWRITE);
        execute(db.get(), "CREATE TABLE custom_keyed(id TEXT PRIMARY KEY, value BLOB) WITHOUT ROWID;"
                          "INSERT INTO custom_keyed VALUES('alpha',x'000102'),('beta',x'ff00');");
    }
    ObjectSnapshotOptions options;
    options.maximumBytes = 32ull * 1024 * 1024;
    options.timeout = std::chrono::seconds(30);
    int preserved = 0, rejected = 0;
    {
        auto snapshot = store.logicalSnapshot(staging, options);
        auto db = open(snapshot.directory() / "objects.sqlite3", SQLITE_OPEN_READONLY);
        require(rows(db.get(), "SELECT id,hex(value) FROM custom_keyed ORDER BY id") ==
                    std::vector<std::string>{"alpha|000102", "beta|FF00"},
                "WITHOUT ROWID extension records must survive logical capture");
    }
    {
        auto db = open(root / "store/objects.sqlite3", SQLITE_OPEN_READWRITE);
        // An extension can refer to a provider-owned rowid even when every
        // extension table has an explicit, stable primary key.
        execute(db.get(), "INSERT INTO sessions(rowid,session_key,origin,subject,name,device,description,started,ended,profile_format,profile) "
                          "VALUES(19,'fixture-extra-session','local:test','other','','fixture','',1,0,'','');"
                          "INSERT INTO custom_keyed VALUES('session-row',x'3139');");
    }
    {
        std::optional<ObjectStoreSnapshot> captured;
        std::string error;
        try { captured.emplace(store.logicalSnapshot(staging, options)); }
        catch (const std::exception &exception) { error = exception.what(); }
        if (captured) {
            ++preserved;
            auto db = open(captured->directory() / "objects.sqlite3", SQLITE_OPEN_READONLY);
            require(rows(db.get(), "SELECT rowid,session_key FROM sessions WHERE session_key='fixture-extra-session'") ==
                        std::vector<std::string>{"19|fixture-extra-session"},
                    "a successful snapshot must preserve provider rowids referenced by extensions");
        } else {
            ++rejected;
            if (error != "object logical snapshot extension data changed") std::cerr << "provider-rowid capture: " << error << '\n';
            require(error == "object logical snapshot extension data changed", "unsafe provider rowid copy must fail explicitly");
        }
    }
    {
        auto db = open(root / "store/objects.sqlite3", SQLITE_OPEN_READWRITE);
        execute(db.get(), "DELETE FROM custom_keyed WHERE id='session-row';"
                          "DELETE FROM sessions WHERE session_key='fixture-extra-session';");
    }
    {
        auto db = open(root / "store/objects.sqlite3", SQLITE_OPEN_READWRITE);
        // The declared rowid column shadows one alias; _rowid_ is the actual
        // sparse native row identity. Embedded quotes exercise SQL identifiers.
        execute(db.get(), "CREATE TABLE \"extra\"\"values\"(rowid TEXT NOT NULL, value BLOB);"
                          "INSERT INTO \"extra\"\"values\"(_rowid_,rowid,value) "
                          "VALUES(4,'first',x'0001'),(19,'second',x'fffe');");
    }
    std::optional<ObjectStoreSnapshot> snapshot;
    std::string captureError;
    try { snapshot.emplace(store.logicalSnapshot(staging, options)); }
    catch (const std::exception &error) { captureError = error.what(); }
    if (snapshot) {
        ++preserved;
        auto db = open(snapshot->directory() / "objects.sqlite3", SQLITE_OPEN_READONLY);
        require(rows(db.get(), "SELECT _rowid_,rowid,hex(value) FROM \"extra\"\"values\" ORDER BY _rowid_") ==
                    std::vector<std::string>{"4|first|0001", "19|second|FFFE"},
                "a successful logical snapshot must preserve extension row identities and values");
    } else {
        ++rejected;
        if (captureError != "object logical snapshot extension data changed") std::cerr << "extension capture: " << captureError << '\n';
        require(captureError == "object logical snapshot extension data changed",
                "an unsafe extension copy must fail explicitly");
    }
    {
        auto db = open(root / "store/objects.sqlite3", SQLITE_OPEN_READONLY);
        require(rows(db.get(), "SELECT _rowid_,rowid,hex(value) FROM \"extra\"\"values\" ORDER BY _rowid_") ==
                    std::vector<std::string>{"4|first|0001", "19|second|FFFE"},
                "logical capture must not modify source extension data");
    }
    require(store.validate(object.key, object.version, true), "logical capture must preserve source object history");
    {
        ObjectStore opaque(root / "opaque", "opaque-fixture", ObjectStore::Access::Create);
        {
            auto db = open(root / "opaque/objects.sqlite3", SQLITE_OPEN_READWRITE);
            execute(db.get(), "CREATE TABLE opaque_ids(rowid TEXT,_rowid_ TEXT,oid TEXT);"
                              "INSERT INTO opaque_ids VALUES('one','two','three');");
        }
        std::string error;
        try { (void)opaque.logicalSnapshot(staging, options); }
        catch (const std::exception &exception) { error = exception.what(); }
        if (error != "object logical snapshot extension identity cannot be verified") std::cerr << "opaque capture: " << error << '\n';
        require(error == "object logical snapshot extension identity cannot be verified",
                "a table hiding every native rowid alias must not be assumed safe");
        auto db = open(root / "opaque/objects.sqlite3", SQLITE_OPEN_READONLY);
        require(rows(db.get(), "SELECT rowid,_rowid_,oid FROM opaque_ids") ==
                    std::vector<std::string>{"one|two|three"},
                "an unverifiable extension must leave its source unchanged");
    }
    {
        ObjectStore external(root / "virtual", "virtual-fixture", ObjectStore::Access::Create);
        bool available = false;
        {
            auto db = open(root / "virtual/objects.sqlite3", SQLITE_OPEN_READWRITE);
            char *error = nullptr;
            const auto status = sqlite3_exec(db.get(), "CREATE VIRTUAL TABLE extra_search USING fts5(content);", nullptr, nullptr, &error);
            const std::string message = error ? error : "";
            sqlite3_free(error);
            if (status == SQLITE_OK) { execute(db.get(), "INSERT INTO extra_search VALUES('fixture');"); available = true; }
            else require(message.find("no such module") != std::string::npos, "cannot create virtual fixture");
        }
        if (available) {
            std::string error;
            try { (void)external.logicalSnapshot(staging, options); }
            catch (const std::exception &exception) { error = exception.what(); }
            if (error != "object logical snapshot extension identity cannot be verified") std::cerr << "virtual capture: " << error << '\n';
            require(error == "object logical snapshot extension identity cannot be verified",
                    "an unknown virtual table must not be assumed completely captured");
        }
    }
    std::cout << "Logical snapshot extension checks: preserved=" << preserved << " rejected=" << rejected << '\n';
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n'; return 1;
}
