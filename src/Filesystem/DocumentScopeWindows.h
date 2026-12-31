#pragma once
#include <string>
#include <string_view>

namespace iiFileProvider::native::document_scope {
/// Opens a token through the caller's borrowed IStorageItemAccessList ABI
/// pointer on a COM-initialized worker. The returned descriptor is owned; the
/// app's list and token are neither discovered implicitly nor modified.
int openWindowsToken(void* accessList, std::string_view token, bool write,
                     std::string& code, std::string& message);
}
