#include "DirectoryMetadataIndex.h"
#include "TemporaryLease.h"
#include <iiFileProviderNative.h>
#include <iiFileProviderNativeDevice.h>
#include <iiFileProviderPresentation.h>
#include <nlohmann/json.hpp>
#include <sqlite3.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <exception>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_map>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <ktmw32.h>
#include <io.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <stdio.h>
#elif defined(__linux__)
#include <sys/syscall.h>
#endif
#endif

#ifdef _WIN32
// Advertise support before a caller creates an intent. Fail closed on
// unrecognized volumes and on systems without a local transaction manager.
extern "C" __declspec(dllexport) int iifp_directory_metadata_windows_exchange_available(const wchar_t *root) {
    if(!root || !*root)return 0;
    wchar_t volume[MAX_PATH+1]{};
    DWORD flags=0;
    if(!GetVolumePathNameW(root,volume,MAX_PATH+1) ||
       !GetVolumeInformationW(volume,nullptr,0,nullptr,nullptr,&flags,nullptr,0) ||
       !(flags&FILE_SUPPORTS_TRANSACTIONS))return 0;
    HANDLE transaction=CreateTransaction(nullptr,nullptr,0,0,0,0,nullptr);
    if(transaction==INVALID_HANDLE_VALUE)return 0;
    const auto ok=RollbackTransaction(transaction);
    CloseHandle(transaction);
    return ok!=0;
}
#endif

namespace iiFileProvider {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
constexpr int applicationId = 0x4949444d; // IIDM: path-only directory metadata index.
constexpr int historyApplicationId = 0x49494d48; // IIMH: metadata documents, never native payloads.
constexpr std::size_t maximumDocumentBytes = 256 * 1024;
constexpr std::size_t maximumReplicaEditBytes = maximumDocumentBytes * 4 + 8192;
constexpr std::size_t maximumHostEditBytes = maximumDocumentBytes * 12 + 8192;
constexpr std::size_t maximumReplicaEditHistory = 128;
constexpr std::size_t maximumReplicaEditHistoryBytes = 8 * 1024 * 1024;

/// Raise a bounded, implementation-owned error rather than exposing SQLite handles.
[[noreturn]] void fail(const std::string &message) { throw std::runtime_error("directory metadata: " + message); }
/// Convert a filesystem path to the UTF-8 representation stored in SQLite.
std::string text(const fs::path &path) { const auto value=path.generic_u8string(); return {reinterpret_cast<const char *>(value.data()),value.size()}; }
/// Decode a UTF-8 path without using the process's current locale.
fs::path path(const std::string &value) { return fs::path(std::u8string(value.begin(),value.end())); }
/// Encode a direct native path as a SQLite URI without interpreting its names
/// as query parameters. The caller has already checked ownership and redirection.
std::string databaseUri(const fs::path &value,bool readOnly) {
    constexpr char digits[]="0123456789ABCDEF";
    std::string result="file:";
    for(const unsigned char c:text(value)) {
        if((c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9') ||
           c=='/' || c==':' || c=='-' || c=='_' || c=='.' || c=='~') result+=char(c);
        else {result+='%';result+=digits[c>>4];result+=digits[c&15];}
    }
    if(readOnly)result+="?mode=ro";
    return result;
}
/// Translate a SQLite status into a regular C++ exception.
void check(sqlite3 *db,int code) { if(code!=SQLITE_OK) fail(db?sqlite3_errmsg(db):"SQLite unavailable"); }
/// Run a statement with no result rows against the private index connection.
void execute(sqlite3 *db,const char *sql) { check(db,sqlite3_exec(db,sql,nullptr,nullptr,nullptr)); }
/// Own one prepared statement and its bound text values until stepping finishes.
struct Query final {
    sqlite3 *db; sqlite3_stmt *statement=nullptr;
    Query(sqlite3 *database,const char *sql):db(database) { check(db,sqlite3_prepare_v2(db,sql,-1,&statement,nullptr)); }
    ~Query() { sqlite3_finalize(statement); }
    void bind(int position,const std::string &value) { check(db,sqlite3_bind_text(statement,position,value.data(),static_cast<int>(value.size()),SQLITE_TRANSIENT)); }
    void bind(int position,std::int64_t value) { check(db,sqlite3_bind_int64(statement,position,value)); }
    bool row() { const auto status=sqlite3_step(statement); if(status==SQLITE_ROW)return true; if(status!=SQLITE_DONE)check(db,status); return false; }
    std::string string(int column) const { if(sqlite3_column_type(statement,column)!=SQLITE_TEXT)fail("invalid index value"); return {reinterpret_cast<const char *>(sqlite3_column_text(statement,column)),static_cast<std::size_t>(sqlite3_column_bytes(statement,column))}; }
    std::int64_t number(int column) const { if(sqlite3_column_type(statement,column)!=SQLITE_INTEGER)fail("invalid index scalar"); return sqlite3_column_int64(statement,column); }
};
/// Roll back an unfinished index update when file publication fails.
struct Transaction final {
    sqlite3 *db; bool committed=false;
    explicit Transaction(sqlite3 *database):db(database) { execute(db,"BEGIN IMMEDIATE"); }
    ~Transaction() { if(!committed)sqlite3_exec(db,"ROLLBACK",nullptr,nullptr,nullptr); }
    void commit() { execute(db,"COMMIT"); committed=true; }
};
/// Read one required integral SQLite pragma or aggregate.
std::int64_t scalar(sqlite3 *db,const char *sql) { Query query(db,sql); if(!query.row())fail("index scalar is missing"); return query.number(0); }
/// Admit only normalized, portable relative asset paths, never provider controls.
fs::path relative(const std::string &value) {
    if(value.empty() || value.size()>4096 || value.find('\0')!=std::string::npos || value.find('\\')!=std::string::npos || value.find(':')!=std::string::npos)
        fail("invalid relative asset path");
    const auto result=path(value);
    if(result.is_absolute() || result.has_root_name() || text(result.lexically_normal())!=value || value.ends_with(".iisacc.json"))
        fail("invalid relative asset path");
    for(const auto &part:result) {
        const auto component=text(part);
        auto folded=component;
        for(auto &c:folded)if(c>='A' && c<='Z')c=char(c-'A'+'a');
        if(component.empty() || component=="." || component==".." || folded==".iisacc-file-provider" ||
           folded==".iisacc-temporary.lock" || folded.ends_with(".iisacc.json") || folded.ends_with(".iisacc-preview") ||
           component.find_first_of("<>\"|?*")!=std::string::npos || component.size()>220)
            fail("asset path escapes the public directory");
    }
    return result;
}
/// Validate the document's format and ownership before publication or removal.
Json document(const std::string &bytes,const std::string &asset) {
    if(bytes.empty() || bytes.size()>maximumDocumentBytes)fail("metadata document exceeds the permitted size");
    Json result;
    try {
        std::vector<std::set<std::string>> members;
        const auto validate=[&](int depth,Json::parse_event_t event,Json &value) {
            if(depth>128)fail("metadata nesting exceeds the permitted depth");
            if(event==Json::parse_event_t::object_start)members.emplace_back();
            else if(event==Json::parse_event_t::key) {
                if(members.empty() || !members.back().insert(value.get<std::string>()).second)
                    fail("metadata contains a duplicate field");
            } else if(event==Json::parse_event_t::object_end)members.pop_back();
            return true;
        };
        result=Json::parse(bytes,validate);
    }
    catch(const std::exception &) { fail("metadata is not valid JSON"); }
    if(!result.is_object() || result.value("format",std::string{})!="iiFileProvider.Metadata" ||
       !result.contains("schema") || !result["schema"].is_number_integer() || result["schema"]!=1 ||
       !result.contains("path") || !result["path"].is_string() || result["path"].get<std::string>()!=asset ||
       !result.contains("fileKey") || !result["fileKey"].is_string() || result["fileKey"].get<std::string>().empty() ||
       !result.contains("revision") || !result["revision"].is_number_unsigned() || result["revision"].get<std::uint64_t>()==0 ||
       !result.contains("metadata") || !result["metadata"].is_object() ||
       !result.contains("collections") || !result["collections"].is_array())
        fail("metadata document has an invalid format or owner");
    const auto key=result["fileKey"].get<std::string>();
    if(key.size()!=37 || !key.starts_with("file-") || key.substr(5).find_first_not_of("0123456789abcdef")!=std::string::npos)
        fail("metadata document has an invalid owner key");
    if(result.contains("nativeIdentity") && (!result["nativeIdentity"].is_string() ||
       result["nativeIdentity"].get<std::string>().empty() || result["nativeIdentity"].get<std::string>().size()>512))
        fail("metadata document has an invalid native identity");
    if(result.contains("contentDigest")) {
        const auto &digest=result["contentDigest"];
        if(!digest.is_object() || digest.value("algorithm",std::string{})!="sha256" ||
           !digest.contains("value") || !digest["value"].is_string() ||
           !digest.contains("contentVersion") || !digest["contentVersion"].is_string())
            fail("metadata document has an invalid content digest");
        const auto hash=digest["value"].get<std::string>();
        const auto version=digest["contentVersion"].get<std::string>();
        if(hash.size()!=64 || hash.find_first_not_of("0123456789abcdef")!=std::string::npos ||
           version.empty() || version.size()>512)fail("metadata document has an invalid content digest");
    }
    return result;
}
/// Read one bounded document through a no-follow descriptor, never a file link.
std::string readBoundedDocument(const fs::path &target,std::size_t maximum) {
    const auto state=fs::symlink_status(target);
    if(fs::is_symlink(state) || !fs::is_regular_file(state))fail("metadata document is unavailable or redirected");
    native::Device input(false); input.open(target,{.read=true,.noFollow=true});
    const auto length=input.size();
    if(length<0 || static_cast<std::uint64_t>(length)>maximum)fail("metadata document exceeds the permitted size");
    std::string bytes(static_cast<std::size_t>(length),'\0');
    std::size_t offset=0;
    while(offset<bytes.size()) {
        const auto count=input.read(bytes.data()+offset,static_cast<std::int64_t>(bytes.size()-offset));
        if(count<=0)fail("metadata document changed while reading");
        offset+=static_cast<std::size_t>(count);
    }
    if(input.size()!=length)fail("metadata document changed while reading");
    return bytes;
}
std::string readDocument(const fs::path &target) { return readBoundedDocument(target,maximumDocumentBytes); }
/// Snapshot the identity and state of an already opened native file handle.
/// These values detect ordinary replacements and writes; they are not hashes.
struct NativeVersion final {
    std::string identity,token;
    std::uint64_t size=0;
    // Only the local digest cache may recognize a provider-authored preview.
    // Authenticated replica bindings always use the exact native token.
    std::string localDigestToken{};
    const std::string &digestToken() const {return localDigestToken.empty()?token:localDigestToken;}
};
#ifdef _WIN32
NativeVersion nativeVersion(HANDLE handle) {
    // A preview can finish while normalizeChangeTime waits for the stream
    // writer. Observe a fresh pair on this handle, never mix two snapshots.
    for(int attempt=0;attempt<8;++attempt) {
        BY_HANDLE_FILE_INFORMATION info{};
        FILE_BASIC_INFO basic{};
        if(handle==INVALID_HANDLE_VALUE || !GetFileInformationByHandle(handle,&info) ||
           !GetFileInformationByHandleEx(handle,FileBasicInfo,&basic,sizeof(basic)) ||
           (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))) fail("native file identity is unavailable");
        const auto size=(std::uint64_t(info.nFileSizeHigh)<<32)|info.nFileSizeLow;
        const auto modified=(std::uint64_t(info.ftLastWriteTime.dwHighDateTime)<<32)|info.ftLastWriteTime.dwLowDateTime;
        if(basic.ChangeTime.QuadPart<=0 || basic.LastWriteTime.QuadPart<0 || std::uint64_t(basic.LastWriteTime.QuadPart)!=modified)
            continue;
        const auto identity=std::to_string(info.dwVolumeSerialNumber)+":"+std::to_string(info.nFileIndexHigh)+":"+std::to_string(info.nFileIndexLow);
        // The native preview stream shares the data fork's NTFS change time.
        // Normalize only the exact publication this process observed. Any other
        // change (even a write followed by restoring mtime) has its own token.
        const auto ticks=basic.ChangeTime.QuadPart;
        const auto fileIndex=(std::uint64_t(info.nFileIndexHigh)<<32)|info.nFileIndexLow;
        const auto token=native::Presentation::normalizeChangeTime(info.dwVolumeSerialNumber,fileIndex,
            ticks/10000000LL-11644473600LL,(ticks%10000000LL)*100LL);
        FILE_BASIC_INFO checked{};
        LARGE_INTEGER length{};
        if(!token.starts_with(identity+":") || !GetFileSizeEx(handle,&length) ||
           !GetFileInformationByHandleEx(handle,FileBasicInfo,&checked,sizeof(checked)) ||
           (checked.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY)))
            fail("native file identity is unavailable after observation");
        if(checked.ChangeTime.QuadPart!=ticks || checked.LastWriteTime.QuadPart!=basic.LastWriteTime.QuadPart ||
           length.QuadPart<0 || std::uint64_t(length.QuadPart)!=size) continue;
        const auto prefix=identity+":"+std::to_string(size)+":"+std::to_string(modified)+":";
        return {identity,prefix+std::to_string(ticks),size,prefix+token.substr(identity.size()+1)};
    }
    fail("native file changed during preview observation");
}
NativeVersion nativeVersion(int descriptor) {
    return nativeVersion(reinterpret_cast<HANDLE>(_get_osfhandle(descriptor)));
}
#else
NativeVersion nativeVersion(const struct stat &state) {
    if(!S_ISREG(state.st_mode) || state.st_size<0)fail("native file identity is unavailable");
#ifdef __APPLE__
    const auto modified=state.st_mtimespec,changed=state.st_ctimespec;
#else
    const auto modified=state.st_mtim,changed=state.st_ctim;
#endif
    const auto identity=std::to_string(state.st_dev)+":"+std::to_string(state.st_ino);
    // Preserve the actual native change time across process restarts. Preview
    // publication is handled separately, after verifying the complete payload.
    return {identity,identity+":"+std::to_string(state.st_size)+":"+
            std::to_string(modified.tv_sec)+":"+std::to_string(modified.tv_nsec)+":"+
            std::to_string(changed.tv_sec)+":"+std::to_string(changed.tv_nsec),std::uint64_t(state.st_size)};
}
NativeVersion nativeVersion(int descriptor) {
    struct stat state{};
    if(descriptor<0 || ::fstat(descriptor,&state)!=0)fail("native file identity is unavailable");
    return nativeVersion(state);
}
#endif
/// Inspect the named leaf without following a link or reading its payload.
NativeVersion pathVersion(const fs::path &target) {
#ifdef _WIN32
    const auto handle=CreateFileW(target.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                                  nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if(handle==INVALID_HANDLE_VALUE)fail("native file identity is unavailable");
    try {auto result=nativeVersion(handle);CloseHandle(handle);return result;}
    catch (...) {CloseHandle(handle);throw;}
#else
    struct stat state{};
    if(::lstat(target.c_str(),&state)!=0)fail("native file identity is unavailable");
    return nativeVersion(state);
#endif
}
/// Bound documents cannot silently transfer to a replacement at the same path.
void verifyBinding(const Json &metadata,const NativeVersion &state,bool required=false) {
    if(!metadata.contains("nativeIdentity")) {if(required)fail("metadata owner needs explicit verification");return;}
    if(metadata.at("nativeIdentity").get<std::string>()!=state.identity)fail("asset metadata belongs to a different native file");
}
/// Validate a protocol digest without treating it as authentication.
bool sha256Text(const std::string &value) {
    return value.size()==64 && value.find_first_not_of("0123456789abcdef")==std::string::npos;
}
/// Keep opaque protocol identities bounded and free of embedded NUL bytes.
bool boundedIdentity(const std::string &value) {
    return !value.empty() && value.size()<=512 && value.find('\0')==std::string::npos;
}
/// Reject malformed, duplicated, or deeply nested private binding records.
Json bindingDocument(const std::string &bytes) {
    Json result;
    try {
        std::vector<std::set<std::string>> members;
        result=Json::parse(bytes,[&](int depth,Json::parse_event_t event,Json &value) {
            if(depth>16)fail("replica binding is too deeply nested");
            if(event==Json::parse_event_t::object_start)members.emplace_back();
            else if(event==Json::parse_event_t::key) {
                if(members.empty() || !members.back().insert(value.get<std::string>()).second)
                    fail("replica binding has duplicate fields");
            } else if(event==Json::parse_event_t::object_end)members.pop_back();
            return true;
        });
    } catch(const std::exception &) {fail("replica binding is invalid");}
    if(!result.is_object() || result.size()!=17 || result.value("format",std::string{})!="iiFileProvider.ReplicaMetadataBinding"
       || result.value("schema",0)!=1)fail("replica binding has an unknown format");
    if(!result.contains("path") || !result["path"].is_string())fail("replica binding has an invalid path");
    (void)relative(result["path"].get<std::string>());
    for(const auto *field:{"accountScope","hostPeer","container","authority","assetRevision","documentRevision",
                           "assetHash","documentHash","fileKey","ownerIdentity","localIdentity","localVersion"})
        if(!result.contains(field) || !result[field].is_string() || !boundedIdentity(result[field].get<std::string>()))
            fail("replica binding has an invalid field");
    if(!result.contains("assetSize") || !result["assetSize"].is_number_unsigned()
       || !result.contains("documentSize") || !result["documentSize"].is_number_unsigned()
       || !sha256Text(result["accountScope"].get<std::string>()) || !sha256Text(result["assetRevision"].get<std::string>())
       || !sha256Text(result["documentRevision"].get<std::string>()) || !sha256Text(result["assetHash"].get<std::string>())
       || !sha256Text(result["documentHash"].get<std::string>()))fail("replica binding has an invalid digest");
    return result;
}
/// Parse one immutable draft envelope. Its hashes are consistency checks, not
/// authentication; the caller must still validate the existing host binding.
Json replicaEditDocument(const std::string &bytes) {
    Json result;
    try {
        std::vector<std::set<std::string>> members;
        result=Json::parse(bytes,[&](int depth,Json::parse_event_t event,Json &value) {
            if(depth>16)fail("replica edit is too deeply nested");
            if(event==Json::parse_event_t::object_start)members.emplace_back();
            else if(event==Json::parse_event_t::key) {
                if(members.empty() || !members.back().insert(value.get<std::string>()).second)
                    fail("replica edit has duplicate fields");
            } else if(event==Json::parse_event_t::object_end)members.pop_back();
            return true;
        });
    } catch(const std::exception &) {fail("replica edit is invalid");}
    if(!result.is_object() || result.size()!=8 || result.value("format",std::string{})!="iiFileProvider.ReplicaMetadataEdit"
       || result.value("schema",0)!=1)fail("replica edit has an unknown format");
    for(const auto *field:{"path","bindingHash","baseHash","previous","document","baseDocument"})
        if(!result.contains(field) || !result[field].is_string())fail("replica edit has an invalid field");
    const auto name=result["path"].get<std::string>();(void)relative(name);
    const auto previous=result["previous"].get<std::string>();
    if(!sha256Text(result["bindingHash"].get<std::string>()) || !sha256Text(result["baseHash"].get<std::string>())
       || (!previous.empty() && !sha256Text(previous)))fail("replica edit has an invalid digest");
    const auto base=result["baseDocument"].get<std::string>();
    if(previous.empty()) {
        (void)document(base,name);
        if(native::sha256(base)!=result["baseHash"].get<std::string>())fail("replica edit base is inconsistent");
    } else if(!base.empty())fail("replica edit repeats its initial base");
    (void)document(result["document"].get<std::string>(),name);
    return result;
}
/// Parse one durable host intent without treating its identifiers as account
/// authentication. Both exact documents remain available for reconciliation.
Json hostEditDocument(const std::string &bytes) {
    Json result;
    try {
        std::vector<std::set<std::string>> members;
        result=Json::parse(bytes,[&](int depth,Json::parse_event_t event,Json &value) {
            if(depth>16)fail("host edit intent is too deeply nested");
            if(event==Json::parse_event_t::object_start)members.emplace_back();
            else if(event==Json::parse_event_t::key) {
                if(members.empty() || !members.back().insert(value.get<std::string>()).second)
                    fail("host edit intent has duplicate fields");
            } else if(event==Json::parse_event_t::object_end)members.pop_back();
            return true;
        });
    } catch(const std::exception &) {fail("host edit intent is invalid");}
    if(!result.is_object() || result.size()!=10 || result.value("format",std::string{})!="iiFileProvider.HostMetadataEdit"
       || result.value("schema",0)!=1)fail("host edit intent has an unknown format");
    for(const auto *field:{"path","operation","context","expected","document","identity","version"})
        if(!result.contains(field) || !result[field].is_string())fail("host edit intent has an invalid field");
    const auto name=result["path"].get<std::string>();(void)relative(name);
    if(!sha256Text(result["operation"].get<std::string>()) || !sha256Text(result["context"].get<std::string>()) ||
       !boundedIdentity(result["identity"].get<std::string>()) || !boundedIdentity(result["version"].get<std::string>()) ||
       !result.contains("size") || !result["size"].is_number_unsigned())fail("host edit intent has invalid evidence");
    (void)document(result["expected"].get<std::string>(),name);
    (void)document(result["document"].get<std::string>(),name);
    return result;
}
/// Parse one immutable terminal marker for an already recorded host intent.
Json hostResolutionDocument(const std::string &bytes,const Json &intent) {
    Json value;
    try {
        std::vector<std::set<std::string>> members;
        value=Json::parse(bytes,[&](int depth,Json::parse_event_t event,Json &item) {
            if(depth>16)fail("host edit resolution is too deeply nested");
            if(event==Json::parse_event_t::object_start)members.emplace_back();
            else if(event==Json::parse_event_t::key) {
                if(members.empty() || !members.back().insert(item.get<std::string>()).second)
                    fail("host edit resolution has duplicate fields");
            } else if(event==Json::parse_event_t::object_end)members.pop_back();
            return true;
        });
    } catch(const std::exception &) {fail("host edit resolution is invalid");}
    if(!value.is_object() || value.size()!=6 || value.value("format",std::string{})!="iiFileProvider.HostMetadataResolution"
       || value.value("schema",0)!=1 || !value.contains("operation") || value["operation"]!=intent.at("operation") ||
       !value.contains("context") || value["context"]!=intent.at("context") || !value.contains("outcome") ||
       !value["outcome"].is_string() || !value.contains("receipt") || !value["receipt"].is_string())
        fail("host edit resolution has an invalid format");
    const auto outcome=value["outcome"].get<std::string>(),receipt=value["receipt"].get<std::string>();
    if((outcome=="completed" && !sha256Text(receipt)) || (outcome=="aborted" && !receipt.empty()) ||
       (outcome!="completed" && outcome!="aborted"))fail("host edit resolution has invalid evidence");
    return value;
}
/// Compare host-owned fields without treating editable classification fields
/// or the local document revision as part of that immutable authority.
Json replicaAuthorityFields(Json value) {
    value.erase("metadata");value.erase("collections");value.erase("revision");return value;
}
ReplicaMetadataProof replicaProof(const Json &binding) {
    return {binding.at("accountScope").get<std::string>(),binding.at("hostPeer").get<std::string>(),
        binding.at("container").get<std::string>(),binding.at("authority").get<std::string>(),
        binding.at("assetRevision").get<std::string>(),binding.at("documentRevision").get<std::string>(),
        binding.at("assetHash").get<std::string>(),binding.at("documentHash").get<std::string>(),
        binding.at("assetSize").get<std::uint64_t>(),binding.at("documentSize").get<std::uint64_t>()};
}
/// Compare the complete caller-supplied evidence without treating it as an
/// authentication token; host authentication remains an upper-layer duty.
Json replicaProofFields(const ReplicaMetadataProof &proof) {
    return {{"accountScope",proof.accountScope},{"hostPeer",proof.hostPeer},{"container",proof.container},
        {"authority",proof.authority},{"assetRevision",proof.assetRevision},{"documentRevision",proof.documentRevision},
        {"assetHash",proof.assetHash},{"documentHash",proof.documentHash},
        {"assetSize",proof.assetSize},{"documentSize",proof.documentSize}};
}
void validateReplicaProof(const ReplicaMetadataProof &proof) {
    if(!sha256Text(proof.accountScope) || !boundedIdentity(proof.hostPeer) || !boundedIdentity(proof.container)
       || !boundedIdentity(proof.authority) || !sha256Text(proof.assetRevision) || !sha256Text(proof.documentRevision)
       || !sha256Text(proof.assetHash) || !sha256Text(proof.documentHash)
       || !proof.documentSize || proof.documentSize>maximumDocumentBytes)
        fail("replica binding proof is invalid");
}
/// Decode a retained replica rebind without treating its stored proof as
/// authentication. Exact documents and native file identities are recovery
/// evidence; the caller still verifies the authenticated host journal.
Json replicaRebindDocument(const std::string &bytes) {
    Json value;
    try {
        std::vector<std::set<std::string>> members;
        value=Json::parse(bytes,[&](int depth,Json::parse_event_t event,Json &item) {
            if(depth>16)fail("replica rebind is too deeply nested");
            if(event==Json::parse_event_t::object_start)members.emplace_back();
            else if(event==Json::parse_event_t::key) {
                if(members.empty() || !members.back().insert(item.get<std::string>()).second)
                    fail("replica rebind has duplicate fields");
            } else if(event==Json::parse_event_t::object_end)members.pop_back();
            return true;
        });
    } catch(const std::exception &) {fail("replica rebind is invalid");}
    if(!value.is_object() || value.size()!=10 || value.value("format",std::string{})!="iiFileProvider.ReplicaMetadataRebind" ||
       value.value("schema",0)!=1)fail("replica rebind has an unknown format");
    for(const auto *field:{"path","operation","previousBinding","previousDocument","document","stageIdentity","oldDocumentIdentity"})
        if(!value.contains(field) || !value[field].is_string())fail("replica rebind has an invalid field");
    if(!value.contains("accepted") || !value["accepted"].is_object() || value["accepted"].size()!=10)
        fail("replica rebind has invalid accepted evidence");
    const auto name=value["path"].get<std::string>();(void)relative(name);
    if(!sha256Text(value["operation"].get<std::string>()) || !boundedIdentity(value["stageIdentity"].get<std::string>()) ||
       !boundedIdentity(value["oldDocumentIdentity"].get<std::string>()) || value["stageIdentity"]==value["oldDocumentIdentity"])
        fail("replica rebind has invalid native evidence");
    const auto binding=bindingDocument(value["previousBinding"].get<std::string>());
    const auto previous=replicaProof(binding),accepted=replicaProof(value["accepted"]);
    validateReplicaProof(previous);validateReplicaProof(accepted);
    const auto beforeBytes=value["previousDocument"].get<std::string>(),afterBytes=value["document"].get<std::string>();
    const auto before=document(beforeBytes,name),after=document(afterBytes,name);
    if(binding.at("path")!=name || !before.contains("nativeIdentity") || before.at("nativeIdentity")!=binding.at("ownerIdentity") ||
       before.at("fileKey")!=binding.at("fileKey") || beforeBytes.size()!=previous.documentSize ||
       native::sha256(beforeBytes)!=previous.documentHash || afterBytes.size()!=accepted.documentSize ||
       native::sha256(afterBytes)!=accepted.documentHash || replicaAuthorityFields(before)!=replicaAuthorityFields(after) ||
       after.at("revision").get<std::uint64_t>()<=before.at("revision").get<std::uint64_t>() ||
       previous.accountScope!=accepted.accountScope || previous.hostPeer!=accepted.hostPeer ||
       previous.container!=accepted.container || previous.authority!=accepted.authority ||
       previous.assetRevision!=accepted.assetRevision || previous.assetHash!=accepted.assetHash ||
       previous.assetSize!=accepted.assetSize || previous.documentRevision==accepted.documentRevision)
        fail("replica rebind changed its prior authority or document");
    return value;
}
/// Persist directory entries after creating a private directory or publishing
/// an edit on POSIX. Windows uses the native write-through rename instead.
void syncEditDirectory(const fs::path &directory) {
#ifndef _WIN32
    const int descriptor=::open(directory.c_str(),O_RDONLY|O_CLOEXEC);
    if(descriptor<0)fail("cannot open replica edit directory for synchronization");
    int status;do {status=::fsync(descriptor);} while(status && errno==EINTR);
    ::close(descriptor);
    if(status!=0)fail("cannot synchronize replica edit directory");
#else
    (void)directory;
#endif
}
/// Rename an entire private history without overwriting an existing archive.
/// Unsupported filesystems/platforms fail closed, keeping the source intact.
void archiveEditDirectory(const fs::path &source,const fs::path &destination) {
#ifdef _WIN32
    if(!MoveFileExW(source.c_str(),destination.c_str(),MOVEFILE_WRITE_THROUGH))fail("cannot archive replica edit history");
#elif defined(__APPLE__)
    if(::renamex_np(source.c_str(),destination.c_str(),RENAME_EXCL)!=0)fail("cannot archive replica edit history");
#elif defined(__linux__) && defined(SYS_renameat2)
    if(::syscall(SYS_renameat2,AT_FDCWD,source.c_str(),AT_FDCWD,destination.c_str(),1)!=0)
        fail("cannot archive replica edit history");
#else
    (void)source;(void)destination;fail("replica edit archiving is unsupported on this platform");
#endif
    syncEditDirectory(source.parent_path());syncEditDirectory(destination.parent_path());
}
/// Exchange two existing files while retaining both names and bytes. Platforms
/// without an atomic exchange fail before either file is modified.
void exchangeHostDocuments(const fs::path &stage,const fs::path &target) {
#if defined(_WIN32)
    // ReplaceFileW alone cannot atomically put the displaced original back
    // under the staging name. Keep all three non-replacing moves in a single
    // filesystem transaction. An occupied third name is never overwritten.
    auto spare=stage;spare+=L".exchange";
    const auto transaction=CreateTransaction(nullptr,nullptr,0,0,0,0,nullptr);
    if(transaction==INVALID_HANDLE_VALUE)fail("cannot start a document exchange transaction");
    const bool exchanged=MoveFileTransactedW(stage.c_str(),spare.c_str(),nullptr,nullptr,0,transaction) &&
        MoveFileTransactedW(target.c_str(),stage.c_str(),nullptr,nullptr,0,transaction) &&
        MoveFileTransactedW(spare.c_str(),target.c_str(),nullptr,nullptr,0,transaction) &&
        CommitTransaction(transaction);
    if(!exchanged)RollbackTransaction(transaction);
    CloseHandle(transaction);
    if(!exchanged)fail("host edit atomic exchange failed");
#elif defined(__APPLE__)
    if(::renamex_np(stage.c_str(),target.c_str(),RENAME_SWAP)!=0)fail("host edit atomic exchange failed");
#elif defined(__linux__) && defined(SYS_renameat2)
    if(::syscall(SYS_renameat2,AT_FDCWD,stage.c_str(),AT_FDCWD,target.c_str(),2)!=0)
        fail("host edit atomic exchange failed");
#else
    (void)stage;(void)target;fail("host edit atomic exchange is unsupported on this platform");
#endif
    syncEditDirectory(stage.parent_path());syncEditDirectory(target.parent_path());
}
/// Obtain the provider's cross-process writer lease without stealing live work.
std::unique_ptr<TemporaryLease> writerLease(const fs::path &directory) {
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
    do {
        auto lease=std::make_unique<TemporaryLease>(directory,TemporaryLease::Mode::TryExclusive);
        if(lease->locked())return lease;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    } while(std::chrono::steady_clock::now()<deadline);
    fail("metadata writer is busy");
}
}

