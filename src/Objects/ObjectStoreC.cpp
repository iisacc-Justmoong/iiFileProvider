#include "ObjectStoreC.h"
#include "ObjectMetadataCodec_p.h"
#include "ObjectStore.h"
#include "LegacyMetadataArchive.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using Json=nlohmann::json;
using namespace iiFileProvider;
namespace fs=std::filesystem;
thread_local std::string lastError;
constexpr std::size_t maximumRequestBytes=2*1024*1024;

// A handle owns one native store. Callers must join active calls before close.
struct StoreHandle final { std::unique_ptr<ObjectStore> store; };
// The snapshot owns its package even after the originating store is closed.
struct SnapshotHandle final {
    ObjectStoreSnapshot snapshot;
    std::string directory;
};

// Reject unknown fields instead of silently interpreting a newer request under
// an older ABI. Required values are retrieved separately with at().
void only(const Json &object,std::initializer_list<std::string_view> allowed) {
    if(!object.is_object())throw std::invalid_argument("object request must be a JSON object");
    for(const auto &[key,value]:object.items()) {
        (void)value;
        if(std::ranges::find(allowed,key)==allowed.end())throw std::invalid_argument("unknown object request field: "+key);
    }
}

// Paths cross the FFI as UTF-8 and remain subject to the native owner's path,
// identity and symlink checks. Relative or NUL-containing paths are rejected.
fs::path absolutePath(const std::string &value) {
    if(value.empty() || value.find('\0')!=std::string::npos)throw std::invalid_argument("invalid object filesystem path");
    (void)Json(value).dump(); // Reject malformed UTF-8 even for direct C callers.
    const fs::path result(std::u8string(value.begin(),value.end()));
    if(!result.is_absolute())throw std::invalid_argument("object filesystem paths must be absolute");
    return result;
}

// JSON permits arbitrarily large integer spellings; do not truncate a guard or
// cursor when crossing into the fixed-width native storage interface.
std::uint64_t number(const Json &value) {
    if(value.is_number_unsigned())return value.get<std::uint64_t>();
    if(value.is_number_integer()) {
        const auto result=value.get<std::int64_t>();
        if(result>=0)return std::uint64_t(result);
    }
    throw std::invalid_argument("expected a nonnegative integer");
}

// The raw envelope codec supplies the same limits and canonical validation as
// the C++ API; the FFI never invents attribution or classification values.
RawMetadata rawMetadata(const Json &value) { return detail::decodeRawMetadata(value.dump()); }

// Decode an explicitly supplied native metadata document; ObjectStore checks
// the format and rejects credential fields before persisting it.
ObjectMetadata authorship(const Json &value) {
    only(value,{"format","payload"});
    return {value.at("format").get<std::string>(),value.at("payload").get<std::string>()};
}
// Preserve omission versus an explicit authorship document in native options.
ObjectWriteOptions options(const Json &arguments) {
    ObjectWriteOptions result;
    if(arguments.contains("authorship"))result.authorship=authorship(arguments.at("authorship"));
    return result;
}
// A guard names one exact historical head, not merely a reusable pathname.
ObjectRevisionGuard guard(const Json &value) {
    only(value,{"key","version","validationKey"});
    return {value.at("key").get<std::string>(),number(value.at("version")),value.at("validationKey").get<std::string>()};
}
// Keep the caller's source size and native stamp together for snapshot checks.
ObjectSourceIdentity sourceIdentity(const Json &value) {
    only(value,{"stamp","size"});
    return {value.at("stamp").get<std::string>(),number(value.at("size"))};
}

