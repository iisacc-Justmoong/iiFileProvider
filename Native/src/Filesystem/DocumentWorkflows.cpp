#include "DocumentWorkflows.h"
#include "AtomicPublication.h"
#include "PipeSignal_p.h"
#include "../Crypto/Sha256_p.h"
#ifdef __APPLE__
#include "DocumentScopeApple.h"
#endif
#ifdef __ANDROID__
#include "DocumentScopeAndroid.h"
#endif
#ifdef _WIN32
#include "DocumentScopeWindows.h"
#endif
#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <system_error>
#include <nlohmann/json.hpp>
#include <utf8proc.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif
#endif

namespace iiFileProvider::native {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
constexpr std::string_view presetMagic = "iifp.preset/1\n";
constexpr std::uint64_t maximumHeader = 65536;

template<class T> T error(std::string code, std::string message) {
    T result;
    result.code = std::move(code);
    result.message = std::move(message);
    return result;
}
template<class T> T success() { T result; result.ok = true; return result; }

// Requiring a normalized absolute path avoids depending on the process cwd.
bool validPath(const fs::path& path) {
    return !path.empty() && path.is_absolute() && path.lexically_normal() == path &&
        path.native().find(fs::path::value_type{}) == fs::path::string_type::npos;
}
bool regularPath(const fs::path& path, std::error_code& ec) {
    const auto status = fs::symlink_status(path, ec);
    return !ec && fs::is_regular_file(status);
}
// Reject malformed UTF-8 before constructing a platform-specific path. Unix
// otherwise accepts arbitrary bytes that cannot be represented on Windows.
bool validUtf8(std::string_view value) {
    if (value.size() > static_cast<std::size_t>(std::numeric_limits<utf8proc_ssize_t>::max())) return false;
    const auto* bytes = reinterpret_cast<const utf8proc_uint8_t*>(value.data());
    std::size_t offset = 0;
    while (offset < value.size()) {
        utf8proc_int32_t character = 0;
        const auto count = utf8proc_iterate(bytes + offset,
            static_cast<utf8proc_ssize_t>(value.size() - offset), &character);
        if (count <= 0) return false;
        offset += static_cast<std::size_t>(count);
    }
    return true;
}
NamedDestinationResult named(const fs::path& directory, std::string_view name,
                              std::string_view format, bool overwrite) {
    if (!validPath(directory)) return error<NamedDestinationResult>("invalid_path", "Directory must be an absolute normalized path");
    if (name.empty() || !validUtf8(name) || name == "." || name == ".." || name.find_first_of("/\\:*?\"<>|") != name.npos ||
        std::any_of(name.begin(), name.end(), [](unsigned char character) { return character < 32; }) ||
        name.back() == ' ' || name.back() == '.')
        return error<NamedDestinationResult>("invalid_name", "A single filename component is required");
    std::string base(name.substr(0, name.find('.')));
    for (auto& character : base)
        if (character >= 'a' && character <= 'z') character = static_cast<char>(character - 'a' + 'A');
    const bool numberedDevice = base.size() == 4 && (base.starts_with("COM") || base.starts_with("LPT")) &&
        base.back() >= '1' && base.back() <= '9';
    if (base == "CON" || base == "PRN" || base == "AUX" || base == "NUL" || numberedDevice)
        return error<NamedDestinationResult>("invalid_name", "Reserved device names are not portable filenames");
    if (format.empty() || format.find('\0') != format.npos)
        return error<NamedDestinationResult>("invalid_format", "An explicit format is required");
    try {
        auto result = success<NamedDestinationResult>();
        std::u8string utf8;
        utf8.reserve(name.size());
        for (unsigned char character : name) utf8.push_back(static_cast<char8_t>(character));
        result.path = directory / fs::path(utf8);
        result.format = format;
        result.overwrite = overwrite;
        return result;
    } catch (const std::exception& e) { return error<NamedDestinationResult>("invalid_name", e.what()); }
}

DocumentResult commit(const fs::path& stage, const fs::path& destination, bool overwrite) {
    if (!validPath(stage) || !validPath(destination) || stage == destination || stage.filename().empty() || destination.filename().empty())
        return error<DocumentResult>("invalid_path", "Distinct absolute normalized file paths are required");
    std::error_code ec;
    if (!regularPath(stage, ec)) return error<DocumentResult>("invalid_source", ec ? ec.message() : "Stage must be a regular file, not a link");
    const auto target = fs::symlink_status(destination, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) return error<DocumentResult>("destination_status_failed", ec.message());
    ec.clear();
    if (fs::is_symlink(target) || (fs::exists(target) && !fs::is_regular_file(target)))
        return error<DocumentResult>("invalid_destination", "Destination must be a regular file or absent");
    if (!overwrite && fs::exists(target)) return error<DocumentResult>("already_exists", "Destination already exists");
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && defined(SYS_renameat2))
    ec = atomic_detail::moveFile(stage, destination, overwrite);
#else
    return error<DocumentResult>("unsupported_operation", "Atomic publication is unavailable on this platform");
#endif
    if (ec) return error<DocumentResult>(ec == std::errc::file_exists ? "already_exists" : "atomic_commit_failed", ec.message());
    return success<DocumentResult>();
}

