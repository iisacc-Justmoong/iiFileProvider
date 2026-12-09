#include "DocumentScopeWindows.h"
#include <cerrno>
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#if __has_include(<winrt/Windows.Storage.AccessCache.h>) && __has_include(<windowsstoragecom.h>)
#include <windowsstoragecom.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.AccessCache.h>
#define IIFP_HAS_WINDOWS_DOCUMENT_SCOPE 1
#endif

namespace iiFileProvider::native::document_scope {
int openWindowsToken(void* accessList, std::string_view token, bool write, std::string& code, std::string& message) {
#if defined(IIFP_HAS_WINDOWS_DOCUMENT_SCOPE)
    if (!accessList || token.empty() || token.find('\0') != token.npos) {
        code = "invalid_request"; message = "A storage access list and token are required"; return -1;
    }
    try {
        // The app initializes COM and chooses a worker thread before entry.
        winrt::Windows::Storage::AccessCache::IStorageItemAccessList list{nullptr};
        winrt::copy_from_abi(list, accessList);
        const auto file = list.GetFileAsync(winrt::to_hstring(token)).get();
        const auto access = file.as<IStorageItemHandleAccess>();
        HANDLE handle = INVALID_HANDLE_VALUE;
        const auto desired = static_cast<HANDLE_ACCESS_OPTIONS>(HAO_READ | (write ? HAO_WRITE : 0));
        const auto sharing = static_cast<HANDLE_SHARING_OPTIONS>(HSO_SHARE_READ | HSO_SHARE_WRITE | HSO_SHARE_DELETE);
        winrt::check_hresult(access->Create(desired, sharing, HO_NONE, nullptr, &handle));
        const int descriptor = _open_osfhandle(reinterpret_cast<intptr_t>(handle),
            _O_BINARY | _O_NOINHERIT | (write ? _O_RDWR : _O_RDONLY));
        if (descriptor < 0) { CloseHandle(handle); code = "document_open_failed"; message = "Cannot adopt the granted Windows handle"; return -1; }
        code.clear(); message.clear();
        return descriptor;
    } catch (const winrt::hresult_error& error) {
        code = "scope_denied"; message = winrt::to_string(error.message()); return -1;
    } catch (const std::exception& error) {
        code = "scope_denied"; message = error.what(); return -1;
    }
#else
    (void)accessList; (void)token; (void)write;
    code = "unsupported_scope"; message = "Windows SDK C++/WinRT document access is unavailable"; return -1;
#endif
}
}
