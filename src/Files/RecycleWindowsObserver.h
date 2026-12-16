#pragma once

#if defined(_WIN32) && defined(__MINGW32__)

#include <atomic>
#include <filesystem>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shobjidl.h>

namespace iiFileProvider::detail {

/// MinGW's classic COM sink for one Shell recycle operation.
/// The creator owns the initial reference; COM may hold further references.
/// Callbacks and result fields are confined to the operation's STA thread.
/// Only the reference count supports concurrent access. No file is deleted by
/// this observer; the caller owns the IFileOperation and interprets its result.
class RecycleWindowsObserver final : public IFileOperationProgressSink {
public:
    /// Query the sink or its IUnknown identity, returning an owned COM reference.
    /// A null output is rejected; an unsupported IID returns a null output.
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **output) override;
    /// Retain the observer while a COM caller owns a reference.
    ULONG STDMETHODCALLTYPE AddRef() override;
    /// Release a reference and destroy the observer after the final release.
    ULONG STDMETHODCALLTYPE Release() override;

    /// Accept operation notifications that do not determine the recycle result.
    HRESULT STDMETHODCALLTYPE StartOperations() override;
    HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT result) override;
    HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD flags, IShellItem *item, LPCWSTR name) override;
    HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD flags, IShellItem *item, LPCWSTR name, HRESULT result, IShellItem *created) override;
    HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD flags, IShellItem *item, IShellItem *destination, LPCWSTR name) override;
    HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD flags, IShellItem *item, IShellItem *destination, LPCWSTR name, HRESULT result, IShellItem *created) override;
    HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD flags, IShellItem *item, IShellItem *destination, LPCWSTR name) override;
    HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD flags, IShellItem *item, IShellItem *destination, LPCWSTR name, HRESULT result, IShellItem *created) override;
    HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD flags, IShellItem *item) override;

    /// Record the Shell's item-level result and, if available, its recycled path.
    /// The item is borrowed for this call. The Shell-allocated path is released
    /// even if copying it fails. A failed path copy returns E_OUTOFMEMORY.
    HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD flags, IShellItem *item, HRESULT status, IShellItem *created) override;

    /// Accept remaining operation progress notifications without side effects.
    HRESULT STDMETHODCALLTYPE PreNewItem(DWORD flags, IShellItem *destination, LPCWSTR name) override;
    HRESULT STDMETHODCALLTYPE PostNewItem(DWORD flags, IShellItem *destination, LPCWSTR name, LPCWSTR templateName, DWORD attributes, HRESULT result, IShellItem *created) override;
    HRESULT STDMETHODCALLTYPE UpdateProgress(UINT total, UINT completed) override;
    HRESULT STDMETHODCALLTYPE ResetTimer() override;
    HRESULT STDMETHODCALLTYPE PauseTimer() override;
    HRESULT STDMETHODCALLTYPE ResumeTimer() override;

    bool completed = false;
    bool recycled = false;
    HRESULT result = E_FAIL;
    std::filesystem::path location;

private:
    /// Lifetime ends only through Release(), after the last COM reference.
    ~RecycleWindowsObserver() = default;
    std::atomic<ULONG> references_{1};
};

} // namespace iiFileProvider::detail

#endif