// Callers own the fd and coordinate its offset; this helper never closes it.
#if defined(_WIN32) && defined(_MSC_VER)
void __cdecl ignoreInvalidDescriptor(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, std::uintptr_t) {}
class ScopedInvalidDescriptorHandler final {
public:
    ScopedInvalidDescriptorHandler() noexcept
        : previous_(_set_thread_local_invalid_parameter_handler(ignoreInvalidDescriptor)) {}
    ~ScopedInvalidDescriptorHandler() { _set_thread_local_invalid_parameter_handler(previous_); }
    ScopedInvalidDescriptorHandler(const ScopedInvalidDescriptorHandler&)=delete;
    ScopedInvalidDescriptorHandler& operator=(const ScopedInvalidDescriptorHandler&)=delete;
private:
    _invalid_parameter_handler previous_;
};
#endif
StreamedWriteResult writeChunk(int descriptor, std::span<const std::byte> bytes) {
    auto result = success<StreamedWriteResult>();
    if (descriptor < 0)
        return error<StreamedWriteResult>("invalid_descriptor", "A writable file or pipe descriptor is required");
#if defined(_WIN32) && defined(_MSC_VER)
    // UCRT otherwise invokes the process invalid-parameter handler for a
    // closed or out-of-range descriptor instead of returning EBADF.
    const ScopedInvalidDescriptorHandler invalidDescriptorHandler;
#endif
#ifdef _WIN32
    struct _stat64 info{};
    if (_fstat64(descriptor, &info) || (info.st_mode & _S_IFMT) == _S_IFDIR)
#else
    struct stat info{};
    if (::fstat(descriptor, &info) || S_ISDIR(info.st_mode))
#endif
        return error<StreamedWriteResult>("invalid_descriptor", "A writable file or pipe descriptor is required");
#ifdef _WIN32
    detail::PipeSignal signal((info.st_mode & _S_IFMT) != _S_IFREG);
#else
    detail::PipeSignal signal(!S_ISREG(info.st_mode));
#endif
    while (result.bytesWritten < bytes.size()) {
        const auto left = bytes.size() - static_cast<std::size_t>(result.bytesWritten);
        const auto count = std::min<std::size_t>(left, static_cast<std::size_t>(INT_MAX));
        const auto* start = reinterpret_cast<const char*>(bytes.data()) + result.bytesWritten;
#ifdef _WIN32
        const auto written = ::_write(descriptor, start, static_cast<unsigned>(count));
#else
        const auto written = ::write(descriptor, start, count);
#endif
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) {
            if (written < 0 && errno == EPIPE) signal.broken();
            result.ok = false; result.code = "write_failed";
            result.message = written == 0 ? "Write made no progress" : std::error_code(errno, std::generic_category()).message();
            return result;
        }
        result.bytesWritten += static_cast<std::uint64_t>(written);
    }
    return result;
}

// Exclusive creation ensures cleanup never removes a stage belonging to a
// different writer. Destruction closes only this function's newly opened fd.
int createStage(const fs::path& path) {
#ifdef _WIN32
    return ::_wopen(path.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY | _O_NOINHERIT, _S_IREAD | _S_IWRITE);
#else
    return ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
#endif
}
int closeFile(int fd) {
#ifdef _WIN32
    return ::_close(fd);
#else
    return ::close(fd);
#endif
}
int syncFile(int fd) {
#ifdef _WIN32
    return ::_commit(fd);
#else
    return ::fsync(fd);
#endif
}

