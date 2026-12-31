#include "DocumentWorkflowsC.h"
#include "DocumentWorkflows.h"
#include <nlohmann/json.hpp>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <new>

namespace {
using namespace iiFileProvider::native;
using Json = nlohmann::json;
namespace fs = std::filesystem;

fs::path path(const Json& value, const char* key) {
    const auto text = value.at(key).get<std::string>();
    std::u8string utf8;
    utf8.reserve(text.size());
    for (unsigned char character : text) utf8.push_back(static_cast<char8_t>(character));
    return fs::path(utf8);
}
std::string pathString(const fs::path& value) {
    const auto utf8 = value.u8string();
    return {reinterpret_cast<const char*>(utf8.data()), utf8.size()};
}
Json diagnostic(const DocumentResult& value) {
    return {{"ok", value.ok}, {"code", value.code}, {"message", value.message}};
}
int response(Json value, std::span<const std::byte> payload, iifp_document_response* output) {
    if (!output) return -1;
    output->json = nullptr; output->payload = nullptr; output->payload_size = 0;
    const auto text = value.dump();
    output->json = static_cast<char*>(std::malloc(text.size() + 1));
    if (!output->json) return -1;
    std::memcpy(output->json, text.c_str(), text.size() + 1);
    if (!payload.empty()) {
        output->payload = static_cast<uint8_t*>(std::malloc(payload.size()));
        if (!output->payload) { std::free(output->json); output->json = nullptr; return -1; }
        std::memcpy(output->payload, payload.data(), payload.size());
        output->payload_size = payload.size();
    }
    return 0;
}
int badRequest(const char* message, iifp_document_response* output) noexcept {
    try { return response({{"ok", false}, {"code", "invalid_request"}, {"message", message}}, {}, output); }
    catch (...) { return -1; }
}
std::span<const std::byte> inputBytes(const uint8_t* data, size_t size) {
    if (!data && size) throw std::invalid_argument("A payload pointer is required for nonempty data");
    return {reinterpret_cast<const std::byte*>(data), size};
}
}
extern "C" {
int iifp_document_execute(const char* request_json, const uint8_t* payload, size_t payload_size, iifp_document_response* output) {
    try {
        if (!request_json) return badRequest("Request JSON is required", output);
        const auto request = Json::parse(request_json);
        const auto bytes = inputBytes(payload, payload_size);
        const auto operation = request.at("operation").get<std::string>();
        if (operation == "save_destination" || operation == "export_destination") {
            const auto directory = path(request, "directory");
            const auto name = request.at("name").get<std::string>();
            const auto format = request.at("format").get<std::string>();
            const auto overwrite = request.at("overwrite").get<bool>();
            auto result = operation == "save_destination" ? NamedSaveDestination{}.execute(directory, name, format, overwrite)
                : NamedExportDestination{}.execute(directory, name, format, overwrite);
            auto body = diagnostic(result);
            body.update({{"path", pathString(result.path)}, {"format", result.format}, {"overwrite", result.overwrite}});
            return response(body, {}, output);
        }
        if (operation == "stream") {
            const auto result = StreamedFilePublication{}.execute(request.at("descriptor").get<int>(), bytes);
            auto body = diagnostic(result); body["bytes_written"] = result.bytesWritten;
            return response(body, {}, output);
        }
        if (operation == "commit") return response(diagnostic(AtomicOutputCommit{}.execute(
            path(request, "stage"), path(request, "destination"), request.at("overwrite").get<bool>())), {}, output);
        if (operation == "probe") {
            std::optional<std::string> expected;
            if (request.contains("expected_sha256") && !request.at("expected_sha256").is_null()) expected = request.at("expected_sha256").get<std::string>();
            const auto result = LinkedAssetFileProbe{}.execute(path(request, "path"), request.at("limit").get<uint64_t>(), expected);
            auto body = diagnostic(result); body.update({{"size", result.size}, {"sha256", result.sha256}, {"matches", result.matches}});
            return response(body, {}, output);
        }
        if (operation == "preset") {
            PresetRequest input;
            const auto action = request.at("action").get<std::string>();
            const auto encoding = request.at("encoding").get<std::string>();
            if (action != "read" && action != "write") return badRequest("Unknown preset action", output);
            if (encoding != "raw" && encoding != "versioned") return badRequest("Unknown preset encoding", output);
            input.action = action == "read" ? PresetAction::Read : PresetAction::Write;
            input.encoding = encoding == "raw" ? PresetEncoding::Raw : PresetEncoding::Versioned;
            input.path = path(request, "path");
            if (request.contains("stage") && !request.at("stage").is_null()) input.stage = path(request, "stage");
            input.name = request.value("name", std::string{});
            input.format = request.value("format", std::string{});
            input.maximumBytes = request.at("limit").get<uint64_t>();
            input.overwrite = request.value("overwrite", false);
            input.bytes.assign(bytes.begin(), bytes.end());
            const auto result = PresetFileStore{}.execute(input);
            auto body = diagnostic(result); body.update({{"name", result.name}, {"format", result.format}});
            return response(body, result.bytes, output);
        }
        return badRequest("Unknown document operation", output);
    } catch (const std::exception& e) { return badRequest(e.what(), output); }
    catch (...) { return badRequest("Unexpected native error", output); }
}
void* iifp_document_lease_create(void) { try { return new ScopedDocumentAccessLease(); } catch (...) { return nullptr; } }
int iifp_document_lease_execute(void* lease, const char* request_json, const uint8_t* bookmark,
                                size_t bookmark_size, iifp_document_response* output) {
    try {
        if (!lease || !request_json) return badRequest("Lease and request are required", output);
        const auto request = Json::parse(request_json);
        const auto mode = request.at("lock").get<std::string>();
        if (mode != "shared" && mode != "exclusive") return badRequest("Unknown lock mode", output);
        const auto data = inputBytes(bookmark, bookmark_size);
        DocumentLeaseRequest input;
        if (request.contains("document") && !request.at("document").is_null()) input.document = path(request, "document");
        input.lockFile = path(request, "lock_file");
        input.lock = mode == "shared" ? DocumentLock::Shared : DocumentLock::Exclusive;
        input.bookmark.assign(data.begin(), data.end());
        input.inputDescriptor = request.value("descriptor", -1);
        input.androidUri = request.value("android_uri", std::string{});
        input.androidMode = request.value("android_mode", std::string{});
        input.windowsToken = request.value("windows_token", std::string{});
        const auto environment = request.value("android_environment", uint64_t{});
        const auto resolver = request.value("android_resolver", uint64_t{});
        const auto accessList = request.value("windows_access_list", uint64_t{});
        if (environment > UINTPTR_MAX || resolver > UINTPTR_MAX || accessList > UINTPTR_MAX)
            return badRequest("Platform pointer is out of range", output);
        input.androidEnvironment = reinterpret_cast<void*>(static_cast<uintptr_t>(environment));
        input.androidResolver = reinterpret_cast<void*>(static_cast<uintptr_t>(resolver));
        input.windowsAccessList = reinterpret_cast<void*>(static_cast<uintptr_t>(accessList));
        input.writeAccess = request.value("write_access", false);
        const auto result = static_cast<ScopedDocumentAccessLease*>(lease)->execute(input);
        auto body = diagnostic(result); body["descriptor"] = result.descriptor;
        return response(body, {}, output);
    } catch (const std::exception& e) { return badRequest(e.what(), output); }
    catch (...) { return badRequest("Unexpected native error", output); }
}
int iifp_document_lease_release(void* lease, const uint8_t* failure, size_t failure_size, int check_peer, iifp_document_response* output) {
    try {
        if (!lease) return badRequest("Lease is required", output);
        DocumentLeaseRequest request;
        request.action = DocumentLeaseAction::Release;
        request.releaseCheckPeer = check_peer != 0;
        const auto data = inputBytes(failure, failure_size);
        if (!data.empty()) request.releaseError.assign(reinterpret_cast<const char*>(data.data()), data.size());
        return response(diagnostic(static_cast<ScopedDocumentAccessLease*>(lease)->execute(request)), {}, output);
    } catch (const std::exception& e) { return badRequest(e.what(), output); }
    catch (...) { return badRequest("Unexpected native error", output); }
}
void iifp_document_lease_destroy(void* lease) { delete static_cast<ScopedDocumentAccessLease*>(lease); }
void iifp_document_response_free(iifp_document_response* value) {
    if (value) { std::free(value->json); std::free(value->payload); value->json = nullptr; value->payload = nullptr; value->payload_size = 0; }
}
}
