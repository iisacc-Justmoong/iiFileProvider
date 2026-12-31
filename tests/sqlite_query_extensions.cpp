#include <sqlite3.h>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

// The fixture owns one private in-memory connection. It never opens a product
// database and releases every statement before destroying the connection.
class Database final {
public:
    Database() {
        if (sqlite3_open_v2(":memory:", &handle_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
            const std::string message = handle_ ? sqlite3_errmsg(handle_) : "cannot open fixture";
            if (handle_) sqlite3_close(handle_);
            throw std::runtime_error(message);
        }
    }
    ~Database() { sqlite3_close(handle_); }
    Database(const Database &) = delete;
    Database &operator=(const Database &) = delete;

    // Execute fixture-only SQL and surface the original SQLite failure.
    void execute(const char *sql) {
        char *message = nullptr;
        const int status = sqlite3_exec(handle_, sql, nullptr, nullptr, &message);
        const std::string detail = message ? message : "SQLite execution failed";
        sqlite3_free(message);
        if (status != SQLITE_OK) throw std::runtime_error(detail);
    }

    // Read a single scalar while keeping statement lifetime inside this call.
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

// The caller owns the error message; failures terminate this isolated test.
void require(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}

} // namespace

// Exercise the query extensions enabled by Qt 6.8's bundled SQLite build.
// The provider deliberately continues to omit dynamic extension loading.
int main() {
    try {
        Database db;
        db.execute("CREATE VIRTUAL TABLE f3 USING fts3(content); INSERT INTO f3 VALUES('alpha beta')");
        require(db.scalar("SELECT count(*) FROM f3 WHERE f3 MATCH '(alpha OR gamma) AND beta'") == "1",
                "FTS3 parenthesized query is unavailable");
        db.execute("CREATE VIRTUAL TABLE f4 USING fts4(content); INSERT INTO f4 VALUES('alpha beta')");
        require(db.scalar("SELECT count(*) FROM f4 WHERE f4 MATCH 'alpha'") == "1", "FTS4 is unavailable");
        db.execute("CREATE VIRTUAL TABLE f5 USING fts5(content); INSERT INTO f5 VALUES('alpha beta')");
        require(db.scalar("SELECT count(*) FROM f5 WHERE f5 MATCH 'alpha'") == "1", "FTS5 is unavailable");
        db.execute("CREATE VIRTUAL TABLE boxes USING rtree(id,x1,x2,y1,y2); INSERT INTO boxes VALUES(1,0,2,0,2)");
        require(db.scalar("SELECT count(*) FROM boxes WHERE x1 <= 1 AND x2 >= 1") == "1", "RTree is unavailable");
        db.execute("CREATE VIRTUAL TABLE shapes USING geopoly; INSERT INTO shapes(_shape) VALUES('[[0,0],[1,0],[1,1],[0,1],[0,0]]')");
        require(db.scalar("SELECT count(*) FROM shapes") == "1", "Geopoly is unavailable");
        require(db.scalar("SELECT printf('%.1f',sqrt(9.0))") == "3.0", "SQLite math functions are unavailable");
        require(db.scalar("SELECT json_extract('{\"ok\":1}', '$.ok')") == "1", "SQLite JSON functions are unavailable");
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
