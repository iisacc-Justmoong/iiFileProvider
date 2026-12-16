#include <sqlite3.h>
#include <cstdlib>
#include <string>

// A consumer must be able to prepare a query and read the table-name metadata
// used by Qt's SQLite driver from the provider's single bundled runtime.
int main()
{
    sqlite3 *database = nullptr;
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_open(":memory:", &database) != SQLITE_OK) return EXIT_FAILURE;
    const auto close = [&] { if (statement) sqlite3_finalize(statement); sqlite3_close(database); };
    if (sqlite3_exec(database, "CREATE TABLE sample (value TEXT)", nullptr, nullptr, nullptr) != SQLITE_OK
        || sqlite3_prepare_v2(database, "SELECT value FROM sample", -1, &statement, nullptr) != SQLITE_OK) {
        close(); return EXIT_FAILURE;
    }
    const auto *table = static_cast<const char16_t *>(sqlite3_column_table_name16(statement, 0));
    const bool correct = table && std::u16string(table) == u"sample";
    close();
    return correct ? EXIT_SUCCESS : EXIT_FAILURE;
}
