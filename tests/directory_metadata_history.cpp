#include "DirectoryMetadataIndex.h"
#include "TestWorkspace.h"
#include <nlohmann/json.hpp>
#include <sqlite3.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
using iiFileProvider::DirectoryMetadataIndex;

/// Assert externally visible metadata behavior in an isolated resource root.
static void require(bool value, const char *message) {
    if (!value) throw std::runtime_error(message);
}

/// Create a fixture file independently of the provider under test.
static void write(const fs::path &path, const std::string &bytes) {
    std::ofstream output(path, std::ios::binary);
    output << bytes;
    require(bool(output), "could not create fixture");
}

/// Metadata history contains committed documents, never the native payload.
int main(int argc, char **argv) try {
    const auto base = provider_test::root(argc > 1 ? fs::path(argv[1]) : fs::current_path());
    const auto root = base / ("metadata-history-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "files");
    const std::string payload = "UNIQUE_ORIGINAL_BYTES_NOT_METADATA_6e3ab4c9";
    write(root / "files/first.bin", payload);
    {
        DirectoryMetadataIndex index(root, DirectoryMetadataIndex::Access::Create);
        const auto first = index.observeAsset("files/first.bin");
        auto updated = nlohmann::json::parse(first);
        updated["revision"] = 2;
        updated["metadata"]["title"] = "changed metadata";
        const auto second = updated.dump();
        index.put("files/first.bin", second, first);
        const auto history = index.history("files/first.bin");
        require(history.size() == 2 && history[0].document == first && history[1].document == second,
                "metadata revisions were not retained in order");
        const auto next = index.history("files/first.bin", 1, 1);
        require(next.size() == 1 && next.front().document == second,
                "metadata history cursor did not advance");
        bool rejected = false;
        try { index.put("files/first.bin", second, first); } catch (const std::exception &) { rejected = true; }
        require(rejected && index.history("files/first.bin").size() == 2,
                "a conflicting write changed history");
        fs::rename(root / "files/first.bin", root / "files/moved.bin");
        const auto moved = index.relocateAsset("files/first.bin", "files/moved.bin", second);
        const auto movedHistory = index.history("files/moved.bin");
        require(movedHistory.size() == 3 && movedHistory.back().document == moved,
                "a verified move lost metadata history");
    }
    const auto historyDb = root / ".iisacc-file-provider/metadata-history.sqlite3";
    require(fs::is_regular_file(historyDb), "metadata history database was not created");
    {
        std::ifstream input(historyDb, std::ios::binary);
        const std::string bytes{std::istreambuf_iterator<char>(input), {}};
        require(bytes.find(payload) == std::string::npos, "history stored native file bytes");
    }
    {
        DirectoryMetadataIndex index(root, DirectoryMetadataIndex::Access::ReadWrite);
        require(index.history("files/moved.bin").size() == 3, "reopening lost metadata history");
        const auto current = index.read("files/moved.bin");
        require(current && index.prepareErasure("files/moved.bin", *current), "metadata preparation failed");
        bool rejected=false;
        try {index.finalizeErasures({{"files/moved.bin",*current}});} catch(const std::exception &) {rejected=true;}
        require(rejected && fs::is_regular_file(root / "files/moved.bin"),
                "history was finalized while its native asset still existed");
        index.put("files/moved.bin",*current);
        require(index.history("files/moved.bin").size()==3,
                "rolling back a failed native deletion lost metadata history");
        require(index.prepareErasure("files/moved.bin", *current),"metadata preparation retry failed");
        fs::remove(root / "files/moved.bin");
        index.finalizeErasures({{"files/moved.bin",*current}});
        require(!index.contains("files/moved.bin"),"final deletion retained the indexed path");
        write(root / "files/a.txt","first asset");write(root / "files/b.txt","second asset");
        const auto a=index.observeAsset("files/a.txt"),b=index.observeAsset("files/b.txt");
        require(index.prepareErasure("files/a.txt",a) && index.prepareErasure("files/b.txt",b),
                "group metadata preparation failed");
        fs::rename(root / "files/a.txt",root / "files/staged-a.txt");
        rejected=false;
        try {index.finalizeErasures({{"files/a.txt",a},{"files/b.txt",b}});} catch(const std::exception &) {rejected=true;}
        require(rejected,"group finalized while one asset remained");
        fs::rename(root / "files/staged-a.txt",root / "files/a.txt");
        index.put("files/a.txt",a);index.put("files/b.txt",b);
        require(index.history("files/a.txt").size()==1 && index.history("files/b.txt").size()==1,
                "a failed group finalization removed part of the history");
        require(index.erase("files/a.txt",a) && index.erase("files/b.txt",b),"fixture metadata cleanup failed");
    }
    sqlite3 *db = nullptr;
    const auto filename = historyDb.u8string();
    require(sqlite3_open_v2(reinterpret_cast<const char *>(filename.c_str()), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK,
            "history database could not be inspected");
    sqlite3_stmt *query = nullptr;
    require(sqlite3_prepare_v2(db, "SELECT count(*) FROM versions", -1, &query, nullptr) == SQLITE_OK &&
                sqlite3_step(query) == SQLITE_ROW && sqlite3_column_int64(query, 0) == 0,
            "metadata removal retained the deleted asset's history");
    sqlite3_finalize(query);
    sqlite3_close(db);
    fs::remove_all(root);
    std::cout << "Metadata-only revision history and deletion verified\n";
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
