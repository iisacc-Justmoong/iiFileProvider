#include "DirectoryMetadataIndex.h"
#include "TemporaryLease.h"
#include <iiFileProviderNative.h>
#include <iiFileProviderNativeDevice.h>
#include <nlohmann/json.hpp>
#include <sqlite3.h>
#include <algorithm>
#include <chrono>
#include <limits>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string_view>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#else
#include <sys/stat.h>
#endif

namespace iiFileProvider {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
constexpr int applicationId = 0x4949444d; // IIDM: path-only directory metadata index.
constexpr std::size_t maximumDocumentBytes = 256 * 1024;

/// Raise a bounded, implementation-owned error rather than exposing SQLite handles.
[[noreturn]] void fail(const std::string &message) { throw std::runtime_error("directory metadata: " + message); }
/// Convert a filesystem path to the UTF-8 representation stored in SQLite.
std::string text(const fs::path &path) { const auto value=path.generic_u8string(); return {reinterpret_cast<const char *>(value.data()),value.size()}; }
/// Decode a UTF-8 path without using the process's current locale.
fs::path path(const std::string &value) { return fs::path(std::u8string(value.begin(),value.end())); }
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
std::string readDocument(const fs::path &target) {
    const auto state=fs::symlink_status(target);
    if(fs::is_symlink(state) || !fs::is_regular_file(state))fail("metadata document is unavailable or redirected");
    native::Device input(false); input.open(target,{.read=true,.noFollow=true});
    const auto length=input.size();
    if(length<0 || static_cast<std::uint64_t>(length)>maximumDocumentBytes)fail("metadata document exceeds the permitted size");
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
/// Snapshot the identity and state of an already opened native file handle.
/// These values detect ordinary replacements and writes; they are not hashes.
struct NativeVersion final { std::string identity,token; std::uint64_t size=0; };
#ifdef _WIN32
NativeVersion nativeVersion(HANDLE handle) {
    BY_HANDLE_FILE_INFORMATION info{};
    if(handle==INVALID_HANDLE_VALUE || !GetFileInformationByHandle(handle,&info) ||
       (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))) fail("native file identity is unavailable");
    const auto size=(std::uint64_t(info.nFileSizeHigh)<<32)|info.nFileSizeLow;
    const auto modified=(std::uint64_t(info.ftLastWriteTime.dwHighDateTime)<<32)|info.ftLastWriteTime.dwLowDateTime;
    const auto identity=std::to_string(info.dwVolumeSerialNumber)+":"+std::to_string(info.nFileIndexHigh)+":"+std::to_string(info.nFileIndexLow);
    return {identity,identity+":"+std::to_string(size)+":"+std::to_string(modified),size};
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
    int flags=access==Access::ReadOnly?SQLITE_OPEN_READONLY:SQLITE_OPEN_READWRITE;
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
    if(access==Access::ReadOnly)execute(d->db,"PRAGMA query_only=ON");
    else execute(d->db,"PRAGMA synchronous=FULL; PRAGMA secure_delete=ON");
}
DirectoryMetadataIndex::~DirectoryMetadataIndex()=default;

/// Publish or compare-and-replace one document before committing its path.
void DirectoryMetadataIndex::put(const std::string &name,const std::string &bytes,const std::optional<std::string> &expected) {
    const auto next=document(bytes,name); std::lock_guard lock(d->mutex); d->writable(); auto lease=writerLease(d->coordination);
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
    const auto asset=d->asset(name,true),target=d->metadata(name,true);
    const auto location=d->address(name);
    const auto observed=pathVersion(asset);
    const auto status=fs::symlink_status(target);
    if(d->indexed(location)) {
        if(fs::is_symlink(status) || !fs::is_regular_file(status))fail("metadata index and document disagree");
        const auto bytes=readDocument(target);const auto value=document(bytes,name);
        verifyBinding(value,observed,true);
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
/// Stream the selected original and publish only its hash and metadata. The
/// writer lease is acquired after hashing so a large file does not block other
/// metadata owners; both the opened handle and path are revalidated before commit.
std::string DirectoryMetadataIndex::indexAsset(const std::string &name,std::stop_token cancellation) {
    const auto interrupted=[&] { if(cancellation.stop_requested())fail("file hashing was cancelled"); };
    interrupted();
    fs::path target;
    {
        std::lock_guard lock(d->mutex);d->writable();
        target=d->asset(name,true);
        const auto sidecar=d->metadata(name,true);
        const auto status=fs::symlink_status(sidecar);
        const auto location=d->address(name);
        if(d->indexed(location)) {
            if(fs::is_symlink(status) || !fs::is_regular_file(status))fail("metadata index and document disagree");
            const auto bytes=readDocument(sidecar);
            const auto state=pathVersion(target);
            const auto metadata=document(bytes,name);verifyBinding(metadata,state,true);
            if(metadata.contains("contentDigest") && metadata["contentDigest"]["contentVersion"]==state.token) {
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
    std::lock_guard lock(d->mutex);d->writable();auto lease=writerLease(d->coordination);
    interrupted();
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
    const Json nextDigest{{"algorithm","sha256"},{"value",digest},{"contentVersion",before.token}};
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
    std::lock_guard lock(d->mutex);d->checkRoot();
    if(!d->indexed(d->address(name))) {
        const auto target=d->metadata(name,false);
        const auto status=fs::symlink_status(target);
        if(fs::exists(status) || fs::is_symlink(status))fail("metadata index and document disagree");
        return {};
    }
    const auto target=d->metadata(name,true),asset=d->asset(name,true);
    const auto bytes=readDocument(target);
    const auto value=document(bytes,name);
    const auto state=pathVersion(asset);verifyBinding(value,state,true);
    if(!value.contains("contentDigest") || value["contentDigest"]["contentVersion"]!=state.token) return {};
    const auto hash=value["contentDigest"]["value"].get<std::string>();
    if(pathVersion(d->asset(name,true)).token!=state.token || !d->indexed(d->address(name)) ||
       readDocument(d->metadata(name,true))!=bytes)fail("file or metadata changed during hash inspection");
    return hash;
}
std::string DirectoryMetadataIndex::relocateAsset(const std::string &previous,const std::string &current,
                                                   const std::string &expected) {
    if(previous==current)fail("metadata move requires distinct paths");
    const auto original=document(expected,previous);
    std::lock_guard lock(d->mutex);d->writable();auto lease=writerLease(d->coordination);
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
    std::lock_guard lock(d->mutex); d->checkRoot();
    if(!d->indexed(d->address(name))) {
        const auto target=d->metadata(name,false);
        const auto state=fs::symlink_status(target);
        if(fs::exists(state) || fs::is_symlink(state))fail("metadata index and document disagree");
        return {};
    }
    const auto target=d->metadata(name,true);
    const auto bytes=readDocument(target); const auto value=document(bytes,name);
    if(value.contains("nativeIdentity"))verifyBinding(value,pathVersion(d->asset(name,true)));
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
DirectoryAssetState DirectoryMetadataIndex::inspectAsset(const std::string &name) const {
    std::lock_guard lock(d->mutex);d->checkRoot();
    if(!d->indexed(d->address(name)))fail("asset metadata is not indexed");
    const auto before=readDocument(d->metadata(name,true));
    const auto metadata=document(before,name);
    const auto state=pathVersion(d->asset(name,true));
    verifyBinding(metadata,state);
    if(pathVersion(d->asset(name,true)).token!=state.token || !d->indexed(d->address(name)) ||
       readDocument(d->metadata(name,true))!=before)fail("asset changed during inspection");
    return {state.identity,state.token,state.size};
}
DirectoryAssetState DirectoryMetadataIndex::inspectReplacement(const std::string &name,const std::string &expected) const {
    const auto original=document(expected,name);
    if (!original.contains("nativeIdentity")) fail("replacement requires an identity-bound prior document");
    std::lock_guard lock(d->mutex);d->checkRoot();
    if (!d->indexed(d->address(name)) || readDocument(d->metadata(name,true))!=expected)
        fail("replacement metadata changed before inspection");
    const auto state=pathVersion(d->asset(name,true));
    if (pathVersion(d->asset(name,true)).token!=state.token || readDocument(d->metadata(name,true))!=expected)
        fail("replacement changed during inspection");
    return {state.identity,state.token,state.size};
}
std::string DirectoryMetadataIndex::rebindReplacement(const std::string &name,const std::string &expected,
                                                       const DirectoryAssetState &candidate) {
    const auto original=document(expected,name);
    if (!original.contains("nativeIdentity") || candidate.identity.empty() || candidate.contentVersion.empty())
        fail("replacement requires verified prior and candidate states");
    std::lock_guard lock(d->mutex);d->writable();auto lease=writerLease(d->coordination);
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
    native::File::update(target,expected,bytes);
    try {
        if (pathVersion(d->asset(name,true)).token!=state.token || !d->indexed(d->address(name)))
            fail("replacement changed during metadata publication");
    } catch (...) {
        try {native::File::update(target,bytes,expected);}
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
    std::lock_guard lock(d->mutex);d->checkRoot();
    if(!d->indexed(d->address(name)))fail("asset metadata is not indexed");
    const auto metadata=d->metadata(name,true);
    const auto metadataBefore=readDocument(metadata);
    const auto metadataValue=document(metadataBefore,name);
    const auto target=d->asset(name,true);
    if(!fs::is_regular_file(fs::symlink_status(target)))fail("asset is not a regular file");
    native::Device file(false);file.open(target,{.read=true,.noFollow=true});
    const auto before=nativeVersion(file.handle());
    verifyBinding(metadataValue,before);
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
       !d->indexed(d->address(name)) || readDocument(d->metadata(name,true))!=metadataBefore)
        fail("asset changed while reading");
    result.eof=offset+result.bytes.size()==before.size;
    return result;
}
/// Remove matching metadata and its index entry while retaining the native asset.
bool DirectoryMetadataIndex::erase(const std::string &name,const std::string &expected) {
    (void)document(expected,name); std::lock_guard lock(d->mutex); d->writable(); auto lease=writerLease(d->coordination);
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
        transaction.commit();
    } catch(...) {
        if(removed)try { native::File::create(target,expected); } catch(...) { fail("metadata removal failed and requires reconciliation"); }
        throw;
    }
    return true;
}
} // namespace iiFileProvider
