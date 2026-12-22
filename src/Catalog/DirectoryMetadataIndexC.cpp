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
/// Decode account-scoped evidence without authenticating its origin.
iiFileProvider::ReplicaMetadataProof replicaProof(const Json &proof) {
    if(!proof.is_object() || !proof.contains("assetSize") || !proof.contains("documentSize"))
        throw std::invalid_argument("invalid replica binding proof");
    return {proof.at("accountScope").get<std::string>(),proof.at("hostPeer").get<std::string>(),
        proof.at("container").get<std::string>(),proof.at("authority").get<std::string>(),
        proof.at("assetRevision").get<std::string>(),proof.at("documentRevision").get<std::string>(),
        proof.at("assetHash").get<std::string>(),proof.at("documentHash").get<std::string>(),
        unsignedField(proof,"assetSize",0),unsignedField(proof,"documentSize",0)};
}
/// Return public evidence as data, never as proof that a host is authenticated.
Json replicaProofJson(const std::optional<iiFileProvider::ReplicaMetadataProof> &value) {
    if(!value)return nullptr;
    const auto &proof=*value;
    return {{"accountScope",proof.accountScope},{"hostPeer",proof.hostPeer},{"container",proof.container},
            {"authority",proof.authority},{"assetRevision",proof.assetRevision},{"documentRevision",proof.documentRevision},
            {"assetHash",proof.assetHash},{"documentHash",proof.documentHash},
            {"assetSize",proof.assetSize},{"documentSize",proof.documentSize}};
}
/// Validate the versioned request and invoke only the named metadata operation.
Json dispatch(DirectoryMetadataIndex &index,const char *raw) {
    if(!raw || std::strlen(raw)>4*1024*1024)throw std::invalid_argument("invalid metadata request");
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
    if(operation=="reconcileMissing") {
        const auto roots=request.at("roots").get<std::vector<std::string>>();
        const auto result=index.reconcileMissing(roots);
        return {{"removed",result.removed},{"relocated",result.relocated}};
    }
    if(operation=="finalizeErasures") {
        const auto &items=request.at("entries");
        if(!items.is_array() || items.size()>250000)throw std::invalid_argument("invalid metadata erasure entries");
        std::vector<iiFileProvider::DirectoryMetadataErasure> entries;entries.reserve(items.size());
        for(const auto &item:items)entries.push_back({item.at("asset").get<std::string>(),item.at("expected").get<std::string>()});
        index.finalizeErasures(entries);return {{"finalized",true}};
    }
    if(operation=="replicaEdit") {
        const auto action=request.at("action").get<std::string>();
        iiFileProvider::ReplicaEditRequest edit;
        if(action=="stage")edit.action=iiFileProvider::ReplicaEditRequest::Action::Stage;
        else if(action=="inspect")edit.action=iiFileProvider::ReplicaEditRequest::Action::Inspect;
        else if(action=="page")edit.action=iiFileProvider::ReplicaEditRequest::Action::Page;
        else if(action=="acknowledge")edit.action=iiFileProvider::ReplicaEditRequest::Action::Acknowledge;
        else throw std::invalid_argument("invalid replica edit action");
        edit.asset=request.value("asset",std::string{});edit.document=request.value("document",std::string{});
        edit.expected=request.value("expected",std::string{});edit.cursor=request.value("cursor",std::string{});
        const auto limit=unsignedField(request,"limit",128);
        if(limit>1024)throw std::invalid_argument("replica edit page limit exceeds 1024");
        edit.limit=std::size_t(limit);const auto result=index.replicaEdit(edit);
        Json base=nullptr;
        if(result.base) {
            const auto &proof=*result.base;
            base={{"accountScope",proof.accountScope},{"hostPeer",proof.hostPeer},{"container",proof.container},
                  {"authority",proof.authority},{"assetRevision",proof.assetRevision},{"documentRevision",proof.documentRevision},
                  {"assetHash",proof.assetHash},{"documentHash",proof.documentHash},
                  {"assetSize",proof.assetSize},{"documentSize",proof.documentSize}};
        }
        return {{"found",result.found},{"applicable",result.applicable},{"acknowledged",result.acknowledged},
                {"asset",result.asset},{"document",result.document},
                {"confirmedDocument",result.confirmedDocument},
                {"base",base},{"assets",result.assets},{"next",result.next?Json(*result.next):Json(nullptr)}};
    }
    const auto asset=request.at("asset").get<std::string>();
    if(operation=="hostMetadataEditPending")return {{"pending",index.hostMetadataEditPending(asset)}};
    if(operation=="validateHostMetadataEdit") {
        DirectoryMetadataIndex::validateHostMetadataEdit(asset,request.at("expected").get<std::string>(),
                                                          request.at("document").get<std::string>());
        return {{"valid",true}};
    }
    if(operation=="replicaRebind") {
        using Request=iiFileProvider::ReplicaRebindRequest;
        using Phase=iiFileProvider::ReplicaRebindResult::Phase;
        Request rebind;rebind.asset=asset;
        const auto action=request.at("action").get<std::string>();
        if(action=="prepare")rebind.action=Request::Action::Prepare;
        else if(action=="inspect")rebind.action=Request::Action::Inspect;
        else if(action=="publish")rebind.action=Request::Action::Publish;
        else if(action=="bind")rebind.action=Request::Action::Bind;
        else if(action=="finalize")rebind.action=Request::Action::Finalize;
        else if(action=="complete")rebind.action=Request::Action::Complete;
        else if(action=="abort")rebind.action=Request::Action::Abort;
        else throw std::invalid_argument("invalid replica rebind action");
        rebind.operation=request.at("rebindOperation").get<std::string>();
        rebind.document=request.value("document",std::string{});
        if(request.contains("accepted") && !request["accepted"].is_null())rebind.accepted=replicaProof(request.at("accepted"));
        const auto result=index.replicaRebind(rebind);
        const char *phase="conflict";
        switch(result.phase) {
            case Phase::Absent:phase="absent";break;
            case Phase::Prepared:phase="prepared";break;
            case Phase::Published:phase="published";break;
            case Phase::Bound:phase="bound";break;
            case Phase::Completed:phase="completed";break;
            case Phase::Aborted:phase="aborted";break;
            case Phase::Conflict:break;
        }
        return {{"phase",phase},{"previousDocument",result.previousDocument},{"document",result.document},
                {"documentIdentity",result.documentIdentity},{"previous",replicaProofJson(result.previous)},
                {"accepted",replicaProofJson(result.accepted)}};
    }
    if(operation=="hostMetadataEdit") {
        using Request=iiFileProvider::HostMetadataEditRequest;
        using Phase=iiFileProvider::HostMetadataEditResult::Phase;
        Request edit;edit.asset=asset;
        const auto action=request.at("action").get<std::string>();
        if(action=="prepare")edit.action=Request::Action::Prepare;
        else if(action=="inspect")edit.action=Request::Action::Inspect;
        else if(action=="publish")edit.action=Request::Action::Publish;
        else if(action=="complete")edit.action=Request::Action::Complete;
        else if(action=="abort")edit.action=Request::Action::Abort;
        else throw std::invalid_argument("invalid host edit action");
        edit.operation=request.at("editOperation").get<std::string>();edit.context=request.at("context").get<std::string>();
        edit.expected=request.value("expected",std::string{});edit.document=request.value("document",std::string{});
        edit.receipt=request.value("receipt",std::string{});
        if(request.contains("original") && !request["original"].is_null()) {
            const auto &original=request.at("original");
            edit.original={original.at("identity").get<std::string>(),original.at("contentVersion").get<std::string>(),
                           unsignedField(original,"size",0)};
        }
        const auto result=index.hostMetadataEdit(edit);
        const char *phase="conflict";
        switch(result.phase) {
            case Phase::Absent: phase="absent";break;
            case Phase::Prepared: phase="prepared";break;
            case Phase::Published: phase="published";break;
            case Phase::Completed: phase="completed";break;
            case Phase::Aborted: phase="aborted";break;
            case Phase::Conflict: break;
        }
        return {{"phase",phase},{"expected",result.expected},{"document",result.document},{"receipt",result.receipt}};
    }
    if(operation=="contains")return {{"indexed",index.contains(asset)}};
    if(operation=="read") {const auto value=index.read(asset); return {{"document",value?Json(*value):Json(nullptr)}};}
    if(operation=="history") {
        const auto limit=unsignedField(request,"limit",256);
        if(limit>1024)throw std::invalid_argument("metadata history page limit exceeds 1024");
        Json revisions=Json::array();
        for(const auto &item:index.history(asset,unsignedField(request,"after",0),std::size_t(limit)))
            revisions.push_back({{"revision",item.revision},{"path",item.path},{"document",item.document}});
        return {{"revisions",revisions}};
    }
    if(operation=="observeAsset")return {{"document",index.observeAsset(asset)}};
    if(operation=="acceptReplicaBinding") {
        index.acceptReplicaBinding(asset,replicaProof(request.at("proof")));return {{"bound",true}};
    }
    if(operation=="advanceReplicaBinding") {
        index.advanceReplicaBinding(asset,replicaProof(request.at("previous")),request.at("previousDocument").get<std::string>(),
                                    replicaProof(request.at("accepted")));
        return {{"bound",true}};
    }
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
    if(operation=="prepareErasure")return {{"removed",index.prepareErasure(asset,request.at("expected").get<std::string>())}};
    throw std::invalid_argument("unknown metadata operation");
}
}
/// Expose the contract version without allocating a store.
extern "C" int iifp_directory_metadata_api_version(void) { return 1; }
/// Inspect the coordination marker without opening or creating a SQLite index.
extern "C" int iifp_directory_metadata_host_pending(const char *root) {
    lastError.clear();
    try {
        if(!root || !*root)throw std::invalid_argument("invalid metadata root");
        const std::string value(root);(void)Json(value).dump();
        return DirectoryMetadataIndex::hostMetadataEditsPending(
            std::filesystem::path(std::u8string(value.begin(),value.end())))?1:0;
    } catch(const std::exception &error) {lastError=error.what();} catch(...) {lastError="metadata pending inspection failed";}
    return -1;
}
/// Expose only record presence. Authority and file validation remain separate.
extern "C" int iifp_directory_metadata_replica_binding_present(const char *root,const char *asset) {
    lastError.clear();
    try {
        if(!root || !*root || !asset || !*asset)throw std::invalid_argument("invalid metadata root or asset");
        const std::string value(root),name(asset);(void)Json(value).dump();(void)Json(name).dump();
        return DirectoryMetadataIndex::replicaBindingPresentAt(
            std::filesystem::path(std::u8string(value.begin(),value.end())),name)?1:0;
    } catch(const std::exception &error) {lastError=error.what();} catch(...) {lastError="replica binding inspection failed";}
    return -1;
}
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