// A failed or exceptional write owns and cleans up only the stage that its
// exclusive create opened. A successful rename transfers its ownership.
struct StageGuard {
    const fs::path& path;
    int descriptor = -1;
    bool remove = true;
    ~StageGuard() {
        if (descriptor >= 0) closeFile(descriptor);
        if (remove) { std::error_code ignored; fs::remove(path, ignored); }
    }
    int close() {
        const int result = closeFile(descriptor);
        descriptor = -1;
        return result;
    }
};

// Reads no more than the caller's bound. Initial symlink inspection is a
// usability guard, not a confinement guarantee against hostile path races.
DocumentResult readBounded(const fs::path& path, std::uint64_t maximum, std::vector<std::byte>& out) {
    if (!validPath(path)) return error<DocumentResult>("invalid_path", "An absolute normalized file path is required");
    std::error_code ec;
    if (!regularPath(path, ec)) {
        if (ec == std::errc::no_such_file_or_directory) return error<DocumentResult>("not_found", "File does not exist");
        return error<DocumentResult>("invalid_source", ec ? ec.message() : "Source must be a regular file, not a link");
    }
    std::ifstream file(path, std::ios::binary);
    if (!file) return error<DocumentResult>("read_failed", "Cannot open the source file");
    std::array<char, 65536> buffer{};
    while (file) {
        file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = static_cast<std::size_t>(file.gcount());
        if (count > maximum || out.size() > maximum - count)
            return error<DocumentResult>("limit_exceeded", "File exceeds the caller's limit");
        const auto* first = reinterpret_cast<const std::byte*>(buffer.data());
        out.insert(out.end(), first, first + count);
    }
    if (!file.eof()) return error<DocumentResult>("read_failed", "Failed while reading the source file");
    return success<DocumentResult>();
}

DocumentResult encodePreset(const PresetRequest& request, std::vector<std::byte>& encoded) {
    if (request.name.empty() || request.format.empty()) return error<DocumentResult>("invalid_metadata", "Preset name and format are required");
    if (request.bytes.size() > request.maximumBytes) return error<DocumentResult>("limit_exceeded", "Preset payload exceeds the caller's limit");
    if (request.encoding == PresetEncoding::Raw) { encoded = request.bytes; return success<DocumentResult>(); }
    if (request.encoding != PresetEncoding::Versioned) return error<DocumentResult>("invalid_encoding", "Unknown preset encoding");
    Json metadata{{"schema", "iisacc.preset"}, {"version", 1}, {"name", request.name}, {"format", request.format},
                  {"size", request.bytes.size()}, {"sha256", detail::sha256(request.bytes)}};
    const auto header = metadata.dump();
    if (header.size() > maximumHeader) return error<DocumentResult>("limit_exceeded", "Preset metadata is too large");
    const auto prefix = std::string(presetMagic) + std::to_string(header.size()) + "\n" + header;
    const auto* first = reinterpret_cast<const std::byte*>(prefix.data());
    encoded.insert(encoded.end(), first, first + prefix.size());
    encoded.insert(encoded.end(), request.bytes.begin(), request.bytes.end());
    return success<DocumentResult>();
}