// Compact JSON contains evidence and metadata only; payload bytes stay in the
// native package and are extracted only to an explicit new destination.
Json record(const ObjectRecord &value) {
    return {{"key",value.key},{"indexKey",value.indexKey},{"version",value.version},{"path",value.path},
            {"sha256",value.sha256},{"size",value.size},{"sessionKey",value.sessionKey},
            {"operation",value.operation},{"deleted",value.deleted},{"validationKey",value.validationKey},
            {"sourceStamp",value.sourceStamp}};
}
// Preserve the distinct working object and RAW envelope in a single response.
Json document(const ObjectDocument &value) {
    return {{"file",record(value.file)},{"original",{{"record",record(value.original.record)},
        {"metadata",Json::parse(detail::encodeRawMetadata(value.original.metadata))}}}};
}
// Surface only the recorded path-occupancy evidence and validation fields.
Json event(const ObjectReplacementEvent &value) {
    return {{"sequence",value.sequence},{"path",value.path},{"previousKey",value.previousKey},
        {"previousVersion",value.previousVersion},{"previousValidationKey",value.previousValidationKey},
        {"replacementKey",value.replacementKey},{"replacementVersion",value.replacementVersion},
        {"replacementValidationKey",value.replacementValidationKey},{"sessionKey",value.sessionKey},
        {"validationKey",value.validationKey}};
}

// Duplicate keys are rejected before dispatch so two callers cannot disagree
// about which operation, guard or path an apparently identical request means.
Json parse(const char *request) {
    if(!request)throw std::invalid_argument("missing object request");
    const auto length=std::strlen(request);
    if(length>maximumRequestBytes)throw std::invalid_argument("object request exceeds its byte limit");
    std::map<int,std::set<std::string>> keys;
    auto callback=[&](int depth,Json::parse_event_t kind,Json &parsed) {
        if(depth>32)throw std::invalid_argument("object request nesting is too deep");
        if(kind==Json::parse_event_t::object_start)keys[depth+1].clear();
        else if(kind==Json::parse_event_t::key && !keys[depth].insert(parsed.get<std::string>()).second)
            throw std::invalid_argument("duplicate object request field");
        else if(kind==Json::parse_event_t::object_end)keys.erase(depth+1);
        return true;
    };
    auto value=Json::parse(request,request+length,callback);
    only(value,{"schemaVersion","operation","arguments"});
    if(!value.contains("schemaVersion") || number(value.at("schemaVersion"))!=1)
        throw std::invalid_argument("unknown object request schema");
    return value;
}

