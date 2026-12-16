#include "RecycleWindowsObserver.h"

#if defined(_WIN32) && defined(__MINGW32__)
namespace iiFileProvider::detail {

HRESULT STDMETHODCALLTYPE RecycleWindowsObserver::QueryInterface(REFIID iid, void **output) {
    if (!output) return E_POINTER;
    *output = nullptr;
    if (!IsEqualIID(iid, IID_IUnknown) && !IsEqualIID(iid, IID_IFileOperationProgressSink))
        return E_NOINTERFACE;
    *output = static_cast<IFileOperationProgressSink *>(this);
    AddRef();
    return S_OK;
}

ULONG STDMETHODCALLTYPE RecycleWindowsObserver::AddRef() {
    return references_.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG STDMETHODCALLTYPE RecycleWindowsObserver::Release() {
    const auto remaining = references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (!remaining) delete this;
    return remaining;
}

HRESULT STDMETHODCALLTYPE RecycleWindowsObserver::StartOperations() { return S_OK; }
HRESULT STDMETHODCALLTYPE RecycleWindowsObserver::FinishOperations(HRESULT) { return S_OK; }
HRESULT STDMETHODCALLTYPE RecycleWindowsObserver::PreRenameItem(DWORD, IShellItem *, LPCWSTR) { return S_OK; }
HRESULT STDMETHODCALLTYPE RecycleWindowsObserver::PostRenameItem(DWORD, IShellItem *, LPCWSTR, HRESULT, IShellItem *) { return S_OK; }
HRESULT STDMETHODCALLTYPE RecycleWindowsObserver::PreMoveItem(DWORD, IShellItem *, IShellItem *, LPCWSTR) { return S_OK; }
HRESULT STDMETHODCALLTYPE RecycleWindowsObserver::PostMoveItem(DWORD, IShellItem *, IShellItem *, LPCWSTR, HRESULT, IShellItem *) { return S_OK; }
HRESULT STDMETHODCALLTYPE RecycleWindowsObserver::PreCopyItem(DWORD, IShellItem *, IShellItem *, LPCWSTR) { return S_OK; }
HRESULT STDMETHODCALLTYPE RecycleWindowsObserver::PostCopyItem(DWORD, IShellItem *, IShellItem *, LPCWSTR, HRESULT, IShellItem *) { return S_OK; }
HRESULT STDMETHODCALLTYPE RecycleWindowsObserver::PreDeleteItem(DWORD, IShellItem *) { return S_OK; }

HRESULT STDMETHODCALLTYPE RecycleWindowsObserver::PostDeleteItem(DWORD, IShellItem *, HRESULT status, IShellItem *created) {
    completed = true;
    result = status;
    recycled = SUCCEEDED(status) && created;
    if (recycled) {
        PWSTR path = nullptr;
        if (SUCCEEDED(created->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
            try { location = path; }
            catch (...) { CoTaskMemFree(path); return E_OUTOFMEMORY; }
            CoTaskMemFree(path);
        }
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE RecycleWindowsObserver::PreNewItem(DWORD, IShellItem *, LPCWSTR) { return S_OK; }
HRESULT STDMETHODCALLTYPE RecycleWindowsObserver::PostNewItem(DWORD, IShellItem *, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem *) { return S_OK; }
HRESULT STDMETHODCALLTYPE RecycleWindowsObserver::UpdateProgress(UINT, UINT) { return S_OK; }
HRESULT STDMETHODCALLTYPE RecycleWindowsObserver::ResetTimer() { return S_OK; }
HRESULT STDMETHODCALLTYPE RecycleWindowsObserver::PauseTimer() { return S_OK; }
HRESULT STDMETHODCALLTYPE RecycleWindowsObserver::ResumeTimer() { return S_OK; }

} // namespace iiFileProvider::detail
#endif
