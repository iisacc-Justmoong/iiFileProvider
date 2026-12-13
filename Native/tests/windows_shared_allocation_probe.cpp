// Test-only support for MSVC shared builds. The executable's global new/delete
// do not interpose on a Windows DLL. Redirect the provider's CRT heap imports
// in this process so the existing test allocators can observe and reject DLL
// requests. No on-disk library or production target is modified.
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace {
void *__cdecl observedMalloc(std::size_t size) noexcept {
    try { return ::operator new(size); }
    catch (...) { return nullptr; }
}
void __cdecl observedFree(void *pointer) noexcept { ::operator delete(pointer); }

bool redirectHeapImports(HMODULE module) noexcept {
    auto *base = reinterpret_cast<unsigned char *>(module);
    const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    const auto &directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!directory.VirtualAddress) return false;
    auto *descriptor = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR *>(base + directory.VirtualAddress);
    unsigned patched = 0;
    for (; descriptor->Name; ++descriptor) {
        if (!descriptor->OriginalFirstThunk) continue;
        auto *names = reinterpret_cast<IMAGE_THUNK_DATA *>(base + descriptor->OriginalFirstThunk);
        auto *slots = reinterpret_cast<IMAGE_THUNK_DATA *>(base + descriptor->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++slots) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            const auto *entry = reinterpret_cast<IMAGE_IMPORT_BY_NAME *>(base + names->u1.AddressOfData);
            const auto *name = reinterpret_cast<const char *>(entry->Name);
            void *replacement = nullptr;
            if (std::strcmp(name, "malloc") == 0) replacement = reinterpret_cast<void *>(&observedMalloc);
            if (std::strcmp(name, "free") == 0) replacement = reinterpret_cast<void *>(&observedFree);
            if (!replacement) continue;
            DWORD protection = 0, ignored = 0;
            if (!VirtualProtect(&slots->u1.Function, sizeof(slots->u1.Function), PAGE_READWRITE, &protection))
                return false;
            slots->u1.Function = reinterpret_cast<ULONG_PTR>(replacement);
            if (!VirtualProtect(&slots->u1.Function, sizeof(slots->u1.Function), protection, &ignored))
                return false;
            ++patched;
        }
    }
    return patched == 2;
}

struct InstallProbe {
    InstallProbe() noexcept {
        const auto provider = GetModuleHandleW(L"iiFileProviderNative.dll");
        if (!provider || !redirectHeapImports(provider)) {
            std::fputs("Windows shared provider allocator test probe could not be installed\n", stderr);
            std::abort();
        }
    }
};
const InstallProbe installProbe;
}