// Dispatch is only an FFI adapter; all mutation, locking, validation and
// transaction semantics remain in ObjectStore and ObjectSource.
Json call(ObjectStore &store,const Json &request) {
    const auto operation=request.at("operation").get<std::string>();
    const auto &args=request.at("arguments");
    if(operation=="beginSession") {
        only(args,{"origin","subject","displayName","device","description","context","profile"});
        ObjectAuthor author{args.at("origin").get<std::string>(),args.at("subject").get<std::string>(),
                            args.at("displayName").get<std::string>()};
        if(args.contains("profile"))author.profile=authorship(args.at("profile"));
        ObjectSessionContext context;
        if(args.contains("context")) {
            const auto &value=args.at("context");
            only(value,{"application","applicationVersion","project","document","attributes"});
            context.application=value.value("application",std::string{});
            context.applicationVersion=value.value("applicationVersion",std::string{});
            context.project=value.value("project",std::string{});context.document=value.value("document",std::string{});
            if(value.contains("attributes"))context.attributes=value.at("attributes").get<std::map<std::string,std::string>>();
        }
        const auto result=store.beginSession(std::move(author),args.at("device").get<std::string>(),
                                             args.at("description").get<std::string>(),context);
        return {{"key",result.key},{"startedAtNs",result.startedAtNs}};
    }
    if(operation=="endSession") {
        only(args,{"session"});store.endSession(args.at("session").get<std::string>());return {{"ended",true}};
    }
    if(operation=="inspectSource") {
        only(args,{"source"});const auto value=ObjectSource::inspect(absolutePath(args.at("source").get<std::string>()));
        return {{"stamp",value.stamp},{"size",value.size}};
    }
    if(operation=="lookupPath") {
        only(args,{"path"});const auto value=store.lookupPath(args.at("path").get<std::string>());
        return value?record(*value):Json(nullptr);
    }
    if(operation=="importDocument") {
        only(args,{"source","path","raw","session","authorship"});
        const auto value=store.importDocument(absolutePath(args.at("source").get<std::string>()),
            args.at("path").get<std::string>(),rawMetadata(args.at("raw")),args.at("session").get<std::string>(),options(args));
        return document(value);
    }
    if(operation=="erase") {
        only(args,{"key","version","session"});
        return record(store.erase(args.at("key").get<std::string>(),number(args.at("version")),
                                  args.at("session").get<std::string>()));
    }
    if(operation=="purgeDocument") {
        only(args,{"key","version"});
        store.purgeDocument(args.at("key").get<std::string>(),number(args.at("version")));
        return {{"purged",true}};
    }
    if(operation=="replaceDocument") {
        only(args,{"source","path","guard","sourceIdentity","raw","session","authorship"});
        const auto value=store.replaceDocument(absolutePath(args.at("source").get<std::string>()),args.at("path").get<std::string>(),
            guard(args.at("guard")),sourceIdentity(args.at("sourceIdentity")),rawMetadata(args.at("raw")),
            args.at("session").get<std::string>(),options(args));
        return {{"previous",record(value.previous)},{"replacement",document(value.replacement)},{"event",event(value.event)}};
    }
    if(operation=="replacements") {
        only(args,{"after","limit"});const auto after=number(args.at("after")),limit=number(args.at("limit"));
        if(after>std::uint64_t(INT64_MAX) || limit>256)throw std::invalid_argument("invalid replacement cursor or limit");
        Json result=Json::array();for(const auto &value:store.replacements(std::int64_t(after),std::size_t(limit)))result.push_back(event(value));
        return result;
    }
    if(operation=="replacementFor") {
        only(args,{"key"});const auto value=store.replacementFor(args.at("key").get<std::string>());
        return value?event(*value):Json(nullptr);
    }
    if(operation=="validateReplacement") {
        only(args,{"sequence","payload"});const auto sequence=number(args.at("sequence"));
        if(sequence>std::uint64_t(INT64_MAX))throw std::invalid_argument("invalid replacement sequence");
        return {{"valid",store.validateReplacement(std::int64_t(sequence),args.at("payload").get<bool>())}};
    }
    if(operation=="extract") {
        only(args,{"key","version","destination"});
        store.extract(args.at("key").get<std::string>(),number(args.at("version")),absolutePath(args.at("destination").get<std::string>()));
        return {{"extracted",true}};
    }
    throw std::invalid_argument("unknown object operation");
}
}

// Version the FFI request and memory-ownership contract independently of ABI.
extern "C" int iifp_objects_api_version(void) { return 1; }

// Translate open failures into a thread-local error without throwing across C.
extern "C" void *iifp_objects_open(const char *directory,const char *container,int mode) {
    lastError.clear();
    try {
        if(!directory || !container || mode<0 || mode>2)throw std::invalid_argument("invalid object-store open request");
        (void)Json(std::string(container)).dump();
        const auto access=mode==0?ObjectStore::Access::ReadOnly:mode==1?ObjectStore::Access::ReadWrite:ObjectStore::Access::Create;
        auto handle=std::make_unique<StoreHandle>();
        handle->store=std::make_unique<ObjectStore>(absolutePath(directory),container,access);
        return handle.release();
    } catch(const std::exception &failure) {lastError=failure.what();}
      catch(...) {lastError="object-store open failed";}
    return nullptr;
}

// The caller joins in-flight users before releasing its native store handle.
extern "C" void iifp_objects_close(void *handle) { delete static_cast<StoreHandle *>(handle); }

// Allocate each successful JSON response independently so callers can safely
// copy and free it even when other handles are used on different threads.
extern "C" char *iifp_objects_call(void *handle,const char *request) {
    lastError.clear();
    try {
        if(!handle)throw std::invalid_argument("object-store handle is closed");
        const auto response=call(*static_cast<StoreHandle *>(handle)->store,parse(request)).dump();
        auto *owned=static_cast<char *>(std::malloc(response.size()+1));
        if(!owned)throw std::bad_alloc();
        std::memcpy(owned,response.c_str(),response.size()+1);return owned;
    } catch(const std::exception &failure) {lastError=failure.what();}
      catch(...) {lastError="object-store operation failed";}
    return nullptr;
}

