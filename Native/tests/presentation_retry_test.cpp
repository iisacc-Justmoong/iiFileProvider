#include "iiFileProviderNative.h"
#include "iiFileProviderPresentation.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <thread>
#if defined(IIFP_TEST_EXPECT_PROVIDER_DLL)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <iterator>
#endif

namespace fs = std::filesystem;
using namespace iiFileProvider::native;

static void require(bool value, const char *message) {
    if (!value) throw std::runtime_error(message);
}

int main(int argc, char **argv) {
    try {
        require(argc == 2, "fixture directory required");
#if defined(IIFP_TEST_EXPECT_PROVIDER_DLL)
        wchar_t loaded[32768]{}, expected[32768]{};
        const auto module = GetModuleHandleW(L"iiFileProviderNative.dll");
        const auto length = module ? GetModuleFileNameW(module, loaded, static_cast<DWORD>(std::size(loaded))) : 0;
        const auto expectedLength = GetEnvironmentVariableW(
            L"IIFP_EXPECTED_NATIVE_DLL", expected, static_cast<DWORD>(std::size(expected)));
        std::error_code error;
        require(length && length < std::size(loaded) && expectedLength && expectedLength < std::size(expected) &&
                    fs::equivalent(loaded, expected, error) && !error,
                "the selected provider DLL must be loaded");
        std::wcout << L"PRESENTATION_RETRY_DLL=" << loaded << L'\n';
#endif
        const auto directory = fs::absolute(argv[1]) / "presentation-retry";
        require(fs::create_directory(directory), "visible fixture directory created");
        const auto once = directory / "changed-once.retry";
        { std::ofstream file(once); file << "before"; require(bool(file), "initial source written"); }
        std::atomic<unsigned> onceCalls{};
        std::atomic<bool> onceWritten{};
        Presentation::setRenderer(".retry", [&](const fs::path &path, auto &) -> std::optional<FilePreview> {
            if (onceCalls.fetch_add(1) == 0) {
                std::ofstream file(path, std::ios::binary | std::ios::trunc);
                file << "changed while rendering";
                file.close();
                onceWritten = bool(file);
            }
            return {};
        });
        Presentation::enqueue(once);
        require(Presentation::waitForIdle(std::chrono::seconds(15)), "one-change queue drained");
        Presentation::setRenderer(".retry", {});
        require(onceWritten && onceCalls == 2, "a changed source is retried once");
        const auto result = Presentation::load(once);
        require(result && result->details.size == std::string("changed while rendering").size() &&
                    result->preview.bytes.find("changed while rendering") != std::string::npos,
                "retry publishes the final source version");

        const auto changing = directory / "changing.always";
        { std::ofstream file(changing); file << "initial"; require(bool(file), "unstable source written"); }
        std::atomic<unsigned> changingCalls{};
        Presentation::setRenderer(".always", [&](const fs::path &path, auto &) -> std::optional<FilePreview> {
            ++changingCalls;
            std::ofstream file(path, std::ios::binary | std::ios::app);
            file << 'x';
            return {};
        });
        Presentation::enqueue(changing);
        require(Presentation::waitForIdle(std::chrono::seconds(15)), "unstable queue drained");
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        Presentation::setRenderer(".always", {});
        require(changingCalls == 3, "concurrent changes have a bounded retry count");
        require(!Presentation::load(changing), "unstable source has no stale preview");

        const auto blocked = directory / "unrelated.blocked";
        const auto companion = Presentation::companionPath(blocked);
        { std::ofstream file(blocked); file << "source"; require(bool(file), "blocked source written"); }
        { std::ofstream file(companion); file << "{}"; require(bool(file), "unrelated companion written"); }
        std::atomic<unsigned> blockedCalls{};
        Presentation::setRenderer(".blocked", [&](const fs::path &, auto &) -> std::optional<FilePreview> {
            ++blockedCalls;
            return {};
        });
        Presentation::enqueue(blocked);
        require(Presentation::waitForIdle(std::chrono::seconds(15)), "unrelated-error queue drained");
        Presentation::setRenderer(".blocked", {});
        require(blockedCalls == 1 && File::read(companion) == "{}",
                "unrelated publication errors are not retried or overwritten");
        std::cout << "PRESENTATION_RETRY changed_once=2 always_changing=3 unrelated_error=1 stale_preview=false\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
