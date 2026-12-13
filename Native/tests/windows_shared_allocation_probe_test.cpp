#include <iiFileProviderNative.h>

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <new>
#include <string>
#include <utility>

namespace {
thread_local bool observing = false;
thread_local bool reject = false;
thread_local bool rejected = false;
thread_local std::size_t calls = 0;
}

void *operator new(std::size_t size) {
    if (observing) ++calls;
    if (reject) {
        reject = false;
        rejected = true;
        throw std::bad_alloc();
    }
    if (auto *pointer = std::malloc(size ? size : 1)) return pointer;
    throw std::bad_alloc();
}
void *operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void *pointer) noexcept { std::free(pointer); }
void operator delete[](void *pointer) noexcept { std::free(pointer); }
void operator delete(void *pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete[](void *pointer, std::size_t) noexcept { std::free(pointer); }

int main() {
    wchar_t loaded[32768]{}, expected[32768]{};
    const auto module = GetModuleHandleW(L"iiFileProviderNative.dll");
    if (!module || !GetModuleFileNameW(module, loaded, static_cast<DWORD>(std::size(loaded)))) {
        std::cerr << "Provider test DLL was not loaded\n";
        return 1;
    }
    const auto expectedLength = GetEnvironmentVariableW(
        L"IIFP_EXPECTED_NATIVE_DLL", expected, static_cast<DWORD>(std::size(expected)));
    std::error_code error;
    if (!expectedLength || expectedLength >= std::size(expected) ||
        !std::filesystem::equivalent(loaded, expected, error) || error) {
        std::cerr << "Provider test DLL differs from the selected build\n";
        return 1;
    }
    std::wcout << L"WINDOWS_SHARED_ALLOCATOR_DLL=" << loaded << L'\n';

    iiFileProvider::native::Authorship value;
    std::string timestamp = "2026-10-27T12:34:56.1+09:00";
    observing = true;
    value.recordChange(std::move(timestamp));
    observing = false;
    if (!calls || value.revision() != 1) {
        std::cerr << "Provider library allocations were not observed\n";
        return 1;
    }

    iiFileProvider::native::Authorship rejectedValue;
    std::string rejectedTimestamp = "2026-10-27T12:34:56.1+09:00";
    reject = true;
    bool caught = false;
    try { rejectedValue.recordChange(std::move(rejectedTimestamp)); }
    catch (const std::bad_alloc &) { caught = true; }
    if (!rejected || !caught || rejectedValue.revision() != 0) {
        std::cerr << "Provider allocation failure was not propagated safely\n";
        return 1;
    }
    std::cout << "WINDOWS_SHARED_ALLOCATOR provider_allocations=" << calls << '\n';
    return 0;
}