/// Owns one SQLite connection and the root boundary for a metadata index.
class DirectoryMetadataIndex::Impl final {
public:
    fs::path root,control,coordination; sqlite3 *db=nullptr; Access access; mutable std::mutex mutex;
    bool historyAttached=false;
    /// Observations belong to this index instance and never replace the durable
    /// authenticated binding. Callers hold mutex while reading or updating them.
    struct ReplicaObservation { std::string version; Json binding; };
    mutable std::unordered_map<std::string,ReplicaObservation> verifiedReplicas;
    ~Impl() { if(db)sqlite3_close_v2(db); }
    /// Refuse a moved, redirected, or unavailable root before any operation.
    void checkRoot() const {
        if(!fs::is_directory(root) || fs::canonical(root)!=root || !fs::is_directory(control) || fs::canonical(control)!=control)
            fail("metadata index root is unavailable or redirected");
    }
    /// Resolve an asset under the root without accepting a redirected ancestor.
    fs::path asset(const std::string &name,bool mustExist) const {
        checkRoot(); const auto rel=relative(name); auto current=root;
        for(auto it=rel.begin();it!=rel.end();++it) {
            current/=*it; auto next=it; ++next;
            std::error_code error; const auto status=fs::symlink_status(current,error);
            if(error && error!=std::errc::no_such_file_or_directory)fail(error.message());
            if(fs::is_symlink(status))fail("asset path is redirected");
            if(next!=rel.end() && !fs::is_directory(status))fail("asset parent is unavailable");
            auto extension=text(current.extension());
            for(auto &c:extension)if(c>='A' && c<='Z')c=char(c-'A'+'a');
            if(next!=rel.end() && extension==".iiproject")fail("project package internals are not separate assets");
            if(next==rel.end() && fs::is_directory(status)) {
                if(extension!=".iiproject")fail("asset is not a regular file or project package");
                const auto manifest=fs::symlink_status(current/"manifest.json");
                if(fs::is_symlink(manifest) || !fs::is_regular_file(manifest))fail("project manifest is unavailable or redirected");
            } else if(next==rel.end() && fs::exists(status) && !fs::is_regular_file(status))
                fail("asset is not a regular file or project package");
            else if(next==rel.end() && mustExist && !fs::is_regular_file(status))fail("asset is unavailable");
        }
        if(fs::canonical(current.parent_path())!=current.parent_path())fail("asset parent is redirected");
        return current;
    }
    /// Resolve the document path adjacent to one validated asset path.
    fs::path metadata(const std::string &name,bool mustExist) const { auto result=asset(name,mustExist); result+=".iisacc.json"; return result; }
    /// Resolve a former asset after its whole parent directory was moved. All
    /// ancestors that still exist must remain direct, unredirected directories.
    fs::path formerAsset(const std::string &name) const {
        checkRoot(); const auto rel=relative(name); auto current=root; bool missing=false;
        for(auto it=rel.begin();it!=rel.end();++it) {
            current/=*it;
            if(missing)continue;
            std::error_code error;const auto status=fs::symlink_status(current,error);
            if(error==std::errc::no_such_file_or_directory) {missing=true;continue;}
            if(error)fail(error.message());
            if(fs::is_symlink(status))fail("former asset path is redirected");
            if(!fs::exists(status)) {missing=true;continue;}
            auto next=it;++next;
            if(next!=rel.end() && !fs::is_directory(status))fail("former asset parent is unavailable");
        }
        return current;
    }
    /// Address a document relative to the index root, without storing contents.
    std::string address(const std::string &name) const { (void)relative(name); return name+".iisacc.json"; }
    /// Check whether this connection's path-only table contains an address.
    bool indexed(const std::string &value) const { Query query(db,"SELECT path FROM metadata_paths WHERE path=?"); query.bind(1,value); return query.row(); }
    /// Record an exact committed document under its stable owner. The caller
    /// holds the writer lease and a SQLite transaction spanning both databases.
    /// Conflicting owners or revision contents fail without replacing history.
    void recordHistory(const std::string &name,const std::string &bytes) {
        if(!historyAttached)fail("metadata history is unavailable for writing");
        const auto value=document(bytes,name);
        const auto key=value.at("fileKey").get<std::string>();
        const auto revision=value.at("revision").get<std::uint64_t>();
        if(revision>std::uint64_t(std::numeric_limits<std::int64_t>::max()))fail("metadata revision exceeds history range");
        { Query owner(db,"SELECT path FROM metadata_history.owners WHERE file_key=?");owner.bind(1,key);
          if(owner.row()) {if(owner.string(0)!=name || owner.row())fail("metadata history owner conflicts");}
          else {Query add(db,"INSERT INTO metadata_history.owners(file_key,path) VALUES(?,?)");add.bind(1,key);add.bind(2,name);(void)add.row();} }
        { Query previous(db,"SELECT path,document FROM metadata_history.versions WHERE file_key=? AND revision=?");
          previous.bind(1,key);previous.bind(2,std::int64_t(revision));
          if(previous.row()) {
              if(previous.string(0)!=name || previous.string(1)!=bytes || previous.row())fail("metadata history revision conflicts");
          } else {
              Query add(db,"INSERT INTO metadata_history.versions(file_key,revision,path,document) VALUES(?,?,?,?)");
              add.bind(1,key);add.bind(2,std::int64_t(revision));add.bind(3,name);add.bind(4,bytes);(void)add.row();
          } }
    }
    /// Move only the history owner that was just verified at the old address.
    /// The caller records both metadata revisions in the surrounding transaction.
    void moveHistory(const std::string &previous,const std::string &current,const std::string &bytes) {
        const auto value=document(bytes,previous);const auto key=value.at("fileKey").get<std::string>();
        recordHistory(previous,bytes);
        Query update(db,"UPDATE metadata_history.owners SET path=? WHERE file_key=? AND path=?");
        update.bind(1,current);update.bind(2,key);update.bind(3,previous);(void)update.row();
        if(sqlite3_changes(db)!=1)fail("metadata history move conflicts");
    }
    /// Delete only the verified owner's metadata history, never another owner.
    /// SQLite's secure-delete policy applies to these small metadata records.
    void forgetHistory(const std::string &name,const std::string &bytes) {
        const auto value=document(bytes,name);const auto key=value.at("fileKey").get<std::string>();
        Query owner(db,"SELECT path FROM metadata_history.owners WHERE file_key=?");owner.bind(1,key);
        if(!owner.row())return;
        if(owner.string(0)!=name || owner.row())fail("metadata history owner conflicts during removal");
        Query versions(db,"DELETE FROM metadata_history.versions WHERE file_key=?");versions.bind(1,key);(void)versions.row();
        Query erase(db,"DELETE FROM metadata_history.owners WHERE file_key=? AND path=?");erase.bind(1,key);erase.bind(2,name);(void)erase.row();
        if(sqlite3_changes(db)!=1)fail("metadata history removal conflicts");
    }
    /// Resolve a separate private proof file without widening the path index.
    /// Creation is permitted only under the provider's existing writer lease.
    fs::path replicaPath(const std::string &name,bool create) const {
        checkRoot();(void)relative(name);
        const auto directory=control/"replica-bindings";
        auto status=fs::symlink_status(directory);
        if(create && !fs::exists(status) && !fs::is_symlink(status)) {
            if(fs::create_directory(directory))fs::permissions(directory,fs::perms::owner_all);
            status=fs::symlink_status(directory);
        }
        if(fs::is_symlink(status) || (fs::exists(status) && !fs::is_directory(status)))
            fail("replica binding directory is redirected");
        if(fs::exists(status) && fs::canonical(directory)!=directory)fail("replica binding directory is redirected");
#ifndef _WIN32
        if(fs::exists(status) && (status.permissions() & (fs::perms::group_all|fs::perms::others_all))!=fs::perms::none)
            fail("replica binding directory is not private");
#endif
        return directory/(native::sha256(name)+".json");
    }
    /// Return a validated local proof, never document contents or credentials.
    std::optional<Json> replicaBinding(const std::string &name) const {
        const auto target=replicaPath(name,false);const auto state=fs::symlink_status(target);
        if(!fs::exists(state) && !fs::is_symlink(state))return {};
        if(fs::is_symlink(state) || !fs::is_regular_file(state) || fs::canonical(target)!=target || fs::hard_link_count(target)!=1)
            fail("replica binding is unavailable or redirected");
#ifndef _WIN32
        if((state.permissions() & (fs::perms::group_all|fs::perms::others_all))!=fs::perms::none)
            fail("replica binding is not private");
#endif
        const auto result=bindingDocument(readDocument(target));
        if(result.at("path")!=name)fail("replica binding belongs to a different path");
        return result;
    }
    /// Resolve a private direct directory. A missing read-only directory is
    /// represented by an empty path; pre-existing permissions are never changed.
    fs::path privateDirectory(const fs::path &directory,bool create) const {
        std::error_code error;auto state=fs::symlink_status(directory,error);
        if(error && error!=std::errc::no_such_file_or_directory)fail("cannot inspect replica edit directory");
        if(!fs::exists(state) && !fs::is_symlink(state)) {
            if(!create)return {};
#ifdef _WIN32
            if(!fs::create_directory(directory,error) && error)fail("cannot create replica edit directory");
#else
            if(::mkdir(directory.c_str(),0700)!=0 && errno!=EEXIST)fail("cannot create replica edit directory");
#endif
            state=fs::symlink_status(directory);
        }
        if(fs::is_symlink(state) || !fs::is_directory(state) || fs::canonical(directory)!=directory)
            fail("replica edit directory is unavailable or redirected");
#ifdef _WIN32
        const auto attributes=GetFileAttributesW(directory.c_str());
        if(attributes==INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            fail("replica edit directory is redirected");
#else
        if((state.permissions() & (fs::perms::group_all|fs::perms::others_all))!=fs::perms::none)
            fail("replica edit directory is not private");
#endif
        if(create)syncEditDirectory(directory.parent_path());
        return directory;
    }
    /// Journal records are separated from confirmed replica bindings. The
    /// caller holds the provider writer lease whenever a directory is created.
    fs::path editDirectory(const std::string &name,bool create) const {
        checkRoot();(void)relative(name);
        const auto parent=privateDirectory(control/"replica-edits",create);
        return parent.empty()?fs::path{}:privateDirectory(parent/native::sha256(name),create);
    }
    /// Keep a single active host intent per asset. The active directory itself
    /// blocks ordinary document access even if a process died before writing
    /// the intent file; its owner may resume the same request or reconcile it.
    fs::path hostActive(const std::string &name,bool create) const {
        checkRoot();(void)relative(name);
        const auto parent=privateDirectory(control/"host-edit-active",create);
        return parent.empty()?fs::path{}:privateDirectory(parent/native::sha256(name),create);
    }
    /// Retain completed or aborted host intents without reopening the active
    /// slot or deleting prior documents. The operation name is checked later.
    fs::path hostHistory(const std::string &name,bool create) const {
        checkRoot();(void)relative(name);
        const auto parent=privateDirectory(control/"host-edit-history",create);
        return parent.empty()?fs::path{}:privateDirectory(parent/native::sha256(name),create);
    }
    void requireNoHostEdit(const std::string &name) const {
        if(!hostActive(name,false).empty())fail("host metadata edit requires journal completion");
    }
    /// Stage beside the asset's parent so atomic exchange never crosses a
    /// volume. Each nested provider control directory is validated separately.
    fs::path metadataStage(const std::string &name,const char *category,bool create) const {
        const auto assetPath=formerAsset(name),parent=assetPath.parent_path();
        std::error_code error;const auto status=fs::symlink_status(parent,error);
        if(error==std::errc::no_such_file_or_directory || !fs::exists(status))return {};
        if(error || fs::is_symlink(status) || !fs::is_directory(status) || fs::canonical(parent)!=parent)
            fail("host edit parent is unavailable or redirected");
        const auto local=parent/".iisacc-file-provider";
        const auto localControl=local==control?control:privateDirectory(local,create);
        if(localControl.empty())return {};
        const auto stages=privateDirectory(localControl/category,create);
        return stages.empty()?fs::path{}:privateDirectory(stages/native::sha256(name),create);
    }
    fs::path hostStage(const std::string &name,bool create) const {return metadataStage(name,"host-edit-stages",create);}
    fs::path replicaRebindStage(const std::string &name,bool create) const {return metadataStage(name,"replica-rebind-stages",create);}
    /// Recheck a private record around a no-follow bounded read. A digest is
    /// a corruption check only, never authority to adopt the asset or account.
    std::string privateBytes(const fs::path &target,std::size_t maximum=maximumReplicaEditBytes) const {
        const auto validate=[&] {
            const auto state=fs::symlink_status(target);
            if(fs::is_symlink(state) || !fs::is_regular_file(state) || fs::canonical(target)!=target ||
               fs::hard_link_count(target)!=1)fail("replica edit record is unavailable or redirected");
#ifndef _WIN32
            if((state.permissions() & (fs::perms::group_all|fs::perms::others_all))!=fs::perms::none)
                fail("replica edit record is not private");
#endif
        };
        validate();const auto before=pathVersion(target);const auto bytes=readBoundedDocument(target,maximum);
        validate();if(pathVersion(target).token!=before.token)fail("replica edit changed while reading");
        return bytes;
    }
    struct DraftNode final { std::string id; Json value; };
    /// Validate every immutable record and the one unbranched history. Missing,
    /// malformed, or competing records fail without deleting recoverable data.
    std::vector<DraftNode> editChain(const fs::path &directory,const std::string &name) const {
        if(directory.empty())return {};
        std::map<std::string,DraftNode> nodes;std::map<std::string,std::string> children;std::size_t total=0;
        for(const auto &entry:fs::directory_iterator(directory)) {
            const auto filename=text(entry.path().filename());
            if(filename==".iisacc-temporary.lock" || filename.starts_with(".iifile-stage-"))continue;
            if(!filename.ends_with(".json") || !sha256Text(filename.substr(0,filename.size()-5)))
                fail("replica edit directory contains an unknown record");
            if(nodes.size()>=maximumReplicaEditHistory)fail("replica edit history limit reached");
            const auto bytes=privateBytes(entry.path());total+=bytes.size();
            if(total>maximumReplicaEditHistoryBytes)fail("replica edit history exceeds the permitted size");
            const auto id=filename.substr(0,filename.size()-5);auto value=replicaEditDocument(bytes);
            if(native::sha256(bytes)!=id || value.at("path")!=name)fail("replica edit record does not match its address");
            const auto previous=value.at("previous").get<std::string>();
            if(!children.emplace(previous,id).second)fail("replica edit history has competing branches");
            nodes.emplace(id,DraftNode{id,std::move(value)});
        }
        if(nodes.empty())return {};
        std::vector<DraftNode> result;std::string previous;
        while(children.contains(previous)) {
            const auto child=children.at(previous);const auto found=nodes.find(child);
            if(found==nodes.end() || result.size()>=nodes.size())fail("replica edit history is incomplete");
            auto next=found->second;
            if(result.empty()) {
                const auto base=document(next.value.at("baseDocument").get<std::string>(),name);
                const auto proposed=document(next.value.at("document").get<std::string>(),name);
                if(replicaAuthorityFields(base)!=replicaAuthorityFields(proposed) ||
                   proposed.at("revision").get<std::uint64_t>()<=base.at("revision").get<std::uint64_t>())
                    fail("replica edit history changed its initial ownership or revision");
            } else {
                const auto &last=result.back().value;
                if(next.value.at("bindingHash")!=last.at("bindingHash") || next.value.at("baseHash")!=last.at("baseHash"))
                    fail("replica edit history changed its base");
                const auto before=document(last.at("document").get<std::string>(),name);
                const auto after=document(next.value.at("document").get<std::string>(),name);
                if(replicaAuthorityFields(before)!=replicaAuthorityFields(after) ||
                   after.at("revision").get<std::uint64_t>()<=before.at("revision").get<std::uint64_t>())
                    fail("replica edit history changed ownership or revision");
            }
            result.push_back(std::move(next));previous=child;
        }
        if(result.size()!=nodes.size())fail("replica edit history is incomplete");
        return result;
    }
    /// Flush an owner-only staged record and exclusively rename it into place.
    /// A process interruption cannot leave an intermediate hard link which
    /// makes the completed record indistinguishable from an external alias.
    void publishPrivateRecord(const fs::path &target,const std::string &bytes,
                              std::size_t maximum=maximumReplicaEditBytes) const {
        if(bytes.size()>maximum)fail("replica private record exceeds the permitted size");
        native::AtomicSave stage;stage.open(target);
#ifndef _WIN32
        if(!stage.setPermissions(fs::perms::owner_read|fs::perms::owner_write))fail("cannot make replica edit private");
#endif
        std::size_t written=0;
        while(written<bytes.size()) {
            const auto count=stage.device().write(bytes.data()+written,static_cast<std::int64_t>(bytes.size()-written));
            if(count<=0)fail("cannot write replica edit record");written+=static_cast<std::size_t>(count);
        }
        const auto published=stage.commit(false);
        if(!published.succeeded)fail("cannot exclusively publish replica edit record");
        syncEditDirectory(target.parent_path());
        if(privateBytes(target,maximum)!=bytes)fail("replica private publication changed");
    }
    /// Retain a bounded local observation after the complete payload, document,
    /// and existing binding have been rechecked. This writes no durable state.
    void rememberReplica(const std::string &name,const NativeVersion &state,const Json &binding) const {
        constexpr std::size_t maximumObservations=256;
        if(verifiedReplicas.size()>=maximumObservations && !verifiedReplicas.contains(name))
            verifiedReplicas.erase(verifiedReplicas.begin());
        verifiedReplicas.insert_or_assign(name,ReplicaObservation{state.token,binding});
    }
    /// A replica can be read only while its local file and exact document are
    /// still the pair accepted from the caller's authenticated authority.
    /// A non-null pending flag permits the caller to perform a complete,
    /// unlocked payload recheck; it does not itself grant read permission.
    std::optional<Json> verify(const std::string &name,const Json &metadata,const std::string &bytes,
                               const NativeVersion &state,bool required=false,bool *pending=nullptr) const {
        if(pending)*pending=false;
        requireNoHostEdit(name);
        const auto replica=replicaBinding(name);
        if(!replica) {verifyBinding(metadata,state,required);return {};}
        if(!metadata.contains("nativeIdentity") || metadata.at("nativeIdentity")!=replica->at("ownerIdentity")
           || metadata.at("fileKey")!=replica->at("fileKey") || replica->at("localIdentity")!=state.identity
           || replica->at("assetSize")!=state.size
           || replica->at("documentSize")!=bytes.size() || replica->at("documentHash")!=native::sha256(bytes))
            fail("replica binding no longer matches its local files");
        if(replica->at("localVersion")!=state.token) {
            const auto observed=verifiedReplicas.find(name);
            if(observed==verifiedReplicas.end() || observed->second.version!=state.token || observed->second.binding!=*replica) {
                if(!pending)fail("replica native state requires a complete recheck");
                *pending=true;
            }
        }
        return replica;
    }
    /// Reject mutations through a read-only owner before touching documents.
    void writable() const { if(access==Access::ReadOnly)fail("index is read-only"); }
};

DirectoryMetadataIndex::DirectoryMetadataIndex(const fs::path &root,Access access):d(std::make_unique<Impl>()) {
    if(access!=Access::ReadOnly && access!=Access::ReadWrite && access!=Access::Create)fail("invalid index access mode");
    if(!root.is_absolute() || root.lexically_normal()!=root || !fs::is_directory(root) || fs::canonical(root)!=root)
        fail("root must be an existing direct absolute directory");
    d->root=root; d->control=root/".iisacc-file-provider"; d->access=access;
    if(access!=Access::ReadOnly && !fs::exists(d->control))fs::create_directory(d->control);
    d->checkRoot();
    // Native atomic publication also takes a shared lease on its destination
    // parent. Keep our exclusive writer lease in a separate directory so it
    // never deadlocks with publication of the SQLite database itself.
    d->coordination=d->control/"metadata-coordination";
    if(access!=Access::ReadOnly && !fs::exists(d->coordination))fs::create_directory(d->coordination);
    if(access!=Access::ReadOnly && (!fs::is_directory(d->coordination) || fs::canonical(d->coordination)!=d->coordination))
        fail("metadata coordination directory is redirected");
    const auto database=d->control/"metadata-paths.sqlite3";
    std::unique_ptr<TemporaryLease> lease;
    if(access!=Access::ReadOnly)lease=writerLease(d->coordination);
    const auto state=fs::symlink_status(database);
    if(fs::is_symlink(state) || (fs::exists(state) && !fs::is_regular_file(state)))fail("index database is redirected");
    if(!fs::exists(state)) {
        if(access!=Access::Create)fail("metadata index does not exist");
        native::File::create(database,"");
    }
    if(fs::canonical(database)!=database || fs::hard_link_count(database)!=1)fail("index database is redirected or shared");
    for(const auto *suffix:{"-wal","-shm","-journal"}) {
        auto auxiliary=database; auxiliary+=suffix;
        if(fs::is_symlink(fs::symlink_status(auxiliary)))fail("index database sidecar is redirected");
    }
    int flags=(access==Access::ReadOnly?SQLITE_OPEN_READONLY:SQLITE_OPEN_READWRITE)|SQLITE_OPEN_URI;
#ifdef SQLITE_OPEN_NOFOLLOW
    flags|=SQLITE_OPEN_NOFOLLOW;
#endif
    check(d->db,sqlite3_open_v2(text(database).c_str(),&d->db,flags|SQLITE_OPEN_FULLMUTEX,nullptr));
    check(d->db,sqlite3_busy_timeout(d->db,30000));
    const auto id=scalar(d->db,"PRAGMA application_id"), version=scalar(d->db,"PRAGMA user_version");
    const bool empty=id==0 && version==0 && scalar(d->db,"SELECT count(*) FROM sqlite_master WHERE name NOT LIKE 'sqlite_%'")==0;
    if(empty && access==Access::Create) {
        Transaction transaction(d->db);
        execute(d->db,"CREATE TABLE metadata_paths(path TEXT PRIMARY KEY) WITHOUT ROWID; PRAGMA application_id=0x4949444d; PRAGMA user_version=1;");
        transaction.commit();
    } else if(id!=applicationId || version!=1)fail("unknown metadata index format");
    if(scalar(d->db,"SELECT count(*) FROM sqlite_master WHERE name NOT LIKE 'sqlite_%'")!=1 ||
       scalar(d->db,"SELECT count(*) FROM pragma_table_info('metadata_paths')")!=1)
        fail("unexpected metadata index schema");
    { Query query(d->db,"SELECT name,type,pk FROM pragma_table_info('metadata_paths')");
      if(!query.row() || query.string(0)!="path" || query.string(1)!="TEXT" || query.number(2)!=1 || query.row())fail("unexpected metadata path column"); }
    // Keep revision documents in a separate, explicitly identified database so
    // the established path-only index and its consumers retain their schema.
    // Both databases participate in the same SQLite transaction. No native
    // asset bytes are read or inserted by this history owner.
    const auto history=d->control/"metadata-history.sqlite3";
    auto historyState=fs::symlink_status(history);
    bool createdHistory=false;
    if(fs::is_symlink(historyState) || (fs::exists(historyState) && !fs::is_regular_file(historyState)))
        fail("metadata history database is redirected");
    if(!fs::exists(historyState) && access!=Access::ReadOnly) {
        native::File::create(history,"");createdHistory=true;historyState=fs::symlink_status(history);
    }
    if(fs::exists(historyState)) {
        if(fs::canonical(history)!=history || fs::hard_link_count(history)!=1)fail("metadata history database is redirected or shared");
        for(const auto *suffix:{"-wal","-shm","-journal"}) {
            auto auxiliary=history;auxiliary+=suffix;
            if(fs::is_symlink(fs::symlink_status(auxiliary)))fail("metadata history sidecar is redirected");
        }
        Query attach(d->db,"ATTACH DATABASE ? AS metadata_history");
        attach.bind(1,databaseUri(history,access==Access::ReadOnly));(void)attach.row();d->historyAttached=true;
        const auto historyId=scalar(d->db,"PRAGMA metadata_history.application_id");
        const auto historyVersion=scalar(d->db,"PRAGMA metadata_history.user_version");
        const bool emptyHistory=historyId==0 && historyVersion==0 &&
            scalar(d->db,"SELECT count(*) FROM metadata_history.sqlite_master WHERE name NOT LIKE 'sqlite_%'")==0;
        if(createdHistory && emptyHistory) {
            Transaction transaction(d->db);
            execute(d->db,R"SQL(
                CREATE TABLE metadata_history.owners(file_key TEXT PRIMARY KEY,path TEXT UNIQUE NOT NULL) WITHOUT ROWID;
                CREATE TABLE metadata_history.versions(file_key TEXT NOT NULL,revision INTEGER NOT NULL CHECK(revision>0),
                    path TEXT NOT NULL,document TEXT NOT NULL,PRIMARY KEY(file_key,revision)) WITHOUT ROWID;
                PRAGMA metadata_history.application_id=0x49494d48;
                PRAGMA metadata_history.user_version=1;
            )SQL");
            transaction.commit();
        } else if(historyId!=historyApplicationId || historyVersion!=1)fail("unknown metadata history format");
        if(scalar(d->db,"SELECT count(*) FROM metadata_history.sqlite_master WHERE name NOT LIKE 'sqlite_%'")!=2 ||
           scalar(d->db,"SELECT count(*) FROM pragma_table_info('owners','metadata_history')")!=2 ||
           scalar(d->db,"SELECT count(*) FROM pragma_table_info('versions','metadata_history')")!=4)
            fail("unexpected metadata history schema");
        if(access!=Access::ReadOnly)execute(d->db,"PRAGMA metadata_history.synchronous=FULL; PRAGMA metadata_history.secure_delete=ON");
    }
    if(access==Access::ReadOnly)execute(d->db,"PRAGMA query_only=ON");
    else execute(d->db,"PRAGMA synchronous=FULL; PRAGMA secure_delete=ON");
}
DirectoryMetadataIndex::~DirectoryMetadataIndex()=default;

ReplicaEditResult DirectoryMetadataIndex::replicaEdit(const ReplicaEditRequest &request) {
    using Action=ReplicaEditRequest::Action;
    if(request.action==Action::Page) {
        if(!request.limit || request.limit>1024 || (!request.cursor.empty() && !sha256Text(request.cursor)))
            fail("invalid replica edit page request");
        std::lock_guard lock(d->mutex);d->checkRoot();
        const auto root=d->privateDirectory(d->control/"replica-edits",false);
        ReplicaEditResult result;if(root.empty())return result;
        std::set<std::string> names;
        for(const auto &entry:fs::directory_iterator(root)) {
            const auto name=text(entry.path().filename());
            if(!sha256Text(name))fail("replica edit root contains an unknown entry");
            (void)d->privateDirectory(entry.path(),false);
            if(name>request.cursor)names.insert(name);
        }
        bool more=false;
        for(const auto &digest:names) {
            const auto directory=d->privateDirectory(root/digest,false);std::string asset;
            for(const auto &entry:fs::directory_iterator(directory)) {
                const auto filename=text(entry.path().filename());
                if(filename==".iisacc-temporary.lock" || filename.starts_with(".iifile-stage-"))continue;
                if(!filename.ends_with(".json") || !sha256Text(filename.substr(0,filename.size()-5)))
                    fail("replica edit directory contains an unknown record");
                const auto bytes=d->privateBytes(entry.path());
                if(native::sha256(bytes)!=filename.substr(0,filename.size()-5))fail("replica edit record digest changed");
                asset=replicaEditDocument(bytes).at("path").get<std::string>();break;
            }
            if(asset.empty())continue; // An interrupted, unpublished stage has no visible draft.
            if(native::sha256(asset)!=digest || d->editChain(directory,asset).empty())fail("replica edit directory address changed");
            if(result.assets.size()==request.limit) {more=true;break;}
            result.assets.push_back(asset);result.next=digest;
        }
        if(!more)result.next.reset();
        return result;
    }
    if(request.action==Action::Acknowledge) {
        (void)relative(request.asset);(void)document(request.document,request.asset);
        const auto confirmed=read(request.asset);
        if(!confirmed || *confirmed!=request.document)fail("replica edit is not the currently confirmed document");
        const auto metadata=document(*confirmed,request.asset);
        std::lock_guard lock(d->mutex);d->writable();auto lease=writerLease(d->coordination);d->checkRoot();
        if(!d->indexed(d->address(request.asset)) || readDocument(d->metadata(request.asset,true))!=*confirmed)
            fail("replica confirmed document changed before acknowledgement");
        const auto asset=d->asset(request.asset,true);const auto state=pathVersion(asset);
        const auto binding=d->verify(request.asset,metadata,*confirmed,state,true);
        if(!binding)fail("replica acknowledgement requires a verified binding");
        const auto accepted=replicaProof(*binding);
        const auto historyRoot=d->privateDirectory(d->control/"replica-binding-history",false);
        const auto history=historyRoot.empty()?fs::path{}:d->privateDirectory(historyRoot/native::sha256(request.asset),false);
        if(history.empty())fail("replica acknowledgement requires preserved prior evidence");
        const auto valid=[&](const std::vector<Impl::DraftNode> &chain) {
            if(chain.empty() || chain.back().value.at("document").get<std::string>()!=request.document)return false;
            const auto base=chain.front().value.at("baseDocument").get<std::string>();
            const auto authority=chain.front().value.at("bindingHash").get<std::string>();
            bool matched=false;
            for(const auto &entry:fs::directory_iterator(history)) {
                const auto filename=text(entry.path().filename());
                if(filename==".iisacc-temporary.lock" || filename.starts_with(".iifile-stage-"))continue;
                if(!filename.ends_with(".json") || !sha256Text(filename.substr(0,filename.size()-5)))
                    fail("replica binding history contains an unknown record");
                const auto previous=bindingDocument(d->privateBytes(entry.path()));
                if(native::sha256(previous.dump())!=authority)continue;
                const auto prior=replicaProof(previous);
                const auto expected=native::sha256(Json{{"path",request.asset},{"previous",replicaProofFields(prior)},
                                                        {"accepted",replicaProofFields(accepted)}}.dump());
                if(filename!=expected+".json" || previous.at("path")!=request.asset ||
                   prior.documentHash!=native::sha256(base) || prior.documentSize!=base.size() ||
                   prior.accountScope!=accepted.accountScope || prior.hostPeer!=accepted.hostPeer ||
                   prior.container!=accepted.container || prior.authority!=accepted.authority ||
                   prior.assetRevision!=accepted.assetRevision || prior.assetHash!=accepted.assetHash ||
                   prior.assetSize!=accepted.assetSize || previous.at("fileKey")!=binding->at("fileKey") ||
                   previous.at("ownerIdentity")!=binding->at("ownerIdentity") ||
                   previous.at("localIdentity")!=binding->at("localIdentity"))
                    fail("replica acknowledgement has inconsistent prior evidence");
                matched=true;
            }
            return matched;
        };
        const auto finish=[&] {
            if(!d->indexed(d->address(request.asset)) || pathVersion(asset).token!=state.token ||
               readDocument(d->metadata(request.asset,true))!=*confirmed || d->replicaBinding(request.asset)!=binding)
                fail("replica files changed before acknowledgement");
        };
        const auto archiveDirectory=[&](bool create) {
            const auto root=d->privateDirectory(d->control/"replica-edit-archive",create);
            return root.empty()?fs::path{}:d->privateDirectory(root/native::sha256(request.asset),create);
        };
        const auto pending=d->editDirectory(request.asset,false);const auto chain=d->editChain(pending,request.asset);
        if(!chain.empty() && chain.back().value.at("document").get<std::string>()==request.document) {
            if(!valid(chain))fail("replica acknowledgement has no matching authority transition");
            const auto directory=archiveDirectory(true),destination=directory/chain.back().id;
            const auto status=fs::symlink_status(destination);
            if(fs::exists(status) || fs::is_symlink(status))fail("replica edit archive already exists");
            finish();archiveEditDirectory(pending,destination);
            ReplicaEditResult result;result.acknowledged=true;result.asset=request.asset;return result;
        }
        const auto directory=archiveDirectory(false);bool found=false;
        if(!directory.empty())for(const auto &entry:fs::directory_iterator(directory)) {
            const auto id=text(entry.path().filename());if(!sha256Text(id))fail("replica edit archive contains an unknown entry");
            const auto folder=d->privateDirectory(entry.path(),false);const auto archived=d->editChain(folder,request.asset);
            if(archived.empty() || archived.back().id!=id)fail("replica edit archive is incomplete");
            if(archived.back().value.at("document").get<std::string>()==request.document && valid(archived))found=true;
        }
        if(found) {
            finish();
            const auto source=d->privateDirectory(d->control/"replica-edits",false);
            if(source.empty())fail("replica edit source directory is unavailable");
            // The earlier rename can have succeeded even if syncing one
            // parent failed; a retry must synchronize both sides again.
            syncEditDirectory(source);syncEditDirectory(directory);
            ReplicaEditResult result;result.acknowledged=true;result.asset=request.asset;return result;
        }
        fail("replica acknowledgement has no matching pending or archived edit");
    }
    if(request.action!=Action::Stage && request.action!=Action::Inspect)fail("invalid replica edit action");
    (void)relative(request.asset);
    if(request.action==Action::Stage) {
        const auto proposed=document(request.document,request.asset);
        const auto confirmed=read(request.asset);
        if(!confirmed)fail("replica edit requires an indexed confirmed document");
        const auto original=document(*confirmed,request.asset);
        std::lock_guard lock(d->mutex);d->writable();auto lease=writerLease(d->coordination);d->checkRoot();
        if(!d->indexed(d->address(request.asset)) || readDocument(d->metadata(request.asset,true))!=*confirmed)
            fail("replica confirmed document changed before staging");
        const auto asset=d->asset(request.asset,true);const auto state=pathVersion(asset);
        const auto binding=d->verify(request.asset,original,*confirmed,state,true);
        if(!binding)fail("replica edit requires an authenticated local binding");
        auto directory=d->editDirectory(request.asset,false);auto chain=d->editChain(directory,request.asset);
        const auto bindingHash=native::sha256(binding->dump()),baseHash=native::sha256(*confirmed);
        const auto previous=chain.empty()?*confirmed:chain.back().value.at("document").get<std::string>();
        if(!chain.empty() && (chain.back().value.at("bindingHash")!=bindingHash || chain.back().value.at("baseHash")!=baseHash))
            fail("replica edit has a different confirmed base");
        if(!chain.empty()) {
            const auto first=document(chain.front().value.at("document").get<std::string>(),request.asset);
            if(replicaAuthorityFields(first)!=replicaAuthorityFields(original) ||
               first.at("revision").get<std::uint64_t>()<=original.at("revision").get<std::uint64_t>())
                fail("replica edit history has an invalid initial revision");
        }
        if(!chain.empty() && request.document==previous) {
            const auto predecessor=chain.size()==1?*confirmed:chain[chain.size()-2].value.at("document").get<std::string>();
            if(request.expected!=predecessor)fail("replica edit expected document changed");
            // A previous publication may have failed after its exclusive
            // rename but before the directory entry was synchronized.
            syncEditDirectory(directory);
            if(!d->indexed(d->address(request.asset)) || readDocument(d->metadata(request.asset,true))!=*confirmed ||
               pathVersion(asset).token!=state.token || d->replicaBinding(request.asset)!=binding)
                fail("replica base changed after staging; the draft was retained");
            return {true,true,request.asset,previous,*confirmed,replicaProof(*binding),{}, {}};
        }
        if(request.expected!=previous)fail("replica edit expected document changed");
        const auto before=document(previous,request.asset);
        if(replicaAuthorityFields(proposed)!=replicaAuthorityFields(original) ||
           proposed.at("revision").get<std::uint64_t>()<=before.at("revision").get<std::uint64_t>())
            fail("replica edit changed host ownership or did not advance revision");
        if(chain.size()>=maximumReplicaEditHistory)fail("replica edit history limit reached");
        const Json envelope={{"format","iiFileProvider.ReplicaMetadataEdit"},{"schema",1},{"path",request.asset},
            {"bindingHash",bindingHash},{"baseHash",baseHash},{"previous",chain.empty()?std::string{}:chain.back().id},
            {"baseDocument",chain.empty()?*confirmed:std::string{}},{"document",request.document}};
        const auto bytes=envelope.dump();std::size_t total=bytes.size();
        for(const auto &node:chain)total+=node.value.dump().size();
        if(bytes.size()>maximumReplicaEditBytes || total>maximumReplicaEditHistoryBytes)
            fail("replica edit history exceeds the permitted size");
        if(directory.empty())directory=d->editDirectory(request.asset,true);
        d->publishPrivateRecord(directory/(native::sha256(bytes)+".json"),bytes);
        if(!d->indexed(d->address(request.asset)) || readDocument(d->metadata(request.asset,true))!=*confirmed ||
           pathVersion(asset).token!=state.token || d->replicaBinding(request.asset)!=binding)
            fail("replica base changed after staging; the draft was retained");
        return {true,true,request.asset,request.document,*confirmed,replicaProof(*binding),{}, {}};
    }
    std::vector<Impl::DraftNode> chain;
    {
        std::lock_guard lock(d->mutex);d->checkRoot();
        chain=d->editChain(d->editDirectory(request.asset,false),request.asset);
    }
    if(chain.empty())return {};
    ReplicaEditResult result;result.found=true;result.asset=request.asset;
    result.document=chain.back().value.at("document").get<std::string>();
    result.confirmedDocument=chain.front().value.at("baseDocument").get<std::string>();
    std::optional<std::string> confirmed;
    try {confirmed=read(request.asset);} catch(const std::exception &) {return result;}
    if(!confirmed)return result;
    std::lock_guard lock(d->mutex);d->checkRoot();
    const auto current=d->editChain(d->editDirectory(request.asset,false),request.asset);
    if(current.empty() || current.back().id!=chain.back().id)fail("replica edit changed during inspection");
    try {
        if(!d->indexed(d->address(request.asset)) || readDocument(d->metadata(request.asset,true))!=*confirmed)return result;
        const auto original=document(*confirmed,request.asset),proposed=document(result.document,request.asset);
        const auto first=document(chain.front().value.at("document").get<std::string>(),request.asset);
        const auto asset=d->asset(request.asset,true);const auto state=pathVersion(asset);
        const auto binding=d->verify(request.asset,original,*confirmed,state,true);
        if(!binding || native::sha256(binding->dump())!=chain.back().value.at("bindingHash").get<std::string>() ||
           native::sha256(*confirmed)!=chain.back().value.at("baseHash").get<std::string>() ||
           replicaAuthorityFields(original)!=replicaAuthorityFields(first) ||
           first.at("revision").get<std::uint64_t>()<=original.at("revision").get<std::uint64_t>() ||
           replicaAuthorityFields(original)!=replicaAuthorityFields(proposed) ||
           proposed.at("revision").get<std::uint64_t>()<=original.at("revision").get<std::uint64_t>() ||
           pathVersion(asset).token!=state.token || readDocument(d->metadata(request.asset,true))!=*confirmed ||
           d->replicaBinding(request.asset)!=binding)return result;
        result.applicable=true;result.base=replicaProof(*binding);
    } catch(const std::exception &) {return result;}
    return result;
}

bool DirectoryMetadataIndex::hostMetadataEditPending(const std::string &name) const {
    std::lock_guard lock(d->mutex);d->checkRoot();
    return !d->hostActive(name,false).empty();
}
bool DirectoryMetadataIndex::hostMetadataEditsPending(const fs::path &root) {
    if(!root.is_absolute() || root.lexically_normal()!=root || !fs::is_directory(root) || fs::canonical(root)!=root)
        fail("root must be an existing direct absolute directory");
    Impl probe;probe.root=root;probe.control=root/".iisacc-file-provider";
    std::error_code error;const auto status=fs::symlink_status(probe.control,error);
    if(error && error!=std::errc::no_such_file_or_directory)fail("cannot inspect metadata control directory");
    if(!fs::exists(status) && !fs::is_symlink(status))return false;
    probe.checkRoot();
    const auto active=probe.privateDirectory(probe.control/"host-edit-active",false);
    return !active.empty() && fs::directory_iterator(active)!=fs::directory_iterator();
}
bool DirectoryMetadataIndex::replicaBindingPresentAt(const fs::path &root,const std::string &name) {
    (void)relative(name);
    if(!root.is_absolute() || root.lexically_normal()!=root || !fs::is_directory(root) || fs::canonical(root)!=root)
        fail("root must be an existing direct absolute directory");
    Impl probe;probe.root=root;probe.control=root/".iisacc-file-provider";
    std::error_code error;const auto status=fs::symlink_status(probe.control,error);
    if(error && error!=std::errc::no_such_file_or_directory)fail("cannot inspect metadata control directory");
    if(!fs::exists(status) && !fs::is_symlink(status))return false;
    probe.checkRoot();return probe.replicaBinding(name).has_value();
}
void DirectoryMetadataIndex::validateHostMetadataEdit(const std::string &name,const std::string &expected,
                                                       const std::string &candidate) {
    const auto before=document(expected,name),after=document(candidate,name);
    if(!before.contains("nativeIdentity") || replicaAuthorityFields(before)!=replicaAuthorityFields(after) ||
       after.at("revision").get<std::uint64_t>()<=before.at("revision").get<std::uint64_t>())
        fail("host edit changed its owner or revision");
}

/// Hold one recoverable host edit until its authenticated caller records the
/// journal decision. The private intent and both exchanged names are retained
/// across interruption; this method never resolves a conflict by overwriting it.
HostMetadataEditResult DirectoryMetadataIndex::hostMetadataEdit(const HostMetadataEditRequest &request) {
    using Action=HostMetadataEditRequest::Action;
    using Phase=HostMetadataEditResult::Phase;
    (void)relative(request.asset);
#ifdef _WIN32
    if((request.action==Action::Prepare || request.action==Action::Publish) &&
       !iifp_directory_metadata_windows_exchange_available(d->root.c_str()))
        fail("host edit requires a volume supporting atomic exchange");
#endif
    if(!sha256Text(request.operation) || !sha256Text(request.context))fail("host edit identifiers are invalid");
    if(request.action!=Action::Prepare && request.action!=Action::Inspect && request.action!=Action::Publish &&
       request.action!=Action::Complete && request.action!=Action::Abort)fail("host edit action is invalid");
    if(request.action==Action::Complete && !sha256Text(request.receipt))fail("host edit receipt is invalid");
    if(request.action!=Action::Complete && !request.receipt.empty())fail("unexpected host edit receipt");
    std::lock_guard lock(d->mutex);d->checkRoot();
    std::unique_ptr<TemporaryLease> lease;
    if(request.action!=Action::Inspect) {d->writable();lease=writerLease(d->coordination);}

    const auto validateIntent=[&](const Json &intent) {
        if(intent.at("path")!=request.asset || intent.at("operation")!=request.operation || intent.at("context")!=request.context)
            fail("host edit belongs to a different operation or authority");
        const auto before=document(intent.at("expected").get<std::string>(),request.asset);
        validateHostMetadataEdit(request.asset,intent.at("expected").get<std::string>(),intent.at("document").get<std::string>());
        if(before.at("nativeIdentity")!=intent.at("identity"))
            fail("host edit changed its owner or revision");
    };
    Json requested;
    if(request.action==Action::Prepare) {
        requested={{"format","iiFileProvider.HostMetadataEdit"},{"schema",1},{"path",request.asset},
            {"operation",request.operation},{"context",request.context},{"expected",request.expected},
            {"document",request.document},{"identity",request.original.identity},
            {"version",request.original.contentVersion},{"size",request.original.size}};
        const auto encoded=requested.dump();
        if(encoded.size()>maximumHostEditBytes)fail("host edit intent exceeds the permitted size");
        requested=hostEditDocument(encoded);validateIntent(requested);
    }
    const auto readIntent=[&](const fs::path &directory) {
        const auto intent=hostEditDocument(d->privateBytes(directory/"intent.json",maximumHostEditBytes));
        validateIntent(intent);
        if(request.action==Action::Prepare && intent!=requested)fail("host edit retry changed its evidence");
        return intent;
    };
    const auto resolved=[&](const Json &intent,const Json &resolution) {
        HostMetadataEditResult result;
        result.expected=intent.at("expected").get<std::string>();result.document=intent.at("document").get<std::string>();
        result.receipt=resolution.at("receipt").get<std::string>();
        result.phase=resolution.at("outcome")=="completed"?Phase::Completed:Phase::Aborted;
        if(request.action==Action::Complete && (result.phase!=Phase::Completed || request.receipt!=result.receipt))
            fail("host edit completion conflicts with its recorded resolution");
        if(request.action==Action::Abort && result.phase!=Phase::Aborted)
            fail("host edit abort conflicts with its recorded resolution");
        return result;
    };
    const auto history=d->hostHistory(request.asset,false);
    if(!history.empty()) {
        const auto archived=d->privateDirectory(history/request.operation,false);
        if(!archived.empty()) {
            const auto intent=readIntent(archived);
            const auto resolution=hostResolutionDocument(d->privateBytes(archived/"resolution.json"),intent);
            if(request.action!=Action::Inspect) {
                // A crash may have followed the directory rename but preceded
                // flushing its source parent. Retrying must durably remove the
                // active entry as well as retain the destination entry.
                const auto sourceParent=d->privateDirectory(d->control/"host-edit-active",false);
                if(sourceParent.empty())fail("host edit archive source directory is unavailable");
                syncEditDirectory(sourceParent);syncEditDirectory(history);syncEditDirectory(archived);
            }
            return resolved(intent,resolution);
        }
    }
    auto active=d->hostActive(request.asset,false);
    const auto validateBase=[&](const Json &intent) {
        if(!d->indexed(d->address(request.asset)) || d->replicaBinding(request.asset))
            fail("host edit requires an indexed local owner");
        const auto asset=d->asset(request.asset,true),target=d->metadata(request.asset,true);
        const auto state=pathVersion(asset);
        if(state.identity!=intent.at("identity").get<std::string>() || state.token!=intent.at("version").get<std::string>() ||
           state.size!=intent.at("size").get<std::uint64_t>() ||
           readDocument(target)!=intent.at("expected").get<std::string>())fail("host edit base changed");
        verifyBinding(document(intent.at("expected").get<std::string>(),request.asset),state,true);
        if(fs::hard_link_count(target)!=1 || pathVersion(asset).token!=state.token)
            fail("host edit base is shared or changed");
    };
    if(request.action==Action::Prepare && active.empty()) {
        validateBase(requested);
        active=d->hostActive(request.asset,true);
    }
    if(active.empty()) {
        if(request.action==Action::Inspect)return {};
        fail("host edit operation is absent");
    }
    const auto intentPath=active/"intent.json";
    auto status=fs::symlink_status(intentPath);
    if(!fs::exists(status) && !fs::is_symlink(status)) {
        if(request.action==Action::Inspect) {HostMetadataEditResult result;result.phase=Phase::Conflict;return result;}
        if(request.action!=Action::Prepare)fail("host edit intent requires recovery");
        for(const auto &entry:fs::directory_iterator(active)) { (void)entry;fail("incomplete host edit contains unknown evidence"); }
        validateBase(requested);d->publishPrivateRecord(intentPath,requested.dump(),maximumHostEditBytes);
    }
    const auto intent=readIntent(active);
    const auto proposed=intent.at("document").get<std::string>();
    const auto expected=intent.at("expected").get<std::string>();
    const auto stageDirectory=[&](bool create) {return d->hostStage(request.asset,create);};
    const auto stageFile=[&](bool create) {
        const auto directory=stageDirectory(create);
        return directory.empty()?fs::path{}:directory/(request.operation+".json");
    };
    // After an exchange this file is the user's former adjacent document and
    // may have its original permissions. Its parent is owner-only; never chmod
    // the retained user file merely to inspect it.
    const auto stageBytes=[&](const fs::path &file) {
        const auto state=fs::symlink_status(file);
        if(fs::is_symlink(state) || !fs::is_regular_file(state) || fs::canonical(file)!=file || fs::hard_link_count(file)!=1)
            fail("host edit stage is unavailable or shared");
        const auto before=pathVersion(file);const auto bytes=readDocument(file);
        if(pathVersion(file).token!=before.token)fail("host edit stage changed while reading");
        return bytes;
    };
    if(request.action==Action::Prepare) {
        auto stage=stageFile(false);status=stage.empty()?fs::file_status{}:fs::symlink_status(stage);
        if(stage.empty() || (!fs::exists(status) && !fs::is_symlink(status))) {
            validateBase(intent);stage=stageFile(true);d->publishPrivateRecord(stage,proposed);
        }
    }
    const auto phase=[&] {
        try {
            if(!d->indexed(d->address(request.asset)) || d->replicaBinding(request.asset))return Phase::Conflict;
            const auto asset=d->asset(request.asset,true),target=d->metadata(request.asset,true),stage=stageFile(false);
            if(stage.empty() || fs::hard_link_count(target)!=1)return Phase::Conflict;
            const auto state=pathVersion(asset);
            if(state.identity!=intent.at("identity").get<std::string>() || state.token!=intent.at("version").get<std::string>() ||
               state.size!=intent.at("size").get<std::uint64_t>())
                return Phase::Conflict;
            const auto current=readDocument(target),retained=stageBytes(stage);
            if(pathVersion(asset).token!=state.token || readDocument(target)!=current || stageBytes(stage)!=retained)
                return Phase::Conflict;
            if(current==expected && retained==proposed)return Phase::Prepared;
            if(current==proposed && retained==expected)return Phase::Published;
        } catch(const std::exception &) {}
        return Phase::Conflict;
    };
    HostMetadataEditResult result;result.expected=expected;result.document=proposed;result.phase=phase();
    const auto resolutionPath=active/"resolution.json";
    status=fs::symlink_status(resolutionPath);
    const bool hasResolution=fs::exists(status) || fs::is_symlink(status);
    if(request.action==Action::Inspect || request.action==Action::Prepare)return result;
    if(request.action==Action::Publish) {
        if(hasResolution)fail("host edit already has a terminal resolution");
        if(result.phase==Phase::Prepared)exchangeHostDocuments(stageFile(false),d->metadata(request.asset,true));
        else if(result.phase!=Phase::Published)fail("host edit base changed before publication");
        syncEditDirectory(stageFile(false).parent_path());syncEditDirectory(d->metadata(request.asset,true).parent_path());
        result.phase=phase();
        if(result.phase!=Phase::Published)fail("host edit publication requires reconciliation");
        return result;
    }
    const auto desired=request.action==Action::Complete?Phase::Published:Phase::Prepared;
    if(result.phase!=desired)fail("host edit cannot resolve without matching retained evidence");
    const Json terminal={{"format","iiFileProvider.HostMetadataResolution"},{"schema",1},
        {"operation",request.operation},{"context",request.context},
        {"outcome",request.action==Action::Complete?"completed":"aborted"},
        {"receipt",request.action==Action::Complete?request.receipt:std::string{}}};
    if(hasResolution) {
        const auto existing=hostResolutionDocument(d->privateBytes(resolutionPath),intent);
        if(existing!=terminal)fail("host edit resolution conflicts with its recorded outcome");
    } else d->publishPrivateRecord(resolutionPath,terminal.dump());
    if(phase()!=desired)fail("host edit changed before its resolution was archived");
    if(request.action==Action::Complete) {
        // A completed authenticated host edit contributes metadata documents
        // only. Retrying after an interrupted archive is idempotent.
        Transaction transaction(d->db);
        d->recordHistory(request.asset,expected);d->recordHistory(request.asset,proposed);
        transaction.commit();
    }
    const auto destination=d->hostHistory(request.asset,true)/request.operation;
    archiveEditDirectory(active,destination);
    return resolved(intent,terminal);
}

/// Preserve the previous replica document until an authenticated caller has
/// installed and verified its successor. A private active marker gates all
/// ordinary consumers; conflicts retain both documents for reconciliation.
ReplicaRebindResult DirectoryMetadataIndex::replicaRebind(const ReplicaRebindRequest &request,
                                                          std::stop_token cancellation) {
    using Action=ReplicaRebindRequest::Action;
    using Phase=ReplicaRebindResult::Phase;
    (void)relative(request.asset);
#ifdef _WIN32
    if((request.action==Action::Prepare || request.action==Action::Publish) &&
       !iifp_directory_metadata_windows_exchange_available(d->root.c_str()))
        fail("replica rebind requires a volume supporting atomic exchange");
#endif
    if(!sha256Text(request.operation))fail("replica rebind operation is invalid");
    if(request.action!=Action::Prepare && request.action!=Action::Inspect && request.action!=Action::Publish &&
       request.action!=Action::Bind && request.action!=Action::Finalize && request.action!=Action::Complete &&
       request.action!=Action::Abort)fail("replica rebind action is invalid");
    if(request.action!=Action::Inspect)validateReplicaProof(request.accepted);
    if(cancellation.stop_requested())fail("replica rebind was cancelled");
    std::unique_lock lock(d->mutex);d->checkRoot();
    std::unique_ptr<TemporaryLease> lease;
    if(request.action!=Action::Inspect) {d->writable();lease=writerLease(d->coordination);}
    const auto historyDirectory=[&](bool create) {
        const auto parent=d->privateDirectory(d->control/"replica-rebind-history",create);
        return parent.empty()?fs::path{}:d->privateDirectory(parent/native::sha256(request.asset),create);
    };
    const auto stageFile=[&](bool create) {
        const auto directory=d->replicaRebindStage(request.asset,create);
        return directory.empty()?fs::path{}:directory/(request.operation+".json");
    };
    const auto safeDocument=[&](const fs::path &path) {
        const auto status=fs::symlink_status(path);
        if(fs::is_symlink(status) || !fs::is_regular_file(status) || fs::canonical(path)!=path || fs::hard_link_count(path)!=1)
            fail("replica rebind document is unavailable or shared");
        const auto before=pathVersion(path);const auto bytes=readDocument(path);
        if(pathVersion(path).token!=before.token)fail("replica rebind document changed while reading");
        return std::pair{bytes,before};
    };
    const auto readIntent=[&](const fs::path &directory) {
        const auto intent=replicaRebindDocument(d->privateBytes(directory/"intent.json",maximumHostEditBytes));
        if(intent.at("path")!=request.asset || intent.at("operation")!=request.operation)
            fail("replica rebind belongs to a different operation");
        if(request.action!=Action::Inspect &&
           (intent.at("document")!=request.document ||
            replicaProofFields(replicaProof(intent.at("accepted")))!=replicaProofFields(request.accepted)))
            fail("replica rebind retry changed its accepted evidence");
        return intent;
    };
    const auto makeResult=[&](const Json &intent,Phase phase) {
        ReplicaRebindResult result;result.phase=phase;
        result.previousDocument=intent.at("previousDocument").get<std::string>();
        result.document=intent.at("document").get<std::string>();
        result.documentIdentity=intent.at("stageIdentity").get<std::string>();
        result.previous=replicaProof(bindingDocument(intent.at("previousBinding").get<std::string>()));
        result.accepted=replicaProof(intent.at("accepted"));return result;
    };
    const auto resolution=[&](const fs::path &directory,const Json &intent) {
        Json terminal;
        try {terminal=Json::parse(d->privateBytes(directory/"resolution.json"));}
        catch(const std::exception &) {fail("replica rebind resolution is invalid");}
        if(!terminal.is_object() || terminal.size()!=4 ||
           terminal.value("format",std::string{})!="iiFileProvider.ReplicaRebindResolution" ||
           terminal.value("schema",0)!=1 || !terminal.contains("operation") ||
           terminal["operation"]!=intent.at("operation") || !terminal.contains("outcome") ||
           !terminal["outcome"].is_string())fail("replica rebind resolution is invalid");
        const auto outcome=terminal["outcome"].get<std::string>();
        if(outcome!="completed" && outcome!="aborted")fail("replica rebind resolution is invalid");
        const auto phase=outcome=="completed"?Phase::Completed:Phase::Aborted;
        if(((request.action==Action::Complete || request.action==Action::Finalize) && phase!=Phase::Completed) ||
           (request.action==Action::Abort && phase!=Phase::Aborted))
            fail("replica rebind resolution conflicts with the request");
        return makeResult(intent,phase);
    };
    auto history=historyDirectory(false);
    if(!history.empty()) {
        const auto archived=d->privateDirectory(history/request.operation,false);
        if(!archived.empty()) {
            const auto intent=readIntent(archived);const auto result=resolution(archived,intent);
            if(request.action!=Action::Inspect) {
                const auto source=d->privateDirectory(d->control/"host-edit-active",false);
                if(source.empty())fail("replica rebind archive source is unavailable");
                syncEditDirectory(source);syncEditDirectory(history);syncEditDirectory(archived);
            }
            return result;
        }
    }
    auto active=d->hostActive(request.asset,false);
    const auto baseline=[&] {
        if(!d->indexed(d->address(request.asset)))fail("replica rebind requires an indexed binding");
        const auto binding=d->replicaBinding(request.asset);
        if(!binding)fail("replica rebind requires an existing binding");
        const auto previous=replicaProof(*binding);validateReplicaProof(previous);
        const auto target=d->metadata(request.asset,true);const auto old=safeDocument(target);
        const auto asset=d->asset(request.asset,true);const auto state=pathVersion(asset);
        if(state.identity!=binding->at("localIdentity").get<std::string>() || state.size!=previous.assetSize ||
           old.first.size()!=previous.documentSize || native::sha256(old.first)!=previous.documentHash ||
           pathVersion(asset).token!=state.token)fail("replica rebind baseline changed");
        return std::tuple{*binding,old.first,old.second.identity};
    };
    if(request.action==Action::Prepare && active.empty()) {
        const auto [binding,previousDocument,oldIdentity]=baseline();
        const auto stage=stageFile(false);
        if(!stage.empty()) {
            const auto status=fs::symlink_status(stage);
            if(fs::exists(status) || fs::is_symlink(status))fail("replica rebind stage requires reconciliation");
        }
        // Validate both documents and the full authority before creating an
        // active marker. Native identity placeholders are only used here.
        const Json candidate={{"format","iiFileProvider.ReplicaMetadataRebind"},{"schema",1},
            {"path",request.asset},{"operation",request.operation},{"previousBinding",binding.dump()},
            {"previousDocument",previousDocument},{"document",request.document},
            {"accepted",replicaProofFields(request.accepted)},{"stageIdentity","pending-stage"},
            {"oldDocumentIdentity",oldIdentity}};
        (void)replicaRebindDocument(candidate.dump());
        active=d->hostActive(request.asset,true);
    }
    if(active.empty()) {
        if(request.action==Action::Inspect)return {};
        fail("replica rebind operation is absent");
    }
    const auto intentPath=active/"intent.json";auto status=fs::symlink_status(intentPath);
    if(!fs::exists(status) && !fs::is_symlink(status)) {
        if(request.action==Action::Inspect) {ReplicaRebindResult result;result.phase=Phase::Conflict;return result;}
        if(request.action!=Action::Prepare)fail("replica rebind intent requires recovery");
        for(const auto &entry:fs::directory_iterator(active)) {(void)entry;fail("incomplete replica rebind contains unknown evidence");}
        const auto [binding,previousDocument,oldIdentity]=baseline();
        const Json candidate={{"format","iiFileProvider.ReplicaMetadataRebind"},{"schema",1},
            {"path",request.asset},{"operation",request.operation},{"previousBinding",binding.dump()},
            {"previousDocument",previousDocument},{"document",request.document},
            {"accepted",replicaProofFields(request.accepted)},{"stageIdentity","pending-stage"},
            {"oldDocumentIdentity",oldIdentity}};
        (void)replicaRebindDocument(candidate.dump());
        auto stage=stageFile(false);status=stage.empty()?fs::file_status{}:fs::symlink_status(stage);
        if(stage.empty() || (!fs::exists(status) && !fs::is_symlink(status))) {
            stage=stageFile(true);d->publishPrivateRecord(stage,request.document);
        }
        const auto saved=safeDocument(stage);
        if(saved.first!=request.document)fail("replica rebind stage differs from its request");
        auto intent=candidate;intent["stageIdentity"]=saved.second.identity;
        const auto encoded=intent.dump();if(encoded.size()>maximumHostEditBytes)fail("replica rebind intent is too large");
        (void)replicaRebindDocument(encoded);
        const auto [checkedBinding,checkedDocument,checkedIdentity]=baseline();
        if(checkedBinding!=binding || checkedDocument!=previousDocument || checkedIdentity!=oldIdentity)
            fail("replica rebind baseline changed during preparation");
        d->publishPrivateRecord(intentPath,encoded,maximumHostEditBytes);
    }
    const auto intent=readIntent(active);
    const auto previousBinding=bindingDocument(intent.at("previousBinding").get<std::string>());
    const auto previous=replicaProof(previousBinding),accepted=replicaProof(intent.at("accepted"));
    const auto phase=[&] {
        try {
            if(!d->indexed(d->address(request.asset)))return Phase::Conflict;
            const auto binding=d->replicaBinding(request.asset);if(!binding)return Phase::Conflict;
            if(binding->at("localIdentity")!=previousBinding.at("localIdentity") ||
               binding->at("ownerIdentity")!=previousBinding.at("ownerIdentity") ||
               binding->at("fileKey")!=previousBinding.at("fileKey"))return Phase::Conflict;
            const auto asset=d->asset(request.asset,true),target=d->metadata(request.asset,true),stage=stageFile(false);
            if(stage.empty())return Phase::Conflict;
            const auto original=pathVersion(asset);
            const auto current=safeDocument(target),retained=safeDocument(stage);
            if(original.identity!=previousBinding.at("localIdentity").get<std::string>() || original.size!=previous.assetSize ||
               pathVersion(asset).token!=original.token)return Phase::Conflict;
            const bool oldBinding=replicaProofFields(replicaProof(*binding))==replicaProofFields(previous);
            const bool newBinding=replicaProofFields(replicaProof(*binding))==replicaProofFields(accepted);
            if(oldBinding && current.first==intent.at("previousDocument").get<std::string>() &&
               current.second.identity==intent.at("oldDocumentIdentity").get<std::string>() &&
               retained.first==intent.at("document").get<std::string>() &&
               retained.second.identity==intent.at("stageIdentity").get<std::string>())return Phase::Prepared;
            if(current.first==intent.at("document").get<std::string>() &&
               current.second.identity==intent.at("stageIdentity").get<std::string>() &&
               retained.first==intent.at("previousDocument").get<std::string>() &&
               retained.second.identity==intent.at("oldDocumentIdentity").get<std::string>()) {
                if(oldBinding)return Phase::Published;
                if(newBinding)return Phase::Bound;
            }
        } catch(const std::exception &) {}
        return Phase::Conflict;
    };
    auto current=phase();
    const auto resolutionPath=active/"resolution.json";status=fs::symlink_status(resolutionPath);
    const bool hasResolution=fs::exists(status) || fs::is_symlink(status);
    if(request.action==Action::Inspect || request.action==Action::Prepare)return makeResult(intent,current);
    if(request.action==Action::Publish) {
        if(hasResolution)fail("replica rebind already has a resolution");
        if(current==Phase::Prepared)exchangeHostDocuments(stageFile(false),d->metadata(request.asset,true));
        else if(current!=Phase::Published && current!=Phase::Bound)fail("replica rebind base changed before publication");
        syncEditDirectory(stageFile(false).parent_path());syncEditDirectory(d->metadata(request.asset,true).parent_path());
        current=phase();if(current!=Phase::Published && current!=Phase::Bound)fail("replica rebind publication needs reconciliation");
        return makeResult(intent,current);
    }
    if(request.action==Action::Bind || request.action==Action::Complete) {
        if(current!=Phase::Published && current!=Phase::Bound)fail("replica rebind cannot complete without its documents");
        // Hash without holding either local or cross-process writer lock. The
        // active marker remains in place and advance revalidates it twice.
        lease.reset();lock.unlock();
        try {advanceReplicaBindingImpl(request.asset,previous,intent.at("previousDocument").get<std::string>(),
                                       accepted,cancellation,request.operation);}
        catch(...) {
            const auto failure=std::current_exception();lock.lock();history=historyDirectory(false);
            const bool archived=!history.empty() && !d->privateDirectory(history/request.operation,false).empty();
            lock.unlock();if(archived)return replicaRebind(request,cancellation);std::rethrow_exception(failure);
        }
        lock.lock();lease=writerLease(d->coordination);history=historyDirectory(false);
        if(!history.empty() && !d->privateDirectory(history/request.operation,false).empty()) {
            lease.reset();lock.unlock();return replicaRebind(request,cancellation);
        }
        active=d->hostActive(request.asset,false);
        if(active.empty() || readIntent(active)!=intent || phase()!=Phase::Bound)
            fail("replica rebind changed during verification");
        current=Phase::Bound;
        if(request.action==Action::Bind)return makeResult(intent,current);
    } else if(request.action==Action::Finalize) {
        if(current!=Phase::Bound)fail("replica rebind requires verification before finalization");
    } else if(current!=Phase::Prepared)fail("replica rebind cannot abort after publication");
    const auto finalizable=[&] {
        if(request.action==Action::Abort)return true;
        const auto binding=d->replicaBinding(request.asset);
        if(!binding || phase()!=Phase::Bound)return false;
        const auto state=pathVersion(d->asset(request.asset,true));
        if(binding->at("localVersion").get<std::string>()==state.token)return true;
        const auto observed=d->verifiedReplicas.find(request.asset);
        return observed!=d->verifiedReplicas.end() && observed->second.version==state.token && observed->second.binding==*binding;
    };
    if(!finalizable())fail("replica rebind needs a fresh original verification");
    const Json terminal={{"format","iiFileProvider.ReplicaRebindResolution"},{"schema",1},
        {"operation",request.operation},{"outcome",request.action==Action::Abort?"aborted":"completed"}};
    status=fs::symlink_status(resolutionPath);
    if(fs::exists(status) || fs::is_symlink(status)) {
        const auto existing=resolution(active,intent);
        if(((request.action==Action::Complete || request.action==Action::Finalize) && existing.phase!=Phase::Completed) ||
           (request.action==Action::Abort && existing.phase!=Phase::Aborted))fail("replica rebind resolution changed");
    } else d->publishPrivateRecord(resolutionPath,terminal.dump());
    if(phase()!=current || !finalizable())fail("replica rebind changed before archiving");
    const auto destination=historyDirectory(true)/request.operation;
    archiveEditDirectory(active,destination);
    return makeResult(intent,request.action==Action::Abort?Phase::Aborted:Phase::Completed);
}

/// Publish or compare-and-replace one document before committing its path.
void DirectoryMetadataIndex::put(const std::string &name,const std::string &bytes,const std::optional<std::string> &expected) {
    const auto next=document(bytes,name); std::lock_guard lock(d->mutex); d->writable(); auto lease=writerLease(d->coordination);
    d->requireNoHostEdit(name);
    if(d->replicaBinding(name))fail("replica metadata edits require a coordinated authority contract");
    const auto target=d->metadata(name,true); const auto location=d->address(name); const auto state=fs::symlink_status(target);
    if(next.contains("nativeIdentity"))verifyBinding(next,pathVersion(d->asset(name,true)));
    if(fs::is_symlink(state) || (fs::exists(state) && !fs::is_regular_file(state)))fail("metadata path is redirected");
    std::optional<std::string> before;
    if(fs::exists(state)) {
        before=readDocument(target); const auto prior=document(*before,name);
        if(expected && *expected!=*before)fail("metadata revision conflict");
        if(*before!=bytes && !expected)fail("metadata revision conflict");
        if(*before!=bytes && (prior["fileKey"]!=next["fileKey"] || prior["revision"].get<std::uint64_t>()>=next["revision"].get<std::uint64_t>()))
            fail("metadata owner or revision conflict");
        if(prior.contains("nativeIdentity") && (!next.contains("nativeIdentity") || prior["nativeIdentity"]!=next["nativeIdentity"]))
            fail("metadata native identity cannot be replaced");
    } else if(expected)fail("expected metadata is missing");
    bool published=false;
    try {
        Transaction transaction(d->db);
        if(!before) { native::File::create(target,bytes); published=true; }
        else if(*before!=bytes) { native::File::update(target,*before,bytes); published=true; }
        if(before)d->recordHistory(name,*before);
        d->recordHistory(name,bytes);
        Query insert(d->db,"INSERT OR IGNORE INTO metadata_paths(path) VALUES(?)"); insert.bind(1,location); (void)insert.row();
        transaction.commit();
    } catch(...) {
        if(published) {
            try { if(before)native::File::update(target,bytes,*before); else (void)native::File::remove(target); }
            catch(...) { fail("metadata publication failed and requires reconciliation"); }
        }
        throw;
    }
}
std::string DirectoryMetadataIndex::observeAsset(const std::string &name) {
    std::lock_guard lock(d->mutex);d->writable();auto lease=writerLease(d->coordination);
    d->requireNoHostEdit(name);
    const auto asset=d->asset(name,true),target=d->metadata(name,true);
    const auto location=d->address(name);
    const auto observed=pathVersion(asset);
    const auto status=fs::symlink_status(target);
    if(d->indexed(location)) {
        if(fs::is_symlink(status) || !fs::is_regular_file(status))fail("metadata index and document disagree");
        const auto bytes=readDocument(target);const auto value=document(bytes,name);
        (void)d->verify(name,value,bytes,observed,true);
        if(pathVersion(d->asset(name,true)).identity!=observed.identity)fail("asset changed during observation");
        return bytes;
    }
    if(fs::exists(status) || fs::is_symlink(status))fail("unindexed metadata requires explicit verification");
    std::string generated;
    {Query key(d->db,"SELECT lower(hex(randomblob(16)))");
     if(!key.row())fail("cannot create a metadata identity");generated=key.string(0);}
    const Json metadata{{"title",""},{"description",""},{"keywords",Json::array()},
        {"rating",0},{"color","none"},{"fields",Json::object()},{"collections",Json::array()}};
    const Json value{{"format","iiFileProvider.Metadata"},{"schema",1},{"fileKey","file-"+generated},
        {"path",name},{"revision",std::uint64_t(1)},{"nativeIdentity",observed.identity},
        {"metadata",metadata},{"collections",Json::array()}};
    const auto bytes=value.dump();(void)document(bytes,name);
    bool published=false;
    try {
        Transaction transaction(d->db);
        native::File::create(target,bytes);published=true;
        Query insert(d->db,"INSERT INTO metadata_paths(path) VALUES(?)");insert.bind(1,location);(void)insert.row();
        d->recordHistory(name,bytes);
        if(pathVersion(d->asset(name,true)).identity!=observed.identity)fail("asset changed during observation");
        transaction.commit();
    } catch (...) {
        if(published)try {
            if(readDocument(target)!=bytes || !native::File::remove(target))fail("metadata publication requires reconciliation");
        } catch (...) {fail("metadata publication failed and requires reconciliation");}
        throw;
    }
    return bytes;
}
/// Accept only an already-authenticated pair whose exact local bytes remain
/// stable throughout hashing and private-index publication. No source document
/// is changed, and a prior local owner or different binding is never replaced.
void DirectoryMetadataIndex::acceptReplicaBinding(const std::string &name,const ReplicaMetadataProof &proof,
                                                   std::stop_token cancellation) {
    validateReplicaProof(proof);
    const auto interrupted=[&] {if(cancellation.stop_requested())fail("replica verification was cancelled");};
    interrupted();
    fs::path target;std::string bytes;Json metadata;NativeVersion observed;
    {
        std::lock_guard lock(d->mutex);d->writable();
        d->requireNoHostEdit(name);
        target=d->asset(name,true);bytes=readDocument(d->metadata(name,true));metadata=document(bytes,name);
        if(!metadata.contains("nativeIdentity"))fail("replica document requires a verified owner");
        observed=pathVersion(target);
        if(observed.size!=proof.assetSize || bytes.size()!=proof.documentSize || native::sha256(bytes)!=proof.documentHash)
            fail("replica files do not match the committed proof");
    }
    native::Device input(false);input.open(target,{.read=true,.noFollow=true});
    const auto opened=nativeVersion(input.handle());
    if(opened.token!=observed.token || pathVersion(target).token!=opened.token)fail("replica asset changed before verification");
    const auto assetHash=native::sha256Stream(input,opened.size,cancellation);
    interrupted();
    if(input.pos()<0 || std::uint64_t(input.pos())!=opened.size || assetHash!=proof.assetHash
       || nativeVersion(input.handle()).token!=opened.token || pathVersion(target).token!=opened.token)
        fail("replica asset changed or did not match its committed hash");
    std::lock_guard lock(d->mutex);d->writable();auto lease=writerLease(d->coordination);
    d->requireNoHostEdit(name);
    interrupted();
    if(d->asset(name,true)!=target || pathVersion(target).token!=opened.token || nativeVersion(input.handle()).token!=opened.token
       || readDocument(d->metadata(name,true))!=bytes)fail("replica files changed before binding");
    const Json binding{{"format","iiFileProvider.ReplicaMetadataBinding"},{"schema",1},{"path",name},
        {"accountScope",proof.accountScope},{"hostPeer",proof.hostPeer},{"container",proof.container},{"authority",proof.authority},
        {"assetRevision",proof.assetRevision},{"documentRevision",proof.documentRevision},{"assetHash",proof.assetHash},
        {"documentHash",proof.documentHash},{"assetSize",proof.assetSize},{"documentSize",proof.documentSize},
        {"fileKey",metadata.at("fileKey")},{"ownerIdentity",metadata.at("nativeIdentity")},
        {"localIdentity",opened.identity},{"localVersion",opened.token}};
    const auto encoded=binding.dump();(void)bindingDocument(encoded);
    const auto previous=d->replicaBinding(name);const auto location=d->address(name);
    if(previous && *previous!=binding) {
        auto comparable=binding;comparable["localVersion"]=previous->at("localVersion");
        // An otherwise identical proof can be repeated after a preview changes
        // ctime. The complete asset has already been hashed through the pinned
        // handle; the current preview must also describe that same native state.
        if(*previous!=comparable || !native::Presentation::load(target))
            fail("replica binding conflicts with existing ownership");
    }
    if(d->indexed(location) && !previous)fail("replica binding conflicts with an existing local owner");
    const auto destination=d->replicaPath(name,true);bool created=false;
    try {
        if(!previous) {
            native::File::create(destination,encoded);created=true;
            fs::permissions(destination,fs::perms::owner_read|fs::perms::owner_write);
        }
        Transaction transaction(d->db);
        Query insert(d->db,"INSERT OR IGNORE INTO metadata_paths(path) VALUES(?)");insert.bind(1,location);(void)insert.row();
        d->recordHistory(name,bytes);
        if(pathVersion(d->asset(name,true)).token!=opened.token || nativeVersion(input.handle()).token!=opened.token
           || readDocument(d->metadata(name,true))!=bytes || d->replicaBinding(name)!=std::optional<Json>(previous?*previous:binding))
            fail("replica files changed during binding");
        interrupted();transaction.commit();
    } catch (...) {
        if(created)try {
            if(readDocument(destination)!=encoded || !native::File::remove(destination))fail("replica binding rollback failed");
        } catch (...) {fail("replica binding requires reconciliation");}
        throw;
    }
    if(previous && previous->at("localVersion")!=opened.token)d->rememberReplica(name,opened,*previous);
}
/// Advance only an unchanged resident original to the exact host document
/// already installed by an authenticated upper layer. Prior private evidence
/// is preserved before publication, so a lost reply can be retried safely.
void DirectoryMetadataIndex::advanceReplicaBinding(const std::string &name,const ReplicaMetadataProof &previous,
        const std::string &previousDocument,const ReplicaMetadataProof &accepted,std::stop_token cancellation) {
    advanceReplicaBindingImpl(name,previous,previousDocument,accepted,cancellation,{});
}
/// A rebind operation may bypass its own active marker only while its exact
/// retained evidence remains present. The mutex protects both checks; the
/// caller's authenticated proof is still required on every mutation.
void DirectoryMetadataIndex::advanceReplicaBindingImpl(const std::string &name,const ReplicaMetadataProof &previous,
        const std::string &previousDocument,const ReplicaMetadataProof &accepted,std::stop_token cancellation,
        const std::string &rebindOperation) {
    validateReplicaProof(previous);validateReplicaProof(accepted);
    const auto before=document(previousDocument,name);
    if(previousDocument.size()!=previous.documentSize || native::sha256(previousDocument)!=previous.documentHash ||
       previous.accountScope!=accepted.accountScope || previous.hostPeer!=accepted.hostPeer ||
       previous.container!=accepted.container || previous.authority!=accepted.authority ||
       previous.assetRevision!=accepted.assetRevision || previous.assetHash!=accepted.assetHash ||
       previous.assetSize!=accepted.assetSize || previous.documentRevision==accepted.documentRevision ||
       !before.contains("nativeIdentity"))fail("replica advance has an invalid previous authority");
    const auto interrupted=[&] {if(cancellation.stop_requested())fail("replica verification was cancelled");};
    const auto validateMarker=[&] {
        if(rebindOperation.empty()) {d->requireNoHostEdit(name);return;}
        const auto active=d->hostActive(name,false);
        if(active.empty())fail("replica rebind marker is missing");
        const auto intent=replicaRebindDocument(d->privateBytes(active/"intent.json",maximumHostEditBytes));
        const auto binding=bindingDocument(intent.at("previousBinding").get<std::string>());
        if(intent.at("path")!=name || intent.at("operation")!=rebindOperation ||
           intent.at("previousDocument")!=previousDocument ||
           replicaProofFields(replicaProof(binding))!=replicaProofFields(previous) ||
           replicaProofFields(replicaProof(intent.at("accepted")))!=replicaProofFields(accepted))
            fail("replica rebind marker has different evidence");
    };
    interrupted();fs::path target;std::string bytes;Json after;NativeVersion observed;
    {
        std::lock_guard lock(d->mutex);d->writable();
        validateMarker();
        if(!d->indexed(d->address(name)))fail("replica advance requires an indexed binding");
        target=d->asset(name,true);bytes=readDocument(d->metadata(name,true));after=document(bytes,name);
        observed=pathVersion(target);
        if(observed.size!=accepted.assetSize || bytes.size()!=accepted.documentSize ||
           native::sha256(bytes)!=accepted.documentHash || replicaAuthorityFields(before)!=replicaAuthorityFields(after) ||
           after.at("revision").get<std::uint64_t>()<=before.at("revision").get<std::uint64_t>())
            fail("replica advance does not match its accepted document");
    }
    native::Device input(false);input.open(target,{.read=true,.noFollow=true});
    const auto opened=nativeVersion(input.handle());
    if(opened.token!=observed.token || pathVersion(target).token!=opened.token)fail("replica asset changed before verification");
    const auto hash=native::sha256Stream(input,opened.size,cancellation);interrupted();
    if(input.pos()<0 || std::uint64_t(input.pos())!=opened.size || hash!=accepted.assetHash ||
       nativeVersion(input.handle()).token!=opened.token || pathVersion(target).token!=opened.token)
        fail("replica asset changed or did not match its accepted hash");
    std::lock_guard lock(d->mutex);d->writable();auto lease=writerLease(d->coordination);interrupted();
    validateMarker();
    if(!d->indexed(d->address(name)) || d->asset(name,true)!=target || pathVersion(target).token!=opened.token ||
       nativeVersion(input.handle()).token!=opened.token || readDocument(d->metadata(name,true))!=bytes)
        fail("replica files changed before advance");
    const Json next{{"format","iiFileProvider.ReplicaMetadataBinding"},{"schema",1},{"path",name},
        {"accountScope",accepted.accountScope},{"hostPeer",accepted.hostPeer},{"container",accepted.container},
        {"authority",accepted.authority},{"assetRevision",accepted.assetRevision},{"documentRevision",accepted.documentRevision},
        {"assetHash",accepted.assetHash},{"documentHash",accepted.documentHash},{"assetSize",accepted.assetSize},
        {"documentSize",accepted.documentSize},{"fileKey",after.at("fileKey")},{"ownerIdentity",after.at("nativeIdentity")},
        {"localIdentity",opened.identity},{"localVersion",opened.token}};
    const auto encoded=next.dump();(void)bindingDocument(encoded);
    const auto current=d->replicaBinding(name);if(!current)fail("replica advance requires an existing binding");
    const auto historyId=native::sha256(Json{{"path",name},{"previous",replicaProofFields(previous)},
                                             {"accepted",replicaProofFields(accepted)}}.dump());
    const auto historyDirectory=[&](bool create) {
        const auto parent=d->privateDirectory(d->control/"replica-binding-history",create);
        return parent.empty()?fs::path{}:d->privateDirectory(parent/native::sha256(name),create);
    };
    const auto validatePrevious=[&](const Json &value) {
        if(value.at("path")!=name || replicaProofFields(replicaProof(value))!=replicaProofFields(previous) ||
           value.at("fileKey")!=before.at("fileKey") || value.at("ownerIdentity")!=before.at("nativeIdentity") ||
           value.at("localIdentity")!=opened.identity)fail("replica advance has a different prior owner");
        if(value.at("localVersion")!=opened.token) {
            const auto found=d->verifiedReplicas.find(name);
            if((found==d->verifiedReplicas.end() || found->second.version!=opened.token || found->second.binding!=value)
               && !native::Presentation::load(target))fail("replica advance requires a current prior observation");
        }
    };
    const auto finish=[&] {
        interrupted();
        if(!d->indexed(d->address(name)) || pathVersion(target).token!=opened.token ||
           nativeVersion(input.handle()).token!=opened.token || readDocument(d->metadata(name,true))!=bytes)
            fail("replica files changed during advance");
    };
    const auto recordAdvance=[&] {
        Transaction transaction(d->db);
        d->recordHistory(name,previousDocument);d->recordHistory(name,bytes);
        transaction.commit();
    };
    auto comparable=next;comparable["localVersion"]=current->at("localVersion");
    const bool alreadyApplied=*current==next || (*current==comparable && native::Presentation::load(target));
    if(alreadyApplied) {
        const auto directory=historyDirectory(false);
        if(directory.empty())fail("replica advance has no preserved prior binding");
        const auto history=bindingDocument(d->privateBytes(directory/(historyId+".json")));
        validatePrevious(history);syncEditDirectory(directory);
        syncEditDirectory(d->replicaPath(name,false).parent_path());finish();
        if(d->replicaBinding(name)!=current)fail("replica binding changed during advance");
        if(*current!=next)d->rememberReplica(name,opened,*current);
        recordAdvance();
        return;
    }
    validatePrevious(*current);
    const auto directory=historyDirectory(true),history=directory/(historyId+".json");
    const auto status=fs::symlink_status(history);
    if(fs::exists(status) || fs::is_symlink(status)) {
        if(d->privateBytes(history)!=current->dump())fail("replica advance history conflicts with prior binding");
    } else d->publishPrivateRecord(history,current->dump());
    // Publication may already have succeeded before an earlier directory
    // synchronization error. Never advance the binding until it is retried.
    syncEditDirectory(directory);
    finish();
    const auto destination=d->replicaPath(name,false);
    if(readDocument(destination)!=current->dump() || d->replicaBinding(name)!=current)
        fail("replica binding changed before advance");
    native::AtomicSave output;output.open(destination);
#ifndef _WIN32
    if(!output.setPermissions(fs::perms::owner_read|fs::perms::owner_write))fail("cannot make replica binding private");
#endif
    std::size_t written=0;
    while(written<encoded.size()) {
        const auto count=output.device().write(encoded.data()+written,static_cast<std::int64_t>(encoded.size()-written));
        if(count<=0)fail("cannot write advanced replica binding");written+=static_cast<std::size_t>(count);
    }
    if(readDocument(destination)!=current->dump() || d->replicaBinding(name)!=current)
        fail("replica binding changed before advance");
    finish();const auto published=output.commit(true);
    if(!published.succeeded)fail("cannot publish advanced replica binding");
    syncEditDirectory(destination.parent_path());finish();
    if(d->replicaBinding(name)!=std::optional<Json>(next))fail("replica binding changed during advance");
    recordAdvance();
}
/// Stream the selected original and publish only its hash and metadata. The
/// writer lease is acquired after hashing so a large file does not block other
/// metadata owners; both the opened handle and path are revalidated before commit.
std::string DirectoryMetadataIndex::indexAsset(const std::string &name,std::stop_token cancellation) {
    const auto interrupted=[&] { if(cancellation.stop_requested())fail("file hashing was cancelled"); };
    interrupted();
    fs::path target;
    {
        std::lock_guard lock(d->mutex);d->writable();d->requireNoHostEdit(name);
        if(d->replicaBinding(name))fail("replica hashing requires a coordinated authority contract");
        target=d->asset(name,true);
        const auto sidecar=d->metadata(name,true);
        const auto status=fs::symlink_status(sidecar);
        const auto location=d->address(name);
        if(d->indexed(location)) {
            if(fs::is_symlink(status) || !fs::is_regular_file(status))fail("metadata index and document disagree");
            const auto bytes=readDocument(sidecar);
            const auto state=pathVersion(target);
            const auto metadata=document(bytes,name);verifyBinding(metadata,state,true);
            if(metadata.contains("contentDigest") && metadata["contentDigest"]["contentVersion"]==state.digestToken()) {
                interrupted();
                if(pathVersion(d->asset(name,true)).token!=state.token || !d->indexed(location) ||
                   readDocument(d->metadata(name,true))!=bytes)fail("file changed during hash inspection");
                return bytes;
            }
        } else if(fs::exists(status) || fs::is_symlink(status)) {
            fail("unindexed metadata requires explicit verification");
        }
    }
    native::Device input(false);input.open(target,{.read=true,.noFollow=true});
    const auto before=nativeVersion(input.handle());
    if(pathVersion(target).token!=before.token)fail("file changed before hashing");
    const auto digest=native::sha256Stream(input,before.size,cancellation);
    interrupted();
    if(input.pos()<0 || std::uint64_t(input.pos())!=before.size || nativeVersion(input.handle()).token!=before.token ||
       pathVersion(target).token!=before.token)fail("file changed while hashing");
    std::lock_guard lock(d->mutex);d->writable();auto lease=writerLease(d->coordination);d->requireNoHostEdit(name);
    interrupted();
    if(d->replicaBinding(name))fail("replica hashing requires a coordinated authority contract");
    const auto current=d->asset(name,true),sidecar=d->metadata(name,true);
    const auto location=d->address(name);
    if(current!=target || nativeVersion(input.handle()).token!=before.token || pathVersion(current).token!=before.token)
        fail("file changed before hash publication");
    const auto status=fs::symlink_status(sidecar);
    if(fs::is_symlink(status) || (fs::exists(status) && !fs::is_regular_file(status)))fail("metadata path is redirected");
    const bool indexed=d->indexed(location);
    std::optional<std::string> previous;
    Json value;
    if(indexed) {
        if(!fs::is_regular_file(status))fail("metadata index and document disagree");
        previous=readDocument(sidecar);value=document(*previous,name);verifyBinding(value,before,true);
    } else {
        if(fs::exists(status))fail("unindexed metadata requires explicit verification");
        std::string generated;
        {Query key(d->db,"SELECT lower(hex(randomblob(16)))");
         if(!key.row())fail("cannot create a metadata identity");generated=key.string(0);}
        const Json metadata{{"title",""},{"description",""},{"keywords",Json::array()},
            {"rating",0},{"color","none"},{"fields",Json::object()},{"collections",Json::array()}};
        value={{"format","iiFileProvider.Metadata"},{"schema",1},{"fileKey","file-"+generated},
               {"path",name},{"revision",std::uint64_t(1)},{"nativeIdentity",before.identity},
               {"metadata",metadata},{"collections",Json::array()}};
    }
    const Json nextDigest{{"algorithm","sha256"},{"value",digest},{"contentVersion",before.digestToken()}};
    if(previous && value.contains("contentDigest") && value["contentDigest"]==nextDigest) return *previous;
    if(previous) {
        const auto version=value.at("revision").get<std::uint64_t>();
        if(version==std::numeric_limits<std::uint64_t>::max())fail("metadata revision exhausted");
        value["revision"]=version+1;
    }
    value["contentDigest"]=nextDigest;
    const auto bytes=value.dump();(void)document(bytes,name);
    bool published=false;
    try {
        Transaction transaction(d->db);
        if(previous) {native::File::update(sidecar,*previous,bytes);published=true;}
        else {native::File::create(sidecar,bytes);published=true;Query add(d->db,"INSERT INTO metadata_paths(path) VALUES(?)");add.bind(1,location);(void)add.row();}
        if(previous)d->recordHistory(name,*previous);
        d->recordHistory(name,bytes);
        interrupted();
        if(nativeVersion(input.handle()).token!=before.token || pathVersion(d->asset(name,true)).token!=before.token)
            fail("file changed during hash publication");
        transaction.commit();
    } catch (...) {
        if(published)try {
            if(previous)native::File::update(sidecar,bytes,*previous);
            else if(readDocument(sidecar)!=bytes || !native::File::remove(sidecar))fail("hash metadata rollback failed");
        } catch (...) {fail("hash metadata publication failed and requires reconciliation");}
        throw;
    }
    return bytes;
}
/// Read a stored digest only while its local owner and native state still
/// match; stale or not-yet-hashed metadata never asserts a current checksum.
std::optional<std::string> DirectoryMetadataIndex::currentHash(const std::string &name) const {
    std::lock_guard lock(d->mutex);d->checkRoot();d->requireNoHostEdit(name);
    if(!d->indexed(d->address(name))) {
        const auto target=d->metadata(name,false);
        const auto status=fs::symlink_status(target);
        if(fs::exists(status) || fs::is_symlink(status))fail("metadata index and document disagree");
        return {};
    }
    const auto target=d->metadata(name,true),asset=d->asset(name,true);
#ifdef _WIN32
    // A live attributes handle can postpone NTFS's final USN record until
    // after a concurrent presentation writer has observed its own stream.
    // Exclude that writer before opening either snapshot handle.
    native::SourceAccess access(asset);
    std::lock_guard sourceLock(access);
#endif
    const auto bytes=readDocument(target);
    const auto value=document(bytes,name);
    const auto state=pathVersion(asset);const auto replica=d->verify(name,value,bytes,state,true);
    if(!replica && (!value.contains("contentDigest") || value["contentDigest"]["contentVersion"]!=state.digestToken())) return {};
    const auto hash=replica?replica->at("assetHash").get<std::string>():value["contentDigest"]["value"].get<std::string>();
    if(pathVersion(d->asset(name,true)).token!=state.token || !d->indexed(d->address(name)) ||
       readDocument(d->metadata(name,true))!=bytes || !d->hostActive(name,false).empty())fail("file or metadata changed during hash inspection");
    return hash;
}
std::string DirectoryMetadataIndex::relocateAsset(const std::string &previous,const std::string &current,
                                                   const std::string &expected) {
    if(previous==current)fail("metadata move requires distinct paths");
    const auto original=document(expected,previous);
    std::lock_guard lock(d->mutex);d->writable();auto lease=writerLease(d->coordination);
    d->requireNoHostEdit(previous);d->requireNoHostEdit(current);
    if(d->replicaBinding(previous) || d->replicaBinding(current))fail("replica moves require a coordinated authority contract");
    const auto oldLocation=d->address(previous),newLocation=d->address(current);
    if(!d->indexed(oldLocation) || d->indexed(newLocation))fail("metadata move index conflict");
    const auto former=d->formerAsset(previous);
    const auto oldAsset=fs::symlink_status(former);
    if(fs::exists(oldAsset) || fs::is_symlink(oldAsset))fail("metadata move source still exists");
    auto oldPath=former;oldPath+=".iisacc.json";
    const auto newPath=d->metadata(current,true);
    const auto oldStatus=fs::symlink_status(oldPath),newStatus=fs::symlink_status(newPath);
    if(fs::is_symlink(oldStatus) || fs::is_symlink(newStatus))fail("metadata move is redirected");
    const bool atOld=fs::is_regular_file(oldStatus),atNew=fs::is_regular_file(newStatus);
    if(atOld==atNew || (fs::exists(oldStatus) && !atOld) || (fs::exists(newStatus) && !atNew))
        fail("metadata move source or destination conflicts");
    if(readDocument(atOld?oldPath:newPath)!=expected)fail("metadata move revision conflict");
    const auto observed=pathVersion(d->asset(current,true));verifyBinding(original,observed,true);
    const auto version=original.at("revision").get<std::uint64_t>();
    if(version==std::numeric_limits<std::uint64_t>::max())fail("metadata revision exhausted");
    auto updated=original;updated["path"]=current;updated["revision"]=version+1;
    // A rename changes native state. Recompute the digest lazily instead of
    // assuming no external content change occurred during the move.
    updated.erase("contentDigest");
    const auto bytes=updated.dump();(void)document(bytes,current);
    bool published=false,removedOld=false;
    try {
        Transaction transaction(d->db);
        if(atOld)native::File::create(newPath,bytes);
        else native::File::update(newPath,expected,bytes);
        published=true;
        d->moveHistory(previous,current,expected);
        d->recordHistory(current,bytes);
        Query update(d->db,"UPDATE metadata_paths SET path=? WHERE path=?");
        update.bind(1,newLocation);update.bind(2,oldLocation);(void)update.row();
        if(sqlite3_changes(d->db)!=1)fail("metadata move index changed");
        if(atOld) {
            if(readDocument(oldPath)!=expected || !native::File::remove(oldPath))fail("metadata move source changed");
            removedOld=true;
        }
        if(pathVersion(d->asset(current,true)).identity!=observed.identity)fail("asset changed during metadata move");
        transaction.commit();
    } catch (...) {
        if(published)try {
            if(removedOld)native::File::create(oldPath,expected);
            if(readDocument(newPath)!=bytes)fail("metadata move destination changed");
            if(atOld) {if(!native::File::remove(newPath))fail("cannot restore metadata move");}
            else native::File::update(newPath,bytes,expected);
        } catch (...) {fail("metadata move failed and requires reconciliation");}
        throw;
    }
    return bytes;
}
/// Recheck the indexed asset and read its local document through a no-follow handle.
std::optional<std::string> DirectoryMetadataIndex::read(const std::string &name) const {
    std::unique_lock lock(d->mutex); d->checkRoot();d->requireNoHostEdit(name);
    if(!d->indexed(d->address(name))) {
        const auto target=d->metadata(name,false);
        const auto state=fs::symlink_status(target);
        if(fs::exists(state) || fs::is_symlink(state))fail("metadata index and document disagree");
        return {};
    }
    const auto target=d->metadata(name,true);
    const auto bytes=readDocument(target); const auto value=document(bytes,name);
    if(value.contains("nativeIdentity") || d->replicaBinding(name)) {
        const auto asset=d->asset(name,true);const auto state=pathVersion(asset);
        bool pending=false;const auto replica=d->verify(name,value,bytes,state,false,&pending);
        if(pending) {
            // Preview attributes can change native ctime without changing the
            // payload. A valid preview is only a reason to recheck: it is not
            // authority to bind by path or hash, and is never trusted alone.
            // Release the index mutex while streaming potentially large files.
            lock.unlock();
            if(!replica || !native::Presentation::load(asset))fail("replica native state has no current preview");
            native::Device input(false);input.open(asset,{.read=true,.noFollow=true});
            const auto opened=nativeVersion(input.handle());
            if(opened.token!=state.token || pathVersion(asset).token!=state.token)
                fail("replica asset changed before revalidation");
            const auto hash=native::sha256Stream(input,opened.size,{});
            if(input.pos()<0 || std::uint64_t(input.pos())!=opened.size || hash!=replica->at("assetHash").get<std::string>()
               || nativeVersion(input.handle()).token!=state.token || pathVersion(asset).token!=state.token)
                fail("replica asset changed or failed revalidation");
            lock.lock();d->checkRoot();
            if(!d->indexed(d->address(name)) || d->asset(name,true)!=asset || pathVersion(asset).token!=state.token
               || nativeVersion(input.handle()).token!=state.token || readDocument(d->metadata(name,true))!=bytes
               || d->replicaBinding(name)!=replica || !d->hostActive(name,false).empty())
                fail("replica files changed before revalidation completed");
            d->rememberReplica(name,state,*replica);
        } else if(pathVersion(d->asset(name,true)).token!=state.token || readDocument(d->metadata(name,true))!=bytes ||
                  !d->hostActive(name,false).empty()) {
            fail("asset or metadata changed during read");
        }
    }
    d->requireNoHostEdit(name);
    return bytes;
}
bool DirectoryMetadataIndex::contains(const std::string &name) const {
    std::lock_guard lock(d->mutex);d->checkRoot();return d->indexed(d->address(name));
}
/// Return deterministic index addresses without loading document contents.
std::vector<std::string> DirectoryMetadataIndex::paths() const {
    std::lock_guard lock(d->mutex); d->checkRoot(); Query query(d->db,"SELECT path FROM metadata_paths ORDER BY path");
    std::vector<std::string> result; while(query.row())result.push_back(query.string(0)); return result;
}
DirectoryMetadataPage DirectoryMetadataIndex::pathsPage(const std::string &after,std::size_t limit) const {
    constexpr std::size_t maximumPage=1024;
    constexpr std::string_view suffix=".iisacc.json";
    if(!limit || limit>maximumPage)fail("metadata page size exceeds the permitted limit");
    if(!after.empty()) {
        if(!after.ends_with(suffix))fail("invalid metadata page cursor");
        (void)relative(after.substr(0,after.size()-suffix.size()));
    }
    std::lock_guard lock(d->mutex);d->checkRoot();
    Query query(d->db,"SELECT path FROM metadata_paths WHERE path>? ORDER BY path LIMIT ?");
    query.bind(1,after);query.bind(2,std::int64_t(limit+1));
    DirectoryMetadataPage result;
    while(query.row()) {
        if(result.paths.size()==limit) {result.next=result.paths.back();break;}
        result.paths.push_back(query.string(0));
    }
    return result;
}
std::vector<DirectoryMetadataRevision> DirectoryMetadataIndex::history(const std::string &name,
        std::uint64_t after,std::size_t limit) const {
    if(!limit || limit>1024 || after>std::uint64_t(std::numeric_limits<std::int64_t>::max()))
        fail("metadata history page exceeds the permitted limit");
    // read() verifies the current local or authenticated replica owner before
    // any historical document is exposed. It may release its own lock while
    // verifying a replica, so recheck the exact document after reacquiring it.
    const auto current=read(name);
    if(!current)return {};
    const auto value=document(*current,name);const auto key=value.at("fileKey").get<std::string>();
    const auto currentRevision=value.at("revision").get<std::uint64_t>();
    if(currentRevision>std::uint64_t(std::numeric_limits<std::int64_t>::max()))fail("metadata revision exceeds history range");
    std::lock_guard lock(d->mutex);d->checkRoot();d->requireNoHostEdit(name);
    if(!d->indexed(d->address(name)) || readDocument(d->metadata(name,true))!=*current)
        fail("metadata changed during history inspection");
    std::vector<DirectoryMetadataRevision> result;bool currentStored=false;
    if(d->historyAttached) {
        Query owner(d->db,"SELECT path FROM metadata_history.owners WHERE file_key=?");owner.bind(1,key);
        if(owner.row()) {
            if(owner.string(0)!=name || owner.row())fail("metadata history belongs to a different path");
            Query exact(d->db,"SELECT path,document FROM metadata_history.versions WHERE file_key=? AND revision=?");
            exact.bind(1,key);exact.bind(2,std::int64_t(currentRevision));
            if(exact.row()) {
                if(exact.string(0)!=name || exact.string(1)!=*current || exact.row())fail("current metadata conflicts with its history");
                currentStored=true;
            }
            Query entries(d->db,"SELECT revision,path,document FROM metadata_history.versions WHERE file_key=? AND revision>? ORDER BY revision LIMIT ?");
            entries.bind(1,key);entries.bind(2,std::int64_t(after));entries.bind(3,std::int64_t(limit));
            while(entries.row()) {
                const auto revision=entries.number(0);const auto oldPath=entries.string(1),bytes=entries.string(2);
                const auto old=document(bytes,oldPath);
                if(revision<=0 || old.at("fileKey").get<std::string>()!=key ||
                   old.at("revision").get<std::uint64_t>()!=std::uint64_t(revision) || std::uint64_t(revision)>currentRevision)
                    fail("metadata history contains an invalid revision");
                result.push_back({std::uint64_t(revision),oldPath,bytes});
            }
        }
    }
    // An index made by an earlier provider has no historical records. Its
    // current, verified document remains readable without inventing history.
    if(!currentStored && currentRevision>after && result.size()<limit)
        result.push_back({currentRevision,name,*current});
    if(readDocument(d->metadata(name,true))!=*current || !d->indexed(d->address(name)))
        fail("metadata changed during history inspection");
    return result;
}

DirectoryMetadataReconciliation DirectoryMetadataIndex::reconcileMissing(
        const std::vector<std::string> &roots,std::stop_token cancellation) {
    const auto interrupted=[&] {if(cancellation.stop_requested())fail("metadata reconciliation was cancelled");};
    interrupted();
    if(roots.empty() || roots.size()>64)fail("metadata reconciliation requires bounded explicit roots");
    std::vector<std::string> scopes=roots;
    std::sort(scopes.begin(),scopes.end());
    for(std::size_t i=0;i<scopes.size();++i) {
        (void)relative(scopes[i]);
        if(i && (scopes[i]==scopes[i-1] || scopes[i].starts_with(scopes[i-1]+"/")))
            fail("metadata reconciliation roots overlap");
    }
    const auto checkRoots=[&] {
        d->checkRoot();
        for(const auto &scope:scopes) {
            const auto directory=d->formerAsset(scope);
            std::error_code error;const auto state=fs::symlink_status(directory,error);
            if(error || fs::is_symlink(state) || !fs::is_directory(state) || fs::canonical(directory)!=directory)
                fail("metadata reconciliation root is unavailable or redirected");
        }
    };
    struct Candidate final {
        std::string name;
        std::optional<std::string> expected;
        std::string identity;
        std::vector<std::string> sidecars;
    };
    std::map<std::string,Candidate> candidates;
    constexpr std::string_view suffix=".iisacc.json";
    {
        std::lock_guard lock(d->mutex);d->writable();checkRoots();
        Query paths(d->db,"SELECT path FROM metadata_paths ORDER BY path");
        while(paths.row()) {
            interrupted();const auto address=paths.string(0);
            if(!address.ends_with(suffix))fail("metadata index contains an invalid address");
            const auto name=address.substr(0,address.size()-suffix.size());(void)relative(name);
            const bool selected=std::ranges::any_of(scopes,[&](const auto &scope){return name.starts_with(scope+"/");});
            if(!selected)continue;
            const auto source=d->formerAsset(name);
            std::error_code error;const auto state=fs::symlink_status(source,error);
            if(error && error!=std::errc::no_such_file_or_directory)fail(error.message());
            if(fs::is_symlink(state))fail("indexed asset is redirected");
            if(fs::exists(state))continue;
            d->requireNoHostEdit(name);
            if(d->replicaBinding(name))fail("replica metadata deletion requires a coordinated authority contract");
            Candidate candidate;candidate.name=name;
            if(d->historyAttached) {
                Query history(d->db,"SELECT v.document FROM metadata_history.owners o JOIN metadata_history.versions v ON v.file_key=o.file_key WHERE o.path=? ORDER BY v.revision DESC LIMIT 1");
                history.bind(1,name);
                if(history.row())candidate.expected=history.string(0);
            }
            auto sidecar=source;sidecar+=suffix;
            error.clear();const auto sidecarState=fs::symlink_status(sidecar,error);
            if(error && error!=std::errc::no_such_file_or_directory)fail(error.message());
            if(fs::is_symlink(sidecarState) || (fs::exists(sidecarState) && !fs::is_regular_file(sidecarState)))
                fail("missing asset metadata is redirected");
            if(fs::is_regular_file(sidecarState)) {
                const auto bytes=readDocument(sidecar);
                if(candidate.expected && *candidate.expected!=bytes)fail("missing asset metadata conflicts with its history");
                candidate.expected=bytes;
            }
            if(candidate.expected) {
                const auto value=document(*candidate.expected,name);
                if(!value.contains("nativeIdentity"))fail("missing asset owner has no native identity");
                candidate.identity=value.at("nativeIdentity").get<std::string>();
            }
            candidates.emplace(name,std::move(candidate));
        }
    }
    if(candidates.empty())return {};

    // Scan before making any removal. File identity is metadata obtained with
    // lstat/GetFileInformationByHandle; asset contents are never opened here.
    // An incomplete traversal cannot authorize a deletion.
    std::unordered_map<std::string,std::vector<std::string>> identities;
    std::size_t inspected=0;
    for(const auto &scope:scopes) {
        interrupted();
        for(fs::recursive_directory_iterator it(d->root/path(scope)),end;it!=end;++it) {
            interrupted();
            const auto state=it->symlink_status();
            if(fs::is_symlink(state)) {if(it->is_directory())it.disable_recursion_pending();continue;}
            if(fs::is_directory(state)) {
                const auto leaf=text(it->path().filename());
                if(leaf==".iisacc-file-provider" || leaf==".society-file-provider" ||
                   leaf==".society-runtime" || leaf==".society-sync" || it->path().extension()==".iiproject")
                    it.disable_recursion_pending();
                continue;
            }
            if(!fs::is_regular_file(state))continue;
            if(++inspected>250000)fail("metadata reconciliation inventory exceeds 250000 files");
            const auto relativeName=text(it->path().lexically_relative(d->root));
            if(relativeName.ends_with(suffix)) {
                const auto bytes=readDocument(it->path());
                Json value;
                try {value=Json::parse(bytes);} catch(const std::exception &) {continue;}
                if(!value.is_object() || !value.contains("path") || !value["path"].is_string())continue;
                const auto previous=value["path"].get<std::string>();
                const auto found=candidates.find(previous);if(found==candidates.end())continue;
                (void)document(bytes,previous);
                if(found->second.expected && *found->second.expected!=bytes)
                    fail("moved metadata conflicts with its retained history");
                found->second.expected=bytes;
                if(!value.contains("nativeIdentity"))fail("moved metadata has no native identity");
                found->second.identity=value["nativeIdentity"].get<std::string>();
                found->second.sidecars.push_back(relativeName.substr(0,relativeName.size()-suffix.size()));
                continue;
            }
            if(relativeName.ends_with(".iisacc-preview") || it->path().filename()==".iisacc-temporary.lock")continue;
            (void)relative(relativeName);
            identities[pathVersion(it->path()).identity].push_back(relativeName);
        }
    }
    {
        std::lock_guard lock(d->mutex);checkRoots();
    }
    struct Plan final {std::string name,destination;std::optional<std::string> expected;};
    std::vector<Plan> plans;
    for(const auto &[name,candidate]:candidates) {
        interrupted();
        if(!candidate.expected || candidate.identity.empty())
            fail("missing metadata lacks verified owner evidence");
        if(candidate.sidecars.size()>1)fail("missing metadata has ambiguous sidecars");
        const auto found=identities.find(candidate.identity);
        if(found!=identities.end() && found->second.size()!=1)fail("missing asset has an ambiguous native identity");
        if(found!=identities.end()) {
            const auto &destination=found->second.front();
            if(destination==name)fail("missing asset reappeared during reconciliation");
            if(!candidate.sidecars.empty() && candidate.sidecars.front()!=name && candidate.sidecars.front()!=destination)
                fail("moved metadata does not accompany its owner");
            plans.push_back({name,destination,candidate.expected});
        } else {
            if(!candidate.sidecars.empty() && candidate.sidecars.front()!=name)
                fail("metadata moved without a verified resident owner");
            plans.push_back({name,{},candidate.expected});
        }
    }
    DirectoryMetadataReconciliation result;
    for(const auto &plan:plans) {
        interrupted();
        if(!plan.destination.empty()) {
            (void)relocateAsset(plan.name,plan.destination,*plan.expected);++result.relocated;continue;
        }
        std::lock_guard lock(d->mutex);d->writable();auto lease=writerLease(d->coordination);
        interrupted();checkRoots();d->requireNoHostEdit(plan.name);
        if(d->replicaBinding(plan.name))fail("replica metadata deletion requires a coordinated authority contract");
        if(!d->indexed(d->address(plan.name)))fail("metadata index changed during reconciliation");
        const auto former=d->formerAsset(plan.name);
        std::error_code error;const auto assetState=fs::symlink_status(former,error);
        if(error && error!=std::errc::no_such_file_or_directory)fail(error.message());
        if(fs::exists(assetState) || fs::is_symlink(assetState))fail("missing asset reappeared before metadata removal");
        auto sidecar=former;sidecar+=suffix;
        error.clear();const auto sidecarState=fs::symlink_status(sidecar,error);
        if(error && error!=std::errc::no_such_file_or_directory)fail(error.message());
        if(fs::is_symlink(sidecarState) || (fs::exists(sidecarState) && !fs::is_regular_file(sidecarState)))
            fail("missing metadata is redirected");
        const bool present=fs::is_regular_file(sidecarState);
        if(present && readDocument(sidecar)!=*plan.expected)fail("missing metadata changed before removal");
        bool removed=false;
        try {
            Transaction transaction(d->db);
            if(present) {if(!native::File::remove(sidecar))fail("missing metadata could not be removed");removed=true;}
            Query erase(d->db,"DELETE FROM metadata_paths WHERE path=?");erase.bind(1,d->address(plan.name));(void)erase.row();
            if(sqlite3_changes(d->db)!=1)fail("metadata index changed during removal");
            d->forgetHistory(plan.name,*plan.expected);
            error.clear();const auto rechecked=fs::symlink_status(d->formerAsset(plan.name),error);
            if((error && error!=std::errc::no_such_file_or_directory) || fs::exists(rechecked) || fs::is_symlink(rechecked))
                fail("missing asset reappeared during metadata removal");
            interrupted();transaction.commit();
        } catch(...) {
            if(removed)try {native::File::create(sidecar,*plan.expected);}
            catch(...) {fail("metadata removal failed and requires reconciliation");}
            throw;
        }
        ++result.removed;
    }
    return result;
}
DirectoryAssetState DirectoryMetadataIndex::inspectAsset(const std::string &name) const {
    std::lock_guard lock(d->mutex);d->checkRoot();d->requireNoHostEdit(name);
    if(!d->indexed(d->address(name)))fail("asset metadata is not indexed");
    const auto before=readDocument(d->metadata(name,true));
    const auto metadata=document(before,name);
    const auto state=pathVersion(d->asset(name,true));
    // Inspection reports the current native identity and state only. A changed
    // replica may still need a complete payload recheck before its document,
    // digest, or ranges can be consumed; do not read bytes or cache trust here.
    bool pending=false;(void)d->verify(name,metadata,before,state,false,&pending);
    if(pathVersion(d->asset(name,true)).token!=state.token || !d->indexed(d->address(name)) ||
       readDocument(d->metadata(name,true))!=before || !d->hostActive(name,false).empty())fail("asset changed during inspection");
    return {state.identity,state.token,state.size};
}
DirectoryAssetState DirectoryMetadataIndex::inspectReplacement(const std::string &name,const std::string &expected) const {
    const auto original=document(expected,name);
    if (!original.contains("nativeIdentity")) fail("replacement requires an identity-bound prior document");
    std::lock_guard lock(d->mutex);d->checkRoot();
    d->requireNoHostEdit(name);
    if (d->replicaBinding(name)) fail("replica replacement requires a coordinated authority contract");
    if (!d->indexed(d->address(name)) || readDocument(d->metadata(name,true))!=expected)
        fail("replacement metadata changed before inspection");
    const auto state=pathVersion(d->asset(name,true));
    if (pathVersion(d->asset(name,true)).token!=state.token || readDocument(d->metadata(name,true))!=expected ||
        !d->hostActive(name,false).empty())
        fail("replacement changed during inspection");
    return {state.identity,state.token,state.size};
}
std::string DirectoryMetadataIndex::rebindReplacement(const std::string &name,const std::string &expected,
                                                       const DirectoryAssetState &candidate) {
    const auto original=document(expected,name);
    if (!original.contains("nativeIdentity") || candidate.identity.empty() || candidate.contentVersion.empty())
        fail("replacement requires verified prior and candidate states");
    std::lock_guard lock(d->mutex);d->writable();auto lease=writerLease(d->coordination);
    d->requireNoHostEdit(name);
    if (d->replicaBinding(name)) fail("replica replacement requires a coordinated authority contract");
    if (!d->indexed(d->address(name))) fail("replacement metadata is not indexed");
    const auto target=d->metadata(name,true);
    if (readDocument(target)!=expected) fail("replacement metadata revision conflict");
    const auto state=pathVersion(d->asset(name,true));
    if (state.identity!=candidate.identity || state.token!=candidate.contentVersion || state.size!=candidate.size)
        fail("replacement candidate changed before publication");
    const auto version=original.at("revision").get<std::uint64_t>();
    if (version==std::numeric_limits<std::uint64_t>::max()) fail("metadata revision exhausted");
    auto updated=original;updated["nativeIdentity"]=state.identity;updated["revision"]=version+1;
    updated.erase("contentDigest");const auto bytes=updated.dump();(void)document(bytes,name);
    bool published=false;
    try {
        Transaction transaction(d->db);
        native::File::update(target,expected,bytes);published=true;
        d->recordHistory(name,expected);d->recordHistory(name,bytes);
        if (pathVersion(d->asset(name,true)).token!=state.token || !d->indexed(d->address(name)))
            fail("replacement changed during metadata publication");
        transaction.commit();
    } catch (...) {
        if(published)try {native::File::update(target,bytes,expected);}
        catch (...) {fail("replacement metadata requires reconciliation");}
        throw;
    }
    return bytes;
}
DirectoryAssetRange DirectoryMetadataIndex::readAsset(const std::string &name,std::uint64_t offset,
                                                      std::size_t maximumBytes,const std::string &expected) const {
    constexpr std::size_t maximumRange=1024*1024;
    if(!maximumBytes || maximumBytes>maximumRange || offset>std::uint64_t(std::numeric_limits<std::int64_t>::max()))
        fail("asset range exceeds the permitted limit");
    std::lock_guard lock(d->mutex);d->checkRoot();d->requireNoHostEdit(name);
    if(!d->indexed(d->address(name)))fail("asset metadata is not indexed");
    const auto metadata=d->metadata(name,true);
    const auto metadataBefore=readDocument(metadata);
    const auto metadataValue=document(metadataBefore,name);
    const auto target=d->asset(name,true);
    if(!fs::is_regular_file(fs::symlink_status(target)))fail("asset is not a regular file");
    native::Device file(false);file.open(target,{.read=true,.noFollow=true});
    const auto before=nativeVersion(file.handle());
    (void)d->verify(name,metadataValue,metadataBefore,before);
    if(before.token!=pathVersion(target).token || (!expected.empty() && expected!=before.token) || offset>before.size)
        fail("asset identity, content version or range changed");
    DirectoryAssetRange result;
    result.offset=offset;result.size=before.size;result.identity=before.identity;result.contentVersion=before.token;
    result.bytes.resize(static_cast<std::size_t>(std::min<std::uint64_t>(maximumBytes,before.size-offset)));
    if(!file.seek(std::int64_t(offset)))fail("cannot seek to the requested asset range");
    std::size_t done=0;
    while(done<result.bytes.size()) {
        const auto count=file.read(reinterpret_cast<char *>(result.bytes.data()+done),std::int64_t(result.bytes.size()-done));
        if(count<=0 || std::uint64_t(count)>result.bytes.size()-done)fail("asset changed while reading");
        done+=static_cast<std::size_t>(count);
    }
    if(nativeVersion(file.handle()).token!=before.token || pathVersion(d->asset(name,true)).token!=before.token ||
       !d->indexed(d->address(name)) || readDocument(d->metadata(name,true))!=metadataBefore || !d->hostActive(name,false).empty())
        fail("asset changed while reading");
    result.eof=offset+result.bytes.size()==before.size;
    return result;
}
bool DirectoryMetadataIndex::erase(const std::string &name,const std::string &expected) {
    return eraseImpl(name,expected,false);
}
bool DirectoryMetadataIndex::prepareErasure(const std::string &name,const std::string &expected) {
    return eraseImpl(name,expected,true);
}
/// Remove matching metadata and its path while optionally retaining history for
/// a surrounding native operation. A failed publication restores the document.
bool DirectoryMetadataIndex::eraseImpl(const std::string &name,const std::string &expected,bool retainHistory) {
    (void)document(expected,name); std::lock_guard lock(d->mutex); d->writable(); auto lease=writerLease(d->coordination);
    d->requireNoHostEdit(name);
    if(d->replicaBinding(name))fail("replica metadata deletion requires a coordinated authority contract");
    const auto target=d->metadata(name,false);
    const auto location=d->address(name);
    const bool registered=d->indexed(location);
    const auto state=fs::symlink_status(target);
    if(!registered && !fs::exists(state))return false;
    if(!registered || fs::is_symlink(state) || !fs::is_regular_file(state))fail("metadata index and document disagree");
    if(readDocument(target)!=expected)fail("metadata revision conflict");
    bool removed=false;
    try {
        Transaction transaction(d->db);
        if(!native::File::remove(target))fail("metadata document was not removed"); removed=true;
        Query erase(d->db,"DELETE FROM metadata_paths WHERE path=?"); erase.bind(1,location); (void)erase.row();
        if(retainHistory)d->recordHistory(name,expected);
        else d->forgetHistory(name,expected);
        transaction.commit();
    } catch(...) {
        if(removed)try { native::File::create(target,expected); } catch(...) { fail("metadata removal failed and requires reconciliation"); }
        throw;
    }
    return true;
}

void DirectoryMetadataIndex::finalizeErasures(const std::vector<DirectoryMetadataErasure> &entries) {
    if(entries.size()>250000)fail("metadata erasure exceeds the permitted count");
    if(entries.empty())return;
    std::set<std::string> names;
    for(const auto &entry:entries) {
        (void)document(entry.expected,entry.asset);
        if(!names.insert(entry.asset).second)fail("metadata erasure contains duplicate assets");
    }
    std::lock_guard lock(d->mutex);d->writable();auto lease=writerLease(d->coordination);d->checkRoot();
    const auto missing=[&](const DirectoryMetadataErasure &entry) {
        d->requireNoHostEdit(entry.asset);
        if(d->replicaBinding(entry.asset))fail("replica metadata deletion requires a coordinated authority contract");
        if(d->indexed(d->address(entry.asset)))fail("metadata erasure is still indexed");
        const auto asset=d->formerAsset(entry.asset);auto sidecar=asset;sidecar+=".iisacc.json";
        for(const auto &path:{asset,sidecar}) {
            std::error_code error;const auto state=fs::symlink_status(path,error);
            if(error && error!=std::errc::no_such_file_or_directory)fail(error.message());
            if(fs::exists(state) || fs::is_symlink(state))fail("metadata erasure asset or document is still present");
        }
    };
    // Validate every owner and exact latest revision before deleting any one.
    for(const auto &entry:entries) {
        missing(entry);
        const auto value=document(entry.expected,entry.asset);
        const auto key=value.at("fileKey").get<std::string>();
        Query owner(d->db,"SELECT path FROM metadata_history.owners WHERE file_key=?");owner.bind(1,key);
        if(!owner.row()) {
            Query remaining(d->db,"SELECT 1 FROM metadata_history.versions WHERE file_key=? LIMIT 1");remaining.bind(1,key);
            if(remaining.row())fail("detached metadata history has no owner");
            continue; // An already finalized identical request is harmless.
        }
        if(owner.string(0)!=entry.asset || owner.row())fail("detached metadata belongs to another owner");
        Query latest(d->db,"SELECT path,document FROM metadata_history.versions WHERE file_key=? ORDER BY revision DESC LIMIT 1");
        latest.bind(1,key);
        if(!latest.row() || latest.string(0)!=entry.asset || latest.string(1)!=entry.expected)
            fail("detached metadata history changed before finalization");
    }
    Transaction transaction(d->db);
    for(const auto &entry:entries)d->forgetHistory(entry.asset,entry.expected);
    for(const auto &entry:entries)missing(entry);
    transaction.commit();
}
} // namespace iiFileProvider