PresetResult decodePreset(const PresetRequest& request, const std::vector<std::byte>& input) {
    auto result = success<PresetResult>();
    if (request.encoding == PresetEncoding::Raw) {
        if (input.size() > request.maximumBytes) return error<PresetResult>("limit_exceeded", "Preset payload exceeds the caller's limit");
        result.name = request.name; result.format = request.format; result.bytes = input; return result;
    }
    if (request.encoding != PresetEncoding::Versioned) return error<PresetResult>("invalid_encoding", "Unknown preset encoding");
    const std::string_view text(reinterpret_cast<const char*>(input.data()), input.size());
    if (!text.starts_with(presetMagic)) return error<PresetResult>("invalid_preset", "Unknown preset envelope");
    const auto end = text.find('\n', presetMagic.size());
    if (end == text.npos || end - presetMagic.size() > 6) return error<PresetResult>("invalid_preset", "Invalid metadata length");
    std::uint64_t headerSize = 0;
    const auto* begin = text.data() + presetMagic.size();
    const auto parsed = std::from_chars(begin, text.data() + end, headerSize);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + end || headerSize > maximumHeader || headerSize > text.size() - end - 1)
        return error<PresetResult>("invalid_preset", "Invalid metadata length");
    const auto metadata = Json::parse(text.substr(end + 1, static_cast<std::size_t>(headerSize)));
    if (metadata.at("schema") != "iisacc.preset" || metadata.at("version") != 1)
        return error<PresetResult>("unsupported_preset", "Unsupported preset schema or version");
    for (auto item = metadata.begin(); item != metadata.end(); ++item) {
        const auto& key = item.key();
        if (key != "schema" && key != "version" && key != "name" && key != "format" && key != "size" && key != "sha256")
            return error<PresetResult>("unsupported_preset", "Unknown preset metadata cannot be preserved by this version");
    }
    result.name = metadata.at("name").get<std::string>();
    result.format = metadata.at("format").get<std::string>();
    const auto length = metadata.at("size").get<std::uint64_t>();
    const auto hash = metadata.at("sha256").get<std::string>();
    const auto offset = end + 1 + static_cast<std::size_t>(headerSize);
    if (result.name.empty() || result.format.empty() || length != input.size() - offset)
        return error<PresetResult>("invalid_preset", "Preset metadata and payload disagree");
    if (length > request.maximumBytes) return error<PresetResult>("limit_exceeded", "Preset payload exceeds the caller's limit");
    result.bytes.assign(input.begin() + static_cast<std::ptrdiff_t>(offset), input.end());
    if (detail::sha256(result.bytes) != hash) return error<PresetResult>("hash_mismatch", "Preset payload hash does not match");
    return result;
}
} // namespace

NamedDestinationResult NamedSaveDestination::execute(const fs::path& directory, std::string_view name, std::string_view format, bool overwrite) const {
    return named(directory, name, format, overwrite);
}
NamedDestinationResult NamedExportDestination::execute(const fs::path& directory, std::string_view name, std::string_view format, bool overwrite) const {
    return named(directory, name, format, overwrite);
}

