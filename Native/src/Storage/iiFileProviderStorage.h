#pragma once
#include "iiFileProviderNativeExport.h"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
struct sqlite3;
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
using NTSTATUS = LONG;
struct _OBJECT_ATTRIBUTES;
struct _IO_STATUS_BLOCK;
using POBJECT_ATTRIBUTES = _OBJECT_ATTRIBUTES *;
using PIO_STATUS_BLOCK = _IO_STATUS_BLOCK *;
#else
#include <sys/types.h>
#endif

namespace iiFileProvider::native {
// Streaming files preserve append/seek semantics (logs, journals, model caches).
// Complete document encoders should prefer StagedFile + publication instead.
// On MSVC, importing the whole derived class also imports its std::fstream
// base instantiations. Those collide with independently built static libraries.
// Keep the producer's class export for existing binaries and import only the
// provider's own out-of-line members in new Windows consumers.
#if defined(_WIN32) && !defined(iiFileProviderNative_EXPORTS)
#define IIFP_STREAM_CLASS_EXPORT
#define IIFP_STREAM_MEMBER_EXPORT IIFILEPROVIDER_NATIVE_EXPORT
#else
#define IIFP_STREAM_CLASS_EXPORT IIFILEPROVIDER_NATIVE_EXPORT
#define IIFP_STREAM_MEMBER_EXPORT
#endif
class IIFP_STREAM_CLASS_EXPORT OutputFile : public std::ofstream {
public:
    OutputFile() = default;
    IIFP_STREAM_MEMBER_EXPORT explicit OutputFile(const std::filesystem::path &, std::ios::openmode = std::ios::out);
    IIFP_STREAM_MEMBER_EXPORT ~OutputFile();
    IIFP_STREAM_MEMBER_EXPORT void open(const std::filesystem::path &, std::ios::openmode = std::ios::out);
    IIFP_STREAM_MEMBER_EXPORT void close();
};
class IIFP_STREAM_CLASS_EXPORT ReadWriteFile : public std::fstream {
public:
    ReadWriteFile() = default;
    IIFP_STREAM_MEMBER_EXPORT explicit ReadWriteFile(const std::filesystem::path &, std::ios::openmode = std::ios::in | std::ios::out);
    IIFP_STREAM_MEMBER_EXPORT ~ReadWriteFile();
    IIFP_STREAM_MEMBER_EXPORT void open(const std::filesystem::path &, std::ios::openmode = std::ios::in | std::ios::out);
    IIFP_STREAM_MEMBER_EXPORT void close();
};
#undef IIFP_STREAM_CLASS_EXPORT
#undef IIFP_STREAM_MEMBER_EXPORT
IIFILEPROVIDER_NATIVE_EXPORT FILE *openStream(const char *, const char *);
IIFILEPROVIDER_NATIVE_EXPORT int openDatabase(const char *, sqlite3 **, int flags, const char *vfs = nullptr);
IIFILEPROVIDER_NATIVE_EXPORT bool createDirectory(const std::filesystem::path &);
IIFILEPROVIDER_NATIVE_EXPORT bool createDirectory(const std::filesystem::path &, std::error_code &);
IIFILEPROVIDER_NATIVE_EXPORT bool createDirectories(const std::filesystem::path &);
IIFILEPROVIDER_NATIVE_EXPORT bool createDirectories(const std::filesystem::path &, std::error_code &);
IIFILEPROVIDER_NATIVE_EXPORT bool copyFile(const std::filesystem::path &, const std::filesystem::path &,
    std::filesystem::copy_options = std::filesystem::copy_options::none);
IIFILEPROVIDER_NATIVE_EXPORT bool copyFile(const std::filesystem::path &, const std::filesystem::path &,
    std::filesystem::copy_options, std::error_code &);
IIFILEPROVIDER_NATIVE_EXPORT void renameFile(const std::filesystem::path &, const std::filesystem::path &);
IIFILEPROVIDER_NATIVE_EXPORT void renameFile(const std::filesystem::path &, const std::filesystem::path &, std::error_code &);
IIFILEPROVIDER_NATIVE_EXPORT void createHardLink(const std::filesystem::path &, const std::filesystem::path &);
#ifndef _WIN32
// Descriptor-relative operations retain caller confinement, O_NOFOLLOW,
// O_EXCL and permissions. Descriptors remain caller-owned.
IIFILEPROVIDER_NATIVE_EXPORT int openFile(const char *, int, mode_t = 0666);
IIFILEPROVIDER_NATIVE_EXPORT int openFileAt(int, const char *, int, mode_t = 0666);
IIFILEPROVIDER_NATIVE_EXPORT int makeDirectory(const char *, mode_t);
IIFILEPROVIDER_NATIVE_EXPORT int makeDirectoryAt(int, const char *, mode_t);
#else
IIFILEPROVIDER_NATIVE_EXPORT HANDLE createFile(const wchar_t *, DWORD, DWORD,
    LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
IIFILEPROVIDER_NATIVE_EXPORT BOOL createDirectoryWindows(const wchar_t *, LPSECURITY_ATTRIBUTES);
IIFILEPROVIDER_NATIVE_EXPORT BOOL moveFile(const wchar_t *, const wchar_t *, DWORD);
IIFILEPROVIDER_NATIVE_EXPORT NTSTATUS createFileNt(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES,
    PIO_STATUS_BLOCK, PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
#endif
} // namespace iiFileProvider::native
