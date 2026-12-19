#include <sqlite3.h>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

// Each instance owns its connection for the full lifetime of its statements.
// The fixture path belongs to the isolated installed-package test run.
class Database final {
public:
    explicit Database(const char *path) {
        if (sqlite3_open_v2(path, &handle_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                            SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK) {
            const std::string error = handle_ ? sqlite3_errmsg(handle_) : "open failed";
            if (handle_) sqlite3_close(handle_);
            throw std::runtime_error(error);
        }
        sqlite3_busy_timeout(handle_, 5000);
    }
    ~Database() { sqlite3_close(handle_); }
    Database(const Database &) = delete;
    Database &operator=(const Database &) = delete;

    void execute(const char *sql) {
        char *message = nullptr;
        const int result = sqlite3_exec(handle_, sql, nullptr, nullptr, &message);
        const std::string detail = message ? message : "SQLite execution failed";
        sqlite3_free(message);
        if (result != SQLITE_OK) throw std::runtime_error(detail);
    }
    std::string scalar(const char *sql) {
        sqlite3_stmt *statement = nullptr;
        if (sqlite3_prepare_v2(handle_, sql, -1, &statement, nullptr) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(handle_));
        if (sqlite3_step(statement) != SQLITE_ROW) {
            sqlite3_finalize(statement);
            throw std::runtime_error(sqlite3_errmsg(handle_));
        }
        const auto *value = sqlite3_column_text(statement, 0);
        const std::string result = value ? reinterpret_cast<const char *>(value) : "";
        if (sqlite3_finalize(statement) != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(handle_));
        return result;
    }

private:
    sqlite3 *handle_ = nullptr;
};

void require(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}

} // namespace

// Check the SQLite actually linked by an installed consumer, not just the
// source header. The minimum excludes upstream releases with the WAL-reset bug;
// the transaction checks exercise ordinary snapshots, not the rare race itself.
int main(int argc, char **argv) {
    try {
        require(argc == 2, "fixture database path is required");
        require(!std::filesystem::exists(argv[1]), "fixture database already exists");
        require(sqlite3_libversion_number() >= 3051003, "SQLite predates the upstream WAL-reset fix");
        require(sqlite3_libversion_number() == SQLITE_VERSION_NUMBER, "SQLite header and linked runtime differ");
        // A Windows shared consumer must import the public data symbol as well
        // as functions; comparing both APIs checks the installed target ABI.
        require(std::string(sqlite3_version) == sqlite3_libversion(), "SQLite data symbol and runtime differ");
        require(sqlite3_threadsafe() != 0, "SQLite threading support is required");
        {
            Database writer(argv[1]);
            require(writer.scalar("PRAGMA journal_mode=WAL") == "wal", "WAL mode unavailable");
            writer.execute("CREATE TABLE events(value INTEGER NOT NULL); INSERT INTO events VALUES(1)");
            Database reader(argv[1]);
            reader.execute("BEGIN");
            require(reader.scalar("SELECT count(*) FROM events") == "1", "initial snapshot differs");
            writer.execute("INSERT INTO events VALUES(2)");
            require(reader.scalar("SELECT count(*) FROM events") == "1", "reader snapshot changed");
            reader.execute("COMMIT");
            require(reader.scalar("SELECT count(*) FROM events") == "2", "committed row missing");
            require(writer.scalar("PRAGMA wal_checkpoint(FULL)") == "0", "WAL checkpoint remained busy");
        }
        Database reopened(argv[1]);
        require(reopened.scalar("PRAGMA integrity_check") == "ok", "reopened database failed integrity check");
        require(reopened.scalar("SELECT count(*) FROM events") == "2", "reopened database lost rows");
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