struct ScopedDocumentAccessLease::Impl {
    bool acquired = false;
    bool retired = false;
    int document = -1;
#ifdef _WIN32
    HANDLE lock = INVALID_HANDLE_VALUE;
    OVERLAPPED offset{};
    ~Impl() {
        if (document >= 0) closeFile(document);
        if (lock != INVALID_HANDLE_VALUE) { if (acquired) UnlockFileEx(lock, 0, 1, 0, &offset); CloseHandle(lock); }
    }
#else
    int lock = -1;
#ifdef __ANDROID__
    document_scope::AndroidDocumentScope* androidScope = nullptr;
#endif
#ifdef __APPLE__
    void* securityScope = nullptr;
#endif
    ~Impl() {
#ifdef __ANDROID__
        if (androidScope) {
            try { std::string code, message; document_scope::closeAndroidUri(androidScope, {}, false, code, message); }
            catch (...) {}
        } else
#endif
        if (document >= 0) closeFile(document);
#ifdef __APPLE__
        if (securityScope) document_scope::release(securityScope);
#endif
        if (lock >= 0) { if (acquired) ::flock(lock, LOCK_UN); ::close(lock); }
    }
#endif
};
ScopedDocumentAccessLease::ScopedDocumentAccessLease() : impl_(std::make_unique<Impl>()) {}
ScopedDocumentAccessLease::~ScopedDocumentAccessLease() = default;
DocumentLeaseResult ScopedDocumentAccessLease::execute(const DocumentLeaseRequest& request) {
    if (request.action == DocumentLeaseAction::Release) {
        if (!impl_->acquired) return error<DocumentLeaseResult>("not_acquired", "No document lease is active");
        auto result = success<DocumentLeaseResult>();
        bool errorSignaled = false;
#ifdef __ANDROID__
        if (impl_->androidScope) {
            std::string code, message;
            auto* scope = impl_->androidScope;
            impl_->androidScope = nullptr; impl_->document = -1;
            errorSignaled = true;
            if (!document_scope::closeAndroidUri(scope, request.releaseError, request.releaseCheckPeer, code, message)) {
                result.ok = false; result.code = std::move(code); result.message = std::move(message);
            }
        } else
#endif
        if (impl_->document >= 0) {
            const int status = closeFile(impl_->document);
            const int closeError = errno;
            impl_->document = -1;
            if (status) {
                result.ok = false; result.code = "close_failed";
                result.message = std::error_code(closeError, std::generic_category()).message();
            }
        }
#ifdef _WIN32
        if (impl_->lock != INVALID_HANDLE_VALUE) {
            if (!UnlockFileEx(impl_->lock, 0, 1, 0, &impl_->offset) && result.ok) {
                result.ok = false; result.code = "unlock_failed"; result.message = std::system_category().message(GetLastError());
            }
            if (!CloseHandle(impl_->lock) && result.ok) {
                result.ok = false; result.code = "close_failed"; result.message = std::system_category().message(GetLastError());
            }
            impl_->lock = INVALID_HANDLE_VALUE;
        }
#else
#ifdef __APPLE__
        if (impl_->securityScope) { document_scope::release(impl_->securityScope); impl_->securityScope = nullptr; }
#endif
        if (impl_->lock >= 0) {
            if (::flock(impl_->lock, LOCK_UN) && result.ok) {
                result.ok = false; result.code = "unlock_failed"; result.message = std::error_code(errno, std::generic_category()).message();
            }
            if (::close(impl_->lock) && result.ok) {
                result.ok = false; result.code = "close_failed"; result.message = std::error_code(errno, std::generic_category()).message();
            }
            impl_->lock = -1;
        }
#endif
        impl_->acquired = false; impl_->retired = true;
        if (!request.releaseError.empty() && !errorSignaled && result.ok) {
            result.ok = false; result.code = "error_signal_unavailable";
            result.message = "This document authority has no provider error channel";
        }
        if (request.releaseCheckPeer && !errorSignaled && result.ok) {
            result.ok = false; result.code = "peer_check_unavailable";
            result.message = "This document authority has no provider peer-error channel";
        }
        return result;
    }
    if (request.action != DocumentLeaseAction::Acquire)
        return error<DocumentLeaseResult>("invalid_action", "Unknown document lease action");
#ifdef __EMSCRIPTEN__
    // Emscripten's libc flock stub returns success without acquiring a lock.
    // Do not advertise a lease that cannot coordinate competing clients.
    return error<DocumentLeaseResult>("unsupported_lock", "The WebAssembly filesystem does not provide an enforced document lock");
#endif
    if (impl_->retired) return error<DocumentLeaseResult>("already_released", "This lease has already been released");
    if (impl_->acquired) return error<DocumentLeaseResult>("already_acquired", "This lease already owns a lock");
    const bool suppliedDescriptor = request.inputDescriptor >= 0;
    const bool androidUri = !request.androidUri.empty(), windowsToken = !request.windowsToken.empty();
    const int externalSources = int(suppliedDescriptor) + int(androidUri) + int(windowsToken);
    if (externalSources > 1 || (!androidUri && (request.androidEnvironment || request.androidResolver || !request.androidMode.empty())) ||
        (!windowsToken && request.windowsAccessList))
        return error<DocumentLeaseResult>("invalid_request", "Choose exactly one document authority");
    if (!validPath(request.lockFile) || (externalSources && (!request.document.empty() || !request.bookmark.empty())) ||
        (!externalSources && (!validPath(request.document) || request.document == request.lockFile)))
        return error<DocumentLeaseResult>("invalid_path", "Provide a lock file and one explicit document authority");
    if (request.lock != DocumentLock::Shared && request.lock != DocumentLock::Exclusive)
        return error<DocumentLeaseResult>("invalid_lock", "Unknown lock mode");
#ifndef __ANDROID__
    if (androidUri) return error<DocumentLeaseResult>("unsupported_scope", "Android document URIs require Android");
#endif
#ifndef _WIN32
    if (windowsToken) return error<DocumentLeaseResult>("unsupported_scope", "Windows access tokens require Windows");
#endif
    auto candidate = std::make_unique<Impl>();
    if (!request.bookmark.empty()) {
#ifdef __APPLE__
        std::string code, message;
        candidate->securityScope = document_scope::acquire(request.document, request.bookmark, code, message);
        if (!candidate->securityScope) return error<DocumentLeaseResult>(std::move(code), std::move(message));
#else
        return error<DocumentLeaseResult>("unsupported_scope", "Apple security-scoped bookmarks are unavailable on this platform");
#endif
    }
#ifdef _WIN32
    // Acquire the explicit coordination lock before opening a provider: some
    // platform modes can modify a document as soon as it is opened.
    candidate->lock = CreateFileW(request.lockFile.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (candidate->lock == INVALID_HANDLE_VALUE) return error<DocumentLeaseResult>("lock_open_failed", std::system_category().message(GetLastError()));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(candidate->lock, &info) || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
        return error<DocumentLeaseResult>("invalid_lock", "Lock must be an existing regular file");
    const auto flags = LOCKFILE_FAIL_IMMEDIATELY | (request.lock == DocumentLock::Exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0);
    if (!LockFileEx(candidate->lock, flags, 0, 1, 0, &candidate->offset)) {
        const auto code = GetLastError();
        return error<DocumentLeaseResult>(code == ERROR_LOCK_VIOLATION ? "lock_unavailable" : "lock_failed", std::system_category().message(code));
    }
    candidate->acquired = true;
    HANDLE document = INVALID_HANDLE_VALUE;
    if (windowsToken) {
        std::string code, message;
        candidate->document = document_scope::openWindowsToken(request.windowsAccessList, request.windowsToken,
            request.writeAccess, code, message);
        if (candidate->document < 0) return error<DocumentLeaseResult>(std::move(code), std::move(message));
        document = reinterpret_cast<HANDLE>(_get_osfhandle(candidate->document));
    } else if (suppliedDescriptor) {
        candidate->document = _dup(request.inputDescriptor);
        if (candidate->document < 0) return error<DocumentLeaseResult>("invalid_descriptor", std::error_code(errno, std::generic_category()).message());
        document = reinterpret_cast<HANDLE>(_get_osfhandle(candidate->document));
        HANDLE checked = INVALID_HANDLE_VALUE;
        const DWORD desired = request.writeAccess ? GENERIC_WRITE : GENERIC_READ;
        if (!DuplicateHandle(GetCurrentProcess(), document, GetCurrentProcess(), &checked, desired, FALSE, 0))
            return error<DocumentLeaseResult>("scope_denied", "The supplied document handle lacks the requested access mode");
        CloseHandle(checked);
    } else {
        document = CreateFileW(request.document.c_str(), GENERIC_READ | (request.writeAccess ? GENERIC_WRITE : 0),
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (document == INVALID_HANDLE_VALUE) {
            const auto code = GetLastError();
            return error<DocumentLeaseResult>((code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) ? "not_found" : "document_open_failed", std::system_category().message(code));
        }
        candidate->document = _open_osfhandle(reinterpret_cast<intptr_t>(document),
            (request.writeAccess ? _O_RDWR : _O_RDONLY) | _O_BINARY | _O_NOINHERIT);
        if (candidate->document < 0) { CloseHandle(document); return error<DocumentLeaseResult>("document_open_failed", "Cannot adopt document handle"); }
    }
    BY_HANDLE_FILE_INFORMATION documentInfo{};
    const bool documentHasIdentity = GetFileInformationByHandle(document, &documentInfo) != 0;
    if ((!externalSources && !documentHasIdentity) || (documentHasIdentity && (documentInfo.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))))
        return error<DocumentLeaseResult>("invalid_document", "Document must be accessible and not a directory or link");
    if (documentHasIdentity && info.dwVolumeSerialNumber == documentInfo.dwVolumeSerialNumber && info.nFileIndexHigh == documentInfo.nFileIndexHigh && info.nFileIndexLow == documentInfo.nFileIndexLow)
        return error<DocumentLeaseResult>("invalid_lock", "Lock and document must be different files");
#else
    candidate->lock = ::open(request.lockFile.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (candidate->lock < 0) return error<DocumentLeaseResult>("lock_open_failed", std::error_code(errno, std::generic_category()).message());
    struct stat info{};
    if (::fstat(candidate->lock, &info) || !S_ISREG(info.st_mode)) return error<DocumentLeaseResult>("invalid_lock", "Lock must be an existing regular file");
    const int operation = (request.lock == DocumentLock::Exclusive ? LOCK_EX : LOCK_SH) | LOCK_NB;
    while (::flock(candidate->lock, operation)) {
        if (errno == EINTR) continue;
        return error<DocumentLeaseResult>((errno == EWOULDBLOCK || errno == EAGAIN) ? "lock_unavailable" : "lock_failed", std::error_code(errno, std::generic_category()).message());
    }
    candidate->acquired = true;
    if (androidUri) {
#ifdef __ANDROID__
        std::string code, message;
        const std::string mode = request.androidMode.empty() ? (request.writeAccess ? "rw" : "r") : request.androidMode;
        if ((mode == "r") == request.writeAccess)
            return error<DocumentLeaseResult>("invalid_mode", "Android mode must match the requested access");
        candidate->androidScope = document_scope::openAndroidUri(request.androidEnvironment, request.androidResolver,
            request.androidUri, mode, candidate->document, code, message);
        if (!candidate->androidScope) return error<DocumentLeaseResult>(std::move(code), std::move(message));
        const int flags = ::fcntl(candidate->document, F_GETFD);
        if (flags < 0 || ::fcntl(candidate->document, F_SETFD, flags | FD_CLOEXEC) < 0)
            return error<DocumentLeaseResult>("document_open_failed", std::error_code(errno, std::generic_category()).message());
#endif
    } else {
        candidate->document = suppliedDescriptor ? ::fcntl(request.inputDescriptor, F_DUPFD_CLOEXEC, 0)
            : ::open(request.document.c_str(), (request.writeAccess ? O_RDWR : O_RDONLY) | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    }
    if (candidate->document < 0) return error<DocumentLeaseResult>(suppliedDescriptor ? "invalid_descriptor" : errno == ENOENT ? "not_found" : "document_open_failed", std::error_code(errno, std::generic_category()).message());
    if (externalSources) {
        const int flags = ::fcntl(candidate->document, F_GETFL);
        if (flags < 0) return error<DocumentLeaseResult>("invalid_descriptor", std::error_code(errno, std::generic_category()).message());
#ifdef O_PATH
        if (flags & O_PATH) return error<DocumentLeaseResult>("scope_denied", "A path-only descriptor cannot read or write the document");
#endif
        const int access = flags & O_ACCMODE;
        if ((request.writeAccess && access == O_RDONLY) || (!request.writeAccess && access == O_WRONLY))
            return error<DocumentLeaseResult>("scope_denied", "The supplied document descriptor lacks the requested access mode");
    }
    struct stat documentInfo{};
    const bool documentValid = !::fstat(candidate->document, &documentInfo) && !S_ISDIR(documentInfo.st_mode) &&
        (externalSources || S_ISREG(documentInfo.st_mode));
    if (!documentValid) return error<DocumentLeaseResult>("invalid_document", "Document must be accessible and not a directory");
    if (info.st_dev == documentInfo.st_dev && info.st_ino == documentInfo.st_ino)
        return error<DocumentLeaseResult>("invalid_lock", "Lock and document must be different files");
#endif
    impl_ = std::move(candidate);
    auto result = success<DocumentLeaseResult>();
    result.descriptor = impl_->document;
    return result;
}

StreamedWriteResult StreamedFilePublication::execute(int descriptor, std::span<const std::byte> bytes) const { return writeChunk(descriptor, bytes); }
DocumentResult AtomicOutputCommit::execute(const fs::path& stage, const fs::path& destination, bool overwrite) const {
    try { return commit(stage, destination, overwrite); }
    catch (const std::exception& e) { return error<DocumentResult>("atomic_commit_failed", e.what()); }
}
LinkedAssetProbeResult LinkedAssetFileProbe::execute(const fs::path& path, std::uint64_t maximum, std::optional<std::string> expected) const {
    try {
        if (!validPath(path)) return error<LinkedAssetProbeResult>("invalid_path", "An absolute normalized file path is required");
        std::error_code ec;
        if (!regularPath(path, ec)) {
            if (ec == std::errc::no_such_file_or_directory) return error<LinkedAssetProbeResult>("not_found", "File does not exist");
            return error<LinkedAssetProbeResult>("invalid_source", ec ? ec.message() : "Source must be a regular file, not a link");
        }
        const auto initialSize = fs::file_size(path, ec);
        if (ec) return error<LinkedAssetProbeResult>("read_failed", ec.message());
        if (initialSize > maximum) return error<LinkedAssetProbeResult>("limit_exceeded", "File exceeds the caller's limit");
        const auto initialTime = fs::last_write_time(path, ec);
        if (ec) return error<LinkedAssetProbeResult>("read_failed", ec.message());
        std::ifstream file(path, std::ios::binary);
        if (!file) return error<LinkedAssetProbeResult>("read_failed", "Cannot open the source file");
        detail::Sha256 hash;
        auto result = success<LinkedAssetProbeResult>();
        std::array<char, 65536> buffer{};
        while (file) {
            file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            const auto count = static_cast<std::size_t>(file.gcount());
            if (count > maximum || result.size > maximum - count) return error<LinkedAssetProbeResult>("limit_exceeded", "File exceeds the caller's limit");
            hash.update(std::as_bytes(std::span(buffer.data(), count)));
            result.size += count;
        }
        if (!file.eof()) return error<LinkedAssetProbeResult>("read_failed", "Failed while reading the source file");
        const auto finalSize = fs::file_size(path, ec);
        if (ec) return error<LinkedAssetProbeResult>("changed_during_probe", ec.message());
        const auto finalTime = fs::last_write_time(path, ec);
        if (ec || initialSize != finalSize || result.size != initialSize || initialTime != finalTime)
            return error<LinkedAssetProbeResult>("changed_during_probe", "File changed during the probe");
        result.sha256 = hash.hexDigest();
        result.matches = !expected || *expected == result.sha256;
        if (!result.matches) { result.ok = false; result.code = "hash_mismatch"; result.message = "Observed hash differs from the expected hash"; }
        return result;
    } catch (const std::exception& e) { return error<LinkedAssetProbeResult>("read_failed", e.what()); }
}

PresetResult PresetFileStore::execute(const PresetRequest& request) const {
    try {
        if (request.action == PresetAction::Read) {
            std::vector<std::byte> input;
            const auto overhead = request.encoding == PresetEncoding::Versioned ? maximumHeader + 32 : 0;
            const auto maximum = request.maximumBytes > UINT64_MAX - overhead ? UINT64_MAX : request.maximumBytes + overhead;
            const auto read = readBounded(request.path, maximum, input);
            if (!read.ok) return error<PresetResult>(read.code, read.message);
            try { return decodePreset(request, input); }
            catch (const Json::exception& e) { return error<PresetResult>("invalid_preset", e.what()); }
        }
        if (request.action != PresetAction::Write) return error<PresetResult>("invalid_action", "Unknown preset action");
        if (!validPath(request.path) || !validPath(request.stage) || request.path == request.stage)
            return error<PresetResult>("invalid_path", "Distinct absolute normalized stage and destination paths are required");
        std::vector<std::byte> encoded;
        const auto encodedResult = encodePreset(request, encoded);
        if (!encodedResult.ok) return error<PresetResult>(encodedResult.code, encodedResult.message);
        const int fd = createStage(request.stage);
        if (fd < 0) return error<PresetResult>(errno == EEXIST ? "stage_exists" : "stage_open_failed", std::error_code(errno, std::generic_category()).message());
        StageGuard stage{request.stage, fd};
        auto write = writeChunk(fd, encoded);
        if (write.ok && syncFile(fd)) { write.ok = false; write.code = "sync_failed"; write.message = std::error_code(errno, std::generic_category()).message(); }
        if (stage.close() && write.ok) { write.ok = false; write.code = "close_failed"; write.message = std::error_code(errno, std::generic_category()).message(); }
        if (!write.ok) return error<PresetResult>(write.code, write.message);
        const auto published = commit(request.stage, request.path, request.overwrite);
        if (!published.ok) return error<PresetResult>(published.code, published.message);
        stage.remove = false;
        auto result = success<PresetResult>(); result.name = request.name; result.format = request.format; result.bytes = request.bytes; return result;
    } catch (const std::exception& e) { return error<PresetResult>("preset_failed", e.what()); }
}
} // namespace iiFileProvider::native
