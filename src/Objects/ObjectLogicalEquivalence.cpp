#include "ObjectLogicalEquivalence.h"
#include "ObjectSqlite_p.h"
#include <sqlite3.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace iiFileProvider::detail {
namespace {
using storage_detail::Query;
[[noreturn]] void changed() { throw std::runtime_error("object logical snapshot extension data changed"); }
[[noreturn]] void unverifiable() { throw std::runtime_error("object logical snapshot extension identity cannot be verified"); }

// These schemas belong to ObjectStore, whose public identities are named keys
// and sequences. An extension can also retain a provider table's rowid, so we
// compare its rowid-to-key binding whenever an extension is present.
bool ownedTable(const std::string &name) {
    static constexpr std::array<std::string_view, 22> owned{
        "store", "sessions", "objects", "revisions", "chunks", "revision_chunks",
        "current_index", "work_sessions", "raw_revisions", "object_journal", "object_path_replacements",
        "ontology_state", "ontology_classes", "ontology_parents", "ontology_properties", "ontology_nodes",
        "ontology_types", "ontology_statements", "ontology_directories", "ontology_directory_properties",
        "ontology_commits", "ontology_journal"};
    return std::find(owned.begin(), owned.end(), name) != owned.end();
}

// Table and column names originate in the captured schema. Identifier quoting
// ensures extension names cannot alter the query or address another database.
std::string identifier(const std::string &value) {
    std::string result = "\"";
    for (const auto c : value) { if (c == '"') result += '"'; result += c; }
    result += '"'; return result;
}

struct Table { std::string name, schema; std::int64_t root; };
std::vector<Table> tables(sqlite3 *db, const std::function<void()> &checkpoint) {
    // sqlite_master also names this catalog in the supported SQLite 3.27
    // baseline, before the newer sqlite_schema alias was introduced.
    Query query(db, "SELECT name,sql,rootpage FROM sqlite_master WHERE type='table' ORDER BY name");
    std::vector<Table> result;
    while (query.row()) {
        checkpoint();
        const auto name = query.text(0);
        result.push_back({name, query.text(1), query.number(2)});
    }
    return result;
}

// Compare SQLite's logical types and values without formatting numbers or
// treating a BLOB as text. Memory is bounded by the current SQLite row on each
// connection; neither database is loaded into an application-level collection.
bool sameColumn(sqlite3_stmt *left, sqlite3_stmt *right, int column) {
    const auto type = sqlite3_column_type(left, column);
    if (type != sqlite3_column_type(right, column)) return false;
    if (type == SQLITE_NULL) return true;
    if (type == SQLITE_INTEGER) return sqlite3_column_int64(left, column) == sqlite3_column_int64(right, column);
    if (type == SQLITE_FLOAT) {
        const auto a = sqlite3_column_double(left, column), b = sqlite3_column_double(right, column);
        return std::memcmp(&a, &b, sizeof(a)) == 0;
    }
    const void *a = type == SQLITE_TEXT ? static_cast<const void *>(sqlite3_column_text(left, column))
                                        : sqlite3_column_blob(left, column);
    const void *b = type == SQLITE_TEXT ? static_cast<const void *>(sqlite3_column_text(right, column))
                                        : sqlite3_column_blob(right, column);
    const auto aSize = sqlite3_column_bytes(left, column), bSize = sqlite3_column_bytes(right, column);
    return aSize == bSize && (!aSize || (a && b && std::memcmp(a, b, static_cast<std::size_t>(aSize)) == 0));
}

// A WITHOUT ROWID table is ordered by its declared primary key. Otherwise use
// an unshadowed SQLite rowid alias so the row's SQLite identity is compared
// along with its values. The schema itself is never executed or rewritten.
std::string rowQuery(sqlite3 *db, const std::string &table, bool allColumns) {
    Query columns(db, "SELECT name,pk FROM pragma_table_xinfo(?) ORDER BY cid");
    columns.bind(1, table);
    constexpr std::array<const char *, 3> aliases{"rowid", "_rowid_", "oid"};
    std::array<bool, 3> shadowed{};
    std::vector<std::pair<std::int64_t, std::string>> primary;
    while (columns.row()) {
        const auto name = columns.text(0);
        for (std::size_t i = 0; i < aliases.size(); ++i)
            if (sqlite3_stricmp(name.c_str(), aliases[i]) == 0) shadowed[i] = true;
        if (const auto order = columns.number(1); order > 0) primary.emplace_back(order, name);
    }
    std::sort(primary.begin(), primary.end());
    std::string fields = "*";
    if (!allColumns && !primary.empty()) {
        fields.clear();
        for (const auto &[position, name] : primary) {
            (void)position;
            if (!fields.empty()) fields += ',';
            fields += identifier(name);
        }
    }
    const auto choice = std::find(shadowed.begin(), shadowed.end(), false);
    if (choice == shadowed.end()) unverifiable();
    const auto alias = aliases[static_cast<std::size_t>(choice - shadowed.begin())];
    const auto prefix = " FROM " + identifier(table);
    const auto query = std::string("SELECT ") + alias + ',' + fields + prefix + " ORDER BY " + alias;
    sqlite3_stmt *probe = nullptr;
    const auto status = sqlite3_prepare_v2(db, query.c_str(), -1, &probe, nullptr);
    sqlite3_finalize(probe);
    if (status == SQLITE_OK) return query;
    // With no shadowing, a missing alias identifies a WITHOUT ROWID table.
    // Other preparation errors must not be treated as proof of that layout.
    if (status != SQLITE_ERROR || std::string(sqlite3_errmsg(db)) != std::string("no such column: ") + alias || primary.empty())
        unverifiable();
    std::string ordered = "SELECT " + fields + prefix + " ORDER BY ";
    for (std::size_t i = 0; i < primary.size(); ++i) {
        if (i) ordered += ',';
        ordered += identifier(primary[i].second);
    }
    return ordered;
}
}

void verifyLogicalExtensionTables(sqlite3 *source, sqlite3 *candidate,
                                  const std::function<void()> &checkpoint) {
    const auto original = tables(source, checkpoint), copied = tables(candidate, checkpoint);
    if (original.size() != copied.size()) changed();
    const auto extension = [](const Table &table) {
        return !ownedTable(table.name) && table.name.rfind("sqlite_", 0) != 0;
    };
    if (std::none_of(original.begin(), original.end(), extension)) return;
    for (std::size_t i = 0; i < original.size(); ++i) {
        checkpoint();
        const auto &a = original[i], &b = copied[i];
        if (a.name != b.name || a.schema != b.schema) changed();
        // A virtual table's state may be owned by an external module rather
        // than its SQLite shadow tables, so no complete comparison is implied.
        if (!a.root || !b.root) unverifiable();
        // Provider tables can contain large payload blocks. Comparing their
        // rowid and declared key proves this binding without loading payloads;
        // extension-owned tables need their complete values compared.
        const auto sql = rowQuery(source, a.name, extension(a));
        Query left(source, sql), right(candidate, sql);
        if (sqlite3_column_count(left.stmt) != sqlite3_column_count(right.stmt)) changed();
        for (;;) {
            checkpoint();
            const auto hasLeft = left.row(), hasRight = right.row();
            if (hasLeft != hasRight) changed();
            if (!hasLeft) break;
            for (int column = 0; column < sqlite3_column_count(left.stmt); ++column)
                if (!sameColumn(left.stmt, right.stmt, column)) changed();
        }
    }
}
}
