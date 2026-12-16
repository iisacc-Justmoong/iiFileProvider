#include "../src/Files/RecycleWindowsObserver.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cwchar>
#include <thread>
#include <vector>

using iiFileProvider::detail::RecycleWindowsObserver;

namespace {
/// Borrowed test item: only the Shell path query is needed by the observer.
class FakeShellItem final : public IShellItem {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE BindToHandler(IBindCtx *, REFGUID, REFIID, void **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetParent(IShellItem **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDisplayName(SIGDN kind, PWSTR *output) override {
        assert(kind == SIGDN_FILESYSPATH && output);
        constexpr wchar_t name[] = L"C:\\fixture\\recycled.txt";
        *output = static_cast<PWSTR>(CoTaskMemAlloc(sizeof(name)));
        if (!*output) return E_OUTOFMEMORY;
        std::wmemcpy(*output, name, sizeof(name) / sizeof(wchar_t));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetAttributes(SFGAOF, SFGAOF *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Compare(IShellItem *, SICHINTF, int *) override { return E_NOTIMPL; }
};

/// Verify COM identity, ownership, unsupported interfaces, and concurrent refs.
void identityAndLifetime() {
    auto *observer = new RecycleWindowsObserver();
    assert(observer->QueryInterface(IID_IUnknown, nullptr) == E_POINTER);
    void *unknown = nullptr;
    assert(observer->QueryInterface(IID_IUnknown, &unknown) == S_OK && unknown);
    void *sink = nullptr;
    assert(static_cast<IUnknown *>(unknown)->QueryInterface(IID_IFileOperationProgressSink, &sink) == S_OK);
    assert(sink == static_cast<void *>(observer));
    void *unsupported = observer;
    assert(observer->QueryInterface(IID_IShellItem, &unsupported) == E_NOINTERFACE && !unsupported);
    static_cast<IUnknown *>(unknown)->Release();
    static_cast<IFileOperationProgressSink *>(sink)->Release();

    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i) threads.emplace_back([observer] {
        for (int n = 0; n < 1000; ++n) { observer->AddRef(); observer->Release(); }
    });
    for (auto &thread : threads) thread.join();
    assert(observer->Release() == 0);
}

/// The callback reports failure, missing recycled item, and a returned path.
void itemResults() {
    FakeShellItem item;
    auto *failure = new RecycleWindowsObserver();
    assert(failure->PostDeleteItem(0, nullptr, E_FAIL, &item) == S_OK);
    assert(failure->completed && !failure->recycled && failure->result == E_FAIL);
    failure->Release();

    auto *missing = new RecycleWindowsObserver();
    assert(missing->PostDeleteItem(0, nullptr, S_OK, nullptr) == S_OK);
    assert(missing->completed && !missing->recycled && missing->location.empty());
    missing->Release();

    auto *success = new RecycleWindowsObserver();
    assert(success->PostDeleteItem(0, nullptr, S_OK, &item) == S_OK);
    assert(success->completed && success->recycled && success->result == S_OK);
    assert(success->location == std::filesystem::path(L"C:\\fixture\\recycled.txt"));
    success->Release();
}
} // namespace

int main() {
    identityAndLifetime();
    itemResults();
}