// Free in the same library that allocated the response, including on Windows.
extern "C" void iifp_objects_free(char *result) { std::free(result); }
// Return a borrowed thread-local message until this thread's next operation.
extern "C" const char *iifp_objects_last_error(void) { return lastError.c_str(); }

// The independent output is owned by the caller, not the source ObjectStore.
extern "C" char *iifp_objects_project_legacy_metadata(const char *source,const char *destination,
                                                       const char *container,const char *label) {
    lastError.clear();
    try {
        if(!source || !destination || !container || !label)throw std::invalid_argument("invalid legacy metadata projection request");
        (void)Json(std::string(container)).dump();(void)Json(std::string(label)).dump();
        const auto result=LegacyMetadataArchive::create(absolutePath(source),absolutePath(destination),container,label);
        const auto bytes=Json{{"tables",result.tables},{"rows",result.rows},{"chunks",result.chunks}}.dump();
        auto *owned=static_cast<char *>(std::malloc(bytes.size()+1));if(!owned)throw std::bad_alloc();
        std::memcpy(owned,bytes.c_str(),bytes.size()+1);return owned;
    } catch(const std::exception &failure) {lastError=failure.what();}
      catch(...) {lastError="legacy metadata projection failed";}
    return nullptr;
}

namespace {
// Both C entry points retain the same lifetime and error-translation contract.
void *captureSnapshot(void *handle,const char *staging,uint64_t maximum,uint64_t timeout,bool logical) {
    lastError.clear();
    try {
        if(!handle || !staging || !maximum || !timeout || timeout>std::uint64_t(INT64_MAX))
            throw std::invalid_argument("invalid object snapshot request");
        ObjectSnapshotOptions options; options.maximumBytes=maximum;
        options.timeout=std::chrono::milliseconds(static_cast<std::int64_t>(timeout));
        auto &store=*static_cast<StoreHandle *>(handle)->store;
        auto snapshot=logical ? store.logicalSnapshot(absolutePath(staging),options)
                              : store.snapshot(absolutePath(staging),options);
        const auto utf8=snapshot.directory().u8string();
        auto result=std::make_unique<SnapshotHandle>(SnapshotHandle{std::move(snapshot),
            std::string(reinterpret_cast<const char *>(utf8.data()),utf8.size())});
        return result.release();
    } catch(const std::exception &failure) {lastError=failure.what();}
      catch(...) {lastError="object snapshot failed";}
    return nullptr;
}
}
extern "C" void *iifp_objects_snapshot(void *handle,const char *staging,uint64_t maximum,uint64_t timeout) {
    return captureSnapshot(handle,staging,maximum,timeout,false);
}
extern "C" void *iifp_objects_logical_snapshot(void *handle,const char *staging,uint64_t maximum,uint64_t timeout) {
    return captureSnapshot(handle,staging,maximum,timeout,true);
}
extern "C" const char *iifp_objects_snapshot_directory(void *handle) {
    lastError.clear();
    if(!handle){lastError="object snapshot handle is closed";return nullptr;}
    return static_cast<SnapshotHandle *>(handle)->directory.c_str();
}
extern "C" uint64_t iifp_objects_snapshot_bytes(void *handle) {
    lastError.clear();
    if(!handle){lastError="object snapshot handle is closed";return 0;}
    try {return static_cast<SnapshotHandle *>(handle)->snapshot.databaseBytes();}
    catch(const std::exception &failure){lastError=failure.what();return 0;}
    catch(...){lastError="object snapshot unavailable";return 0;}
}
extern "C" void iifp_objects_snapshot_close(void *handle) { delete static_cast<SnapshotHandle *>(handle); }
