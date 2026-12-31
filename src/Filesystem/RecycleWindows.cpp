#include "RecycleWindows.h"
#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>
#if defined(__MINGW32__)
#include "RecycleWindowsObserver.h"
#include <new>
#else
#include <wrl/implements.h>
#endif
#include <thread>
#include <system_error>

namespace iiFileProvider::native {
namespace {
using Microsoft::WRL::ComPtr;
#if !defined(__MINGW32__)
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;
using Microsoft::WRL::ClassicCom;

class RecycleObserver final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IFileOperationProgressSink> {
public:
    bool completed = false;
    bool recycled = false;
    HRESULT result = E_FAIL;
    std::filesystem::path location;
    HRESULT STDMETHODCALLTYPE StartOperations() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD, IShellItem*, HRESULT status, IShellItem* item) override {
        completed = true; result = status; recycled = SUCCEEDED(status) && item;
        if (recycled) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                try { location = path; }
                catch (...) { CoTaskMemFree(path); return E_OUTOFMEMORY; }
                CoTaskMemFree(path);
            }
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE UpdateProgress(UINT, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResetTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PauseTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResumeTimer() override { return S_OK; }
};
#else
using RecycleObserver = RecycleWindowsObserver;
#endif
}

RecycleResult recycleWindows(const std::filesystem::path& source) {
    RecycleResult result{false, {}, "The file could not be moved to the Recycle Bin"};
    std::error_code error;
    const auto status = std::filesystem::symlink_status(source, error);
    if (error || (!std::filesystem::is_regular_file(status) && !std::filesystem::is_symlink(status)))
        return result;
    // Shell file operations need an STA even when the caller already owns an MTA.
    std::thread worker([&] {
        const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        if (FAILED(initialized)) return;
        {
            ComPtr<IFileOperation> operation;
            ComPtr<IShellItem> item;
#if defined(__MINGW32__)
            // Attach transfers the initial COM reference to the smart pointer.
            ComPtr<RecycleObserver> observer;
            observer.Attach(new (std::nothrow) RecycleObserver());
#else
            auto observer = Make<RecycleObserver>();
#endif
            HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&operation));
            if (SUCCEEDED(hr) && observer)
                hr = operation->SetOperationFlags(FOFX_RECYCLEONDELETE | FOF_ALLOWUNDO | FOF_SILENT | FOF_NOERRORUI | FOFX_EARLYFAILURE);
            if (SUCCEEDED(hr) && observer)
                hr = SHCreateItemFromParsingName(source.c_str(), nullptr, IID_PPV_ARGS(&item));
            if (SUCCEEDED(hr) && observer) hr = operation->DeleteItem(item.Get(), observer.Get());
            if (SUCCEEDED(hr) && observer) hr = operation->PerformOperations();
            BOOL aborted = TRUE;
            if (SUCCEEDED(hr) && observer) hr = operation->GetAnyOperationsAborted(&aborted);
            if (SUCCEEDED(hr) && !aborted && observer && observer->completed && observer->recycled) {
                try {
                    result.location = observer->location;
                    result.message.clear();
                    result.succeeded = true;
                } catch (...) { }
            }
        }
        CoUninitialize();
    });
    worker.join();
    return result;
}
}
