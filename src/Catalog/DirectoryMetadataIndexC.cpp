#include "DirectoryMetadataIndexC.h"
#include "DirectoryMetadataIndex.h"
#include <nlohmann/json.hpp>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>

namespace {
using Json=nlohmann::json;
using iiFileProvider::DirectoryMetadataIndex;
thread_local std::string lastError;
/// Own one C++ metadata index behind the stable opaque C handle.
struct Handle { std::unique_ptr<DirectoryMetadataIndex> index; };
/// Convert only nonnegative JSON integers; floats and wrapped negatives fail.
std::uint64_t unsignedField(const Json &request,const char *name,std::uint64_t fallback) {
    if(!request.contains(name))return fallback;
    const auto &value=request.at(name);
    if(!value.is_number_unsigned() && (!value.is_number_integer() || value.get<std::int64_t>()<0))
        throw std::invalid_argument("metadata range must be a nonnegative integer");
    return value.get<std::uint64_t>();
}
/// Encode a bounded byte range for the versioned JSON boundary.
std::string hexadecimal(const std::vector<std::byte> &bytes) {
    constexpr char digits[]="0123456789abcdef";
    std::string result;result.reserve(bytes.size()*2);
    for(const auto byte:bytes) {const auto value=std::to_integer<unsigned>(byte);result+=digits[value>>4];result+=digits[value&15];}
    return result;
}
/// Validate the versioned request and invoke only the named metadata operation.
Json dispatch(DirectoryMetadataIndex &index,const char *raw) {
    if(!raw || std::strlen(raw)>1024*1024)throw std::invalid_argument("invalid metadata request");
    const auto request=Json::parse(raw);
    if(!request.is_object() || request.value("schemaVersion",0)!=1 || !request.contains("operation") || !request["operation"].is_string())
        throw std::invalid_argument("invalid metadata request envelope");
    const auto operation=request["operation"].get<std::string>();
    if(operation=="paths")return {{"paths",index.paths()}};
    if(operation=="pathsPage") {
        const auto limit=unsignedField(request,"limit",256);
        if(limit>1024)throw std::invalid_argument("metadata page limit exceeds 1024");
        const auto page=index.pathsPage(request.value("after",std::string{}),std::size_t(limit));
        return {{"paths",page.paths},{"next",page.next?Json(*page.next):Json(nullptr)}};
    }
    const auto asset=request.at("asset").get<std::string>();
    if(operation=="contains")return {{"indexed",index.contains(asset)}};
    if(operation=="read") {const auto value=index.read(asset); return {{"document",value?Json(*value):Json(nullptr)}};}
    if(operation=="observeAsset")return {{"document",index.observeAsset(asset)}};
    if(operation=="indexAsset")return {{"document",index.indexAsset(asset)}};
    if(operation=="currentHash") {const auto hash=index.currentHash(asset);return {{"sha256",hash?Json(*hash):Json(nullptr)}};}
    if(operation=="relocateAsset")return {{"document",index.relocateAsset(asset,request.at("destination").get<std::string>(),
                                                                            request.at("expected").get<std::string>())}};
    if(operation=="inspectAsset") {
        const auto state=index.inspectAsset(asset);
        return {{"identity",state.identity},{"contentVersion",state.contentVersion},{"size",state.size}};
    }
    if(operation=="inspectReplacement") {
        const auto state=index.inspectReplacement(asset,request.at("expected").get<std::string>());
        return {{"identity",state.identity},{"contentVersion",state.contentVersion},{"size",state.size}};
    }
    if(operation=="rebindReplacement") {
        const auto &value=request.at("candidate");
        const iiFileProvider::DirectoryAssetState candidate{value.at("identity").get<std::string>(),
            value.at("contentVersion").get<std::string>(),unsignedField(value,"size",0)};
        return {{"document",index.rebindReplacement(asset,request.at("expected").get<std::string>(),candidate)}};
    }
    if(operation=="readAsset") {
        const auto maximum=unsignedField(request,"maximumBytes",256*1024);
        if(maximum>1024*1024)throw std::invalid_argument("asset range exceeds 1 MiB");
        const auto chunk=index.readAsset(asset,unsignedField(request,"offset",0),std::size_t(maximum),
                                         request.value("expected",std::string{}));
        return {{"bytesHex",hexadecimal(chunk.bytes)},{"offset",chunk.offset},{"size",chunk.size},{"identity",chunk.identity},
                {"contentVersion",chunk.contentVersion},{"eof",chunk.eof}};
    }
    if(operation=="put") {
        const auto value=request.at("document").get<std::string>();
        std::optional<std::string> expected;
        if(request.contains("expected"))expected=request.at("expected").get<std::string>();
        index.put(asset,value,expected);return {{"stored",true}};
    }
    if(operation=="erase")return {{"removed",index.erase(asset,request.at("expected").get<std::string>())}};
    throw std::invalid_argument("unknown metadata operation");
}
}
/// Expose the contract version without allocating a store.
extern "C" int iifp_directory_metadata_api_version(void) { return 1; }
/// Convert open errors to a thread-local message at the C boundary.
extern "C" void *iifp_directory_metadata_open(const char *root,int mode) {
    lastError.clear();
    try {
        if(!root || !*root || mode<0 || mode>2)throw std::invalid_argument("invalid metadata root or mode");
        const std::string value(root); (void)Json(value).dump();
        auto owner=std::make_unique<Handle>();
        owner->index=std::make_unique<DirectoryMetadataIndex>(std::filesystem::path(std::u8string(value.begin(),value.end())),
            mode==0?DirectoryMetadataIndex::Access::ReadOnly:mode==1?DirectoryMetadataIndex::Access::ReadWrite:DirectoryMetadataIndex::Access::Create);
        return owner.release();
    } catch(const std::exception &error) {lastError=error.what();} catch(...) {lastError="metadata index open failed";}
    return nullptr;
}
/// Release an opaque C owner and its SQLite connection.
extern "C" void iifp_directory_metadata_close(void *handle) { delete static_cast<Handle *>(handle); }
/// Copy the JSON result into an independently owned allocation for FFI callers.
extern "C" char *iifp_directory_metadata_call(void *handle,const char *request) {
    lastError.clear();
    try {
        if(!handle)throw std::invalid_argument("metadata index is closed");
        const auto result=dispatch(*static_cast<Handle *>(handle)->index,request).dump();
        auto *copy=static_cast<char *>(std::malloc(result.size()+1)); if(!copy)throw std::bad_alloc();
        std::memcpy(copy,result.c_str(),result.size()+1);return copy;
    } catch(const std::exception &error) {lastError=error.what();} catch(...) {lastError="metadata operation failed";}
    return nullptr;
}
/// Free only responses allocated by this C interface.
extern "C" void iifp_directory_metadata_free(char *response) { std::free(response); }
/// Keep error ownership inside the native library and the current thread.
extern "C" const char *iifp_directory_metadata_last_error(void) { return lastError.c_str(); }
