#pragma once

#include <functional>

struct sqlite3;

namespace iiFileProvider::detail {
/// Compare extension-owned tables and the provider row identities they could
/// reference in two private, immutable SQLite snapshots.
/// The caller owns both open connections and serializes their use. The callback
/// checks the operation's existing timeout and cancellation policy; no database
/// is modified. Throws if extension schema, rows, or accessible native rowids
/// differ, or if a table cannot be compared without making an ownership guess.
void verifyLogicalExtensionTables(sqlite3 *source, sqlite3 *candidate,
                                  const std::function<void()> &checkpoint);
}
