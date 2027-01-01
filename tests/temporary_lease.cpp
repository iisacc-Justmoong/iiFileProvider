#include "TemporaryLease.h"
#include "../src/Temporary/TemporaryDirectory.h"
#include "native_symlink.h"
#include <chrono>
#include <charconv>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <atomic>
#include <barrier>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <process.h>
#else
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
namespace fs = std::filesystem;
using iiFileProvider::TemporaryLease;
using Mode = TemporaryLease::Mode;
void check(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
template<class F> void rejects(F operation) {
    bool rejected = false;
    try { operation(); } catch (const std::exception &) { rejected = true; }
    check(rejected, "invalid temporary lease must reject");
}
int child(const fs::path &executable, const fs::path &directory) {
#ifdef _WIN32
    const wchar_t *arguments[] = {executable.c_str(), L"--probe", directory.c_str(), nullptr};
    const auto result = _wspawnv(_P_WAIT, executable.c_str(), arguments);
    check(result >= 0, "spawn temporary lease child"); return static_cast<int>(result);
#else
    const auto process = ::fork();
    check(process >= 0, "fork temporary lease child");
    if (process == 0) {
        ::execl(executable.c_str(), executable.c_str(), "--probe", directory.c_str(), static_cast<char *>(nullptr));
        ::_exit(2);
    }
    int status{}; check(::waitpid(process, &status, 0) == process && WIFEXITED(status), "temporary lease child exit");
    return WEXITSTATUS(status);
#endif
}
#ifndef _WIN32
// Count only this test process's handles for the exact sentinel inode. This
// lets the fixture move the parent after the waiter has opened the old lock,
// rather than guessing when the asynchronous constructor reached flock().
int openSentinelHandles(const fs::path &path) {
    struct stat expected{};
    check(::lstat(path.c_str(), &expected) == 0, "stat temporary lease sentinel");
    const auto matches = [&](int descriptor) {
        struct stat candidate{};
        return ::fstat(descriptor, &candidate) == 0 && candidate.st_dev == expected.st_dev
            && candidate.st_ino == expected.st_ino;
    };
    std::error_code error;
    fs::directory_iterator entries("/dev/fd", error), end;
    int count = 0;
    for (; !error && entries != end; entries.increment(error)) {
        const auto name = entries->path().filename().string();
        int descriptor = -1;
        const auto parsed = std::from_chars(name.data(), name.data() + name.size(), descriptor);
        if (parsed.ec != std::errc{} || parsed.ptr != name.data() + name.size() || descriptor < 0) continue;
        if (matches(descriptor)) ++count;
    }
    if (error) {
        // Some POSIX sandboxes do not expose /dev/fd. The process limit gives
        // a complete fallback without assuming a particular descriptor number.
        const long limit = ::sysconf(_SC_OPEN_MAX);
        check(limit > 0 && limit <= std::numeric_limits<int>::max(), "enumerate test process file descriptors");
        count = 0;
        for (int descriptor = 0; descriptor < limit; ++descriptor) if (matches(descriptor)) ++count;
    }
    return count;
}

// A waiter pinned the original directory before it was renamed. A new writer
// may already hold the replacement directory's different sentinel; admitting
// the waiter would give both writers independent locks for the same pathname.
void rejectsParentReplacementWhileWaiting(const fs::path &root, bool replace) {
    const auto directory = root / (replace ? "waiting-parent-replaced" : "waiting-parent-missing");
    const auto moved = root / (replace ? "moved-parent-replaced" : "moved-parent-missing");
    fs::create_directory(directory);
    auto cleaner = std::make_unique<TemporaryLease>(directory, Mode::TryExclusive);
    check(cleaner->locked(), "fixture cleaner must own the original sentinel");
    const auto baseline = openSentinelHandles(directory / ".iisacc-temporary.lock");
    auto waiter = std::async(std::launch::async, [&] {
        try {
            TemporaryLease lease(directory, Mode::Shared);
            return lease.locked();
        } catch (const std::exception &) { return false; }
    });
    bool opened = false;
    bool observationFailed = false;
    try {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            if (openSentinelHandles(directory / ".iisacc-temporary.lock") > baseline) { opened = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    } catch (const std::exception &) { observationFailed = true; }
    std::error_code error;
    if (opened) fs::rename(directory, moved, error);
    if (opened && !error && replace) fs::create_directory(directory, error);
    std::unique_ptr<TemporaryLease> fresh;
    bool freshLocked = !replace;
    if (opened && !error && replace) {
        try { fresh = std::make_unique<TemporaryLease>(directory, Mode::Shared); freshLocked = fresh->locked(); }
        catch (const std::exception &) {}
    }
    // Always release the original lock before testing assertions or waiting for
    // the asynchronous constructor, including on fixture setup failure.
    cleaner.reset();
    const bool finished = waiter.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    const bool admitted = finished && waiter.get();
    bool released = false;
    if (finished && opened && !error) {
        try { TemporaryLease retry(moved, Mode::TryExclusive); released = retry.locked(); }
        catch (const std::exception &) {}
    }
    check(!observationFailed && opened && !error && freshLocked && finished,
        "replacement fixture must establish both lock domains");
    check(!admitted, "a waiter must reject a directory replaced while its lock was blocked");
    check(released, "a rejected waiter must release the original sentinel");
}
#endif
int main(int argc, char **argv) { try {
    if (argc == 3 && std::string(argv[1]) == "--probe") {
        TemporaryLease probe(fs::path(argv[2]), Mode::TryExclusive);
        return probe.locked() ? 0 : 3;
    }
    static_assert(!std::is_copy_constructible_v<TemporaryLease>);
    static_assert(std::is_nothrow_move_constructible_v<TemporaryLease>);
    const auto root = fs::canonical(fs::current_path()) / ("temporary-lease-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directory(root);
    for (unsigned round = 0; round != 32; ++round) {
        const auto directory = root / ("concurrent-" + std::to_string(round)); fs::create_directory(directory);
        std::barrier start(8); std::atomic_uint failures = 0; std::vector<std::jthread> writers;
        for (unsigned n = 0; n != 8; ++n) writers.emplace_back([&] {
            start.arrive_and_wait();
            try { TemporaryLease lease(directory, Mode::Shared); if (!lease.locked()) ++failures; }
            catch (const std::exception &) { ++failures; }
        });
        writers.clear();
        check(failures == 0, "concurrent first sentinel creation must admit every shared writer");
        check(fs::file_size(directory / ".iisacc-temporary.lock") == 0, "concurrent sentinel remains empty");
    }
    const auto executable = fs::canonical(fs::absolute(argv[0]));
    {
        TemporaryLease writer(root, Mode::Shared);
        TemporaryLease other(root, Mode::Shared);
        check(writer.locked() && other.locked(), "writers share one directory lease");
        TemporaryLease cleaner(root, Mode::TryExclusive);
        check(!cleaner.locked(), "cleaner skips active writers in the same process");
        check(child(executable, root) == 3, "cleaner in another process skips an active writer");
        TemporaryLease moved(std::move(writer));
        check(moved.locked() && !writer.locked(), "move transfers active lease ownership");
    }
    check(child(executable, root) == 0, "another process acquires after writers release");
#ifdef _WIN32
    // Extended-length paths must retain the same shared/exclusive semantics.
    auto ordinary=root;ordinary.make_preferred();const auto text=ordinary.native();
    const auto extended=text.starts_with(L"\\\\")
        ? fs::path(L"\\\\?\\UNC\\"+text.substr(2)) : fs::path(L"\\\\?\\"+text);
    const auto deep=extended/std::wstring(110,L'a')/std::wstring(110,L'b');
    fs::create_directories(deep);
    {
        TemporaryLease writer(deep,Mode::Shared);
        TemporaryLease cleaner(deep,Mode::TryExclusive);
        check(writer.locked() && !cleaner.locked(),"extended-length paths must preserve lease exclusion");
        const auto unprefixed=ordinary/std::wstring(110,L'a')/std::wstring(110,L'b');
        TemporaryLease plain(unprefixed,Mode::TryExclusive);
        check(!plain.locked(),"a long ordinary path must use the same sentinel as its extended spelling");
    }
    // A Society job can have a short parent but exceed MAX_PATH once the
    // sentinel is appended. This must work without a longPathAware manifest.
    if (text.size()<245) {
        const std::wstring component(245-text.size(),L'j');
        fs::create_directory(extended/component);
        {
            TemporaryLease writer(ordinary/component,Mode::Shared);
            TemporaryLease cleaner(extended/component,Mode::TryExclusive);
            check(writer.locked() && !cleaner.locked(),"the sentinel may cross MAX_PATH before its parent");
        }
        fs::remove(extended/component/".iisacc-temporary.lock");
        fs::remove(extended/component);
    }
    fs::remove_all(extended/std::wstring(110,L'a'));
#endif
    {
        auto cleaner = std::make_unique<TemporaryLease>(root, Mode::TryExclusive);
        check(cleaner->locked(), "cleaner acquires after every writer releases");
        TemporaryLease competitor(root, Mode::TryExclusive);
        check(!competitor.locked(), "only one cleaner can acquire");
        std::promise<void> entered;
        auto writer = std::async(std::launch::async, [&] {
            entered.set_value();
            TemporaryLease lease(root, Mode::Shared); return lease.locked();
        });
        entered.get_future().wait();
        check(writer.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout,
            "writer waits for cleanup before creating its temporary");
        cleaner.reset();
        check(writer.wait_for(std::chrono::seconds(3)) == std::future_status::ready && writer.get(),
            "writer proceeds when cleanup finishes");
    }
#ifndef _WIN32
    rejectsParentReplacementWhileWaiting(root, true);
    rejectsParentReplacementWhileWaiting(root, false);
#endif
    check(fs::file_size(root / ".iisacc-temporary.lock") == 0, "persistent sentinel allocates no file payload");
    rejects([&] { TemporaryLease invalid(root / "missing", Mode::Shared); });
    rejects([&] { TemporaryLease invalid("relative", Mode::Shared); });
    rejects([&] { TemporaryLease invalid(root / ".." / root.filename(), Mode::Shared); });
    fs::create_directory(root / "target");
    test_support::create_symlink(root / "target", root / "redirect", true);
    rejects([&] { TemporaryLease invalid(root / "redirect", Mode::Shared); });
#if defined(__APPLE__)
    fs::create_directory(root / "target" / "child");
    const auto direct=iiFileProvider::detail::open_canonical_lease_directory(root / "target" / "child");
    check(direct>=0,"canonical directory descriptor must open");::close(direct);
    rejects([&] { (void)iiFileProvider::detail::open_canonical_lease_directory(root / "redirect"); });
    rejects([&] { (void)iiFileProvider::detail::open_canonical_lease_directory(root / "redirect" / "child"); });
    rejects([&] { (void)iiFileProvider::detail::open_canonical_lease_directory(root / "missing"); });
#endif
#ifdef _WIN32
    rejects([&] { TemporaryLease invalid(extended / "redirect", Mode::Shared); });
    rejects([&] { TemporaryLease invalid(extended / "target" / ".." / "target", Mode::Shared); });
#endif
    fs::create_directory(root / "linked-lock");
    std::ofstream(root / "unrelated") << "preserve";
    test_support::create_symlink(root / "unrelated", root / "linked-lock/.iisacc-temporary.lock");
    rejects([&] { TemporaryLease invalid(root / "linked-lock", Mode::TryExclusive); });
    fs::create_directory(root / "invalid-lock");
    std::ofstream(root / "invalid-lock/.iisacc-temporary.lock") << "preserve";
    rejects([&] { TemporaryLease invalid(root / "invalid-lock", Mode::Shared); });
    check(fs::file_size(root / "unrelated") == 8 && fs::file_size(root / "invalid-lock/.iisacc-temporary.lock") == 8,
        "refusing invalid sentinels preserves existing files");
    fs::remove_all(root);
    std::cout << "Shared writers, blocking admission, cross-process cleanup exclusion, lifetime and direct paths passed\n";
    return 0;
} catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; } }
