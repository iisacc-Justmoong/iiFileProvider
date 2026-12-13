#include <DocumentWorkflows.h>
#include <array>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
#ifndef _WIN32
#include <csignal>
#include <unistd.h>
#else
#include <io.h>
#endif

using namespace iiFileProvider::native;
namespace fs = std::filesystem;

#if defined(_WIN32) && defined(_MSC_VER)
static int invalidParameterCalls=0;
static void __cdecl callerInvalidParameter(const wchar_t*,const wchar_t*,const wchar_t*,unsigned int,std::uintptr_t) {
    ++invalidParameterCalls;
}
#endif
static void check(bool condition, const char* message) {
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}

int main(int argc, char** argv) {
    check(argc == 2, "resource directory missing");
    const std::array payload{std::byte{42}};
    const auto negative=StreamedFilePublication{}.execute(-1,payload);
    check(!negative.ok && negative.code=="invalid_descriptor" && negative.bytesWritten==0,
          "a negative descriptor returns an error without terminating");
#ifdef _WIN32
    const auto oversized=StreamedFilePublication{}.execute(INT_MAX,payload);
    check(!oversized.ok && oversized.code=="invalid_descriptor" && oversized.bytesWritten==0,
          "an out-of-range descriptor returns an error without terminating");
    const auto closed=::_dup(1);
    check(closed>=0 && ::_close(closed)==0,"closed descriptor fixture");
    const auto closedResult=StreamedFilePublication{}.execute(closed,payload);
    check(!closedResult.ok && closedResult.code=="invalid_descriptor" && closedResult.bytesWritten==0,
          "a closed descriptor returns an error without terminating");
#ifdef _MSC_VER
    const auto previous=_set_thread_local_invalid_parameter_handler(callerInvalidParameter);
    const auto protectedResult=StreamedFilePublication{}.execute(INT_MAX,payload);
    check(!protectedResult.ok && protectedResult.code=="invalid_descriptor" && invalidParameterCalls==0,
          "descriptor validation does not invoke the caller's handler");
    check(_get_thread_local_invalid_parameter_handler()==callerInvalidParameter,
          "the caller's thread-local handler is restored");
    _set_thread_local_invalid_parameter_handler(previous);
#endif
#endif
    const fs::path root(argv[1]);
    NamedSaveDestination save;
    auto destination = save.execute(root, "picture.png", "image/png", false);
    check(destination.ok && destination.path == root / "picture.png", "save destination");
    check(!save.execute(root, "../picture", "x", false).ok, "traversal");
    check(!save.execute(root, std::string("\xff", 1), "x", false).ok, "invalid UTF-8 name");
    NamedExportDestination exportDestination;
    check(exportDestination.execute(root, "picture.exr", "image/exr", true).ok, "export destination");

    const auto lock = root / "document.lock";
    const auto file = root / "document.txt";
    std::ofstream(lock).put('\0');
    std::ofstream(file) << "abc";
    {
        ScopedDocumentAccessLease first;
        ScopedDocumentAccessLease second;
        check(first.execute({file, lock, DocumentLock::Exclusive, {}}).ok, "first lease");
        check(second.execute({file, lock, DocumentLock::Exclusive, {}}).code == "lock_unavailable", "contention");
        DocumentLeaseRequest release;
        release.action = DocumentLeaseAction::Release;
        check(first.execute(release).ok, "explicit release");
        check(second.execute({file, lock, DocumentLock::Exclusive, {}}).ok, "lease after release");
        check(second.execute(release).ok, "second explicit release");
    }
    LinkedAssetFileProbe probe;
    const auto asset = probe.execute(file, 3);
    check(asset.ok && asset.size == 3 && asset.sha256 == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "asset digest");
    check(probe.execute(file, 2).code == "limit_exceeded", "asset limit");
    PresetFileStore store;
    PresetRequest request;
    request.action = PresetAction::Write;
    request.encoding = PresetEncoding::Versioned;
    request.path = root / "preset";
    request.stage = root / "preset.stage";
    request.name = "preset";
    request.format = "application/example";
    request.bytes = {std::byte{0}, std::byte{42}, std::byte{255}};
    request.maximumBytes = 16;
    check(store.execute(request).ok, "preset write");
    request.action = PresetAction::Read;
    const auto restored = store.execute(request);
    check(restored.ok && restored.bytes == request.bytes && restored.name == request.name, "preset read");
#ifndef _WIN32
    // A provider pipe can close early; failure must not terminate the process.
    int pipeEnds[2];
    check(::pipe(pipeEnds) == 0, "pipe creation");
    ::close(pipeEnds[0]);
    std::signal(SIGPIPE, SIG_DFL);
    const auto broken = StreamedFilePublication{}.execute(pipeEnds[1], request.bytes);
    ::close(pipeEnds[1]);
    check(!broken.ok && broken.code == "write_failed", "broken pipe must be reported");
#endif
    return 0;
}
