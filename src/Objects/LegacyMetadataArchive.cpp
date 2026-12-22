#include "LegacyMetadataArchive.h"
#include "ObjectSqlite_p.h"
#include <sqlite3.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <share.h>
#include <sys/stat.h>
#endif

namespace iiFileProvider {
namespace {
namespace fs=std::filesystem;
using storage_detail::Query;
using storage_detail::Transaction;
using storage_detail::check;
using storage_detail::execute;
using storage_detail::fail;
using storage_detail::scalar;
constexpr int objectApplicationId=0x534f424a;
constexpr int archiveApplicationId=0x534d4554;

/// Encode a native path as UTF-8 for SQLite without interpreting shell syntax.
std::string pathText(const fs::path &path) {
    const auto value=path.generic_u8string();
    return {reinterpret_cast<const char *>(value.data()),value.size()};
}

/// SQLite URI parameters must never reinterpret a filename as an option.
std::string readOnlyUri(const fs::path &path) {
    constexpr char digits[]="0123456789ABCDEF";
    std::string result="file:";
    for(const unsigned char c:pathText(path)) {
        if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='/'||c==':'||c=='-'||c=='_'||c=='.'||c=='~')
            result.push_back(char(c));
        else {result.push_back('%');result.push_back(digits[c>>4]);result.push_back(digits[c&15]);}
    }
    return result+"?mode=ro&immutable=1";
}

/// Quote source-owned SQLite identifiers instead of interpreting them as SQL.
std::string identifier(const std::string &name) {
    if(name.empty() || name.size()>512 || name.find('\0')!=std::string::npos)fail("invalid legacy table name");
    std::string result="\"";
    for(const auto c:name) {if(c=='\"')result+='\"';result+=c;}
    return result+'\"';
}

/// Reserve a destination without replacing a pre-existing user file.
FILE *exclusiveFile(const fs::path &path) {
#ifdef _WIN32
    int fd=-1;
    if(_wsopen_s(&fd,path.c_str(),_O_WRONLY|_O_CREAT|_O_EXCL|_O_BINARY,_SH_DENYRW,_S_IREAD|_S_IWRITE)!=0)return nullptr;
    FILE *file=_wfdopen(fd,L"wb");if(!file)_close(fd);return file;
#else
    return std::fopen(path.c_str(),"wbx");
#endif
}

/// Legacy SQLite sidecars are not silently checkpointed or followed.
void requireEmptyWal(const fs::path &source) {
    for(const auto *suffix:{"-wal","-shm","-journal"}) {
        auto sidecar=source;sidecar+=suffix;
        std::error_code error;const auto status=fs::symlink_status(sidecar,error);
        if(error && error!=std::errc::no_such_file_or_directory)fail(error.message());
        if(fs::is_symlink(status) || (fs::exists(status) && !fs::is_regular_file(status)))fail("legacy SQLite sidecar is redirected");
        if(std::string_view(suffix)!="-shm" && fs::is_regular_file(status) && fs::file_size(sidecar)!=0)
            fail("legacy SQLite journal is not empty");
    }
}

/// Check the type of every non-payload value before allowing projection.
void rejectBlobs(sqlite3 *db,const std::string &table,const std::vector<std::string> &columns) {
    if(columns.empty())fail("legacy table has no visible columns");
    std::string sql="SELECT 1 FROM legacy."+identifier(table)+" WHERE ";
    for(std::size_t i=0;i<columns.size();++i) {
        if(i)sql+=" OR ";sql+="typeof("+identifier(columns[i])+")='blob'";
    }
    sql+=" LIMIT 1";Query query(db,sql);
    if(query.row())fail("legacy metadata table contains an unsupported blob");
}
}

LegacyMetadataArchiveResult LegacyMetadataArchive::create(const fs::path &source,const fs::path &destination,
        const std::string &container,const std::string &label,std::stop_token stop) {
    const auto interrupted=[&] {if(stop.stop_requested())fail("legacy metadata projection cancelled");};
    interrupted();
    if(container.empty() || container.size()>4096 || container.find('\0')!=std::string::npos ||
       label.empty() || label.size()>1024 || label.find('\0')!=std::string::npos)
        fail("legacy metadata projection requires an owner and source label");
    if(!source.is_absolute() || source.lexically_normal()!=source || !destination.is_absolute() ||
       destination.lexically_normal()!=destination || destination.filename().empty())fail("legacy metadata paths must be direct absolute paths");
    const auto sourceState=fs::symlink_status(source);
    if(fs::is_symlink(sourceState) || !fs::is_regular_file(sourceState) || fs::canonical(source)!=source || fs::hard_link_count(source)!=1)
        fail("legacy metadata source is unavailable, redirected or shared");
    if(fs::canonical(destination.parent_path())!=destination.parent_path())fail("legacy metadata destination parent is redirected");
    if(fs::exists(fs::symlink_status(destination)) || fs::is_symlink(fs::symlink_status(destination)))
        fail("legacy metadata destination already exists");
    for(const auto *suffix:{"-wal","-shm","-journal"}) {
        auto sidecar=destination;sidecar+=suffix;
        const auto state=fs::symlink_status(sidecar);
        if(fs::exists(state) || fs::is_symlink(state))fail("legacy metadata destination sidecar already exists");
    }
    requireEmptyWal(source);
    const auto originalSize=fs::file_size(source);
    const auto originalTime=fs::last_write_time(source);
    FILE *reserved=exclusiveFile(destination);
    if(!reserved)fail("cannot reserve legacy metadata destination");
    if(std::fclose(reserved)!=0)fail("cannot close legacy metadata destination");
    fs::permissions(destination,fs::perms::owner_read|fs::perms::owner_write,fs::perm_options::replace);
    sqlite3 *raw=nullptr;
    int flags=SQLITE_OPEN_READWRITE|SQLITE_OPEN_FULLMUTEX|SQLITE_OPEN_URI;
#ifdef SQLITE_OPEN_NOFOLLOW
    flags|=SQLITE_OPEN_NOFOLLOW;
#endif
    const auto opened=sqlite3_open_v2(pathText(destination).c_str(),&raw,flags,nullptr);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close_v2)> db(raw,sqlite3_close_v2);
    if(opened!=SQLITE_OK)fail(raw?sqlite3_errmsg(raw):sqlite3_errstr(opened));
    sqlite3_progress_handler(db.get(),4096,[](void *value)->int {
        return static_cast<std::stop_token *>(value)->stop_requested()?1:0;
    },&stop);
    execute(db.get(),"PRAGMA trusted_schema=OFF; PRAGMA temp_store=MEMORY; PRAGMA synchronous=FULL;");
    {Query attach(db.get(),"ATTACH DATABASE ? AS legacy");attach.bind(1,readOnlyUri(source));attach.done();}
    if(scalar(db.get(),"PRAGMA legacy.application_id")!=objectApplicationId || scalar(db.get(),"PRAGMA legacy.user_version")!=5)
        fail("unsupported legacy object database format");
    {Query owner(db.get(),"SELECT container_key FROM legacy.store");
     if(!owner.row() || owner.text(0)!=container || owner.row())fail("legacy object database owner does not match");}
    std::vector<std::pair<std::string,std::string>> tables;
    {Query list(db.get(),"SELECT name,coalesce(sql,'') FROM legacy.sqlite_master WHERE type='table' ORDER BY name");
     while(list.row()) {const auto name=list.text(0),sql=list.text(1);
        if(name.size()>512 || sql.empty() || tables.size()>=256)fail("unsupported legacy table schema");
        auto upper=sql;std::transform(upper.begin(),upper.end(),upper.begin(),[](unsigned char c){return char(std::toupper(c));});
        if(upper.starts_with("CREATE VIRTUAL TABLE"))fail("legacy virtual tables require explicit migration");
        tables.emplace_back(name,upper.find("WITHOUT ROWID")!=std::string::npos?"without":"rowid");
     }}
    if(std::ranges::none_of(tables,[](const auto &table){return table.first=="chunks";}))fail("legacy chunks table is unavailable");
    LegacyMetadataArchiveResult result;
    Transaction transaction(db.get(),false);
    execute(db.get(),"CREATE TABLE archive_manifest(format TEXT NOT NULL,version INTEGER NOT NULL,container_key TEXT NOT NULL,source_label TEXT NOT NULL);"
                     "CREATE TABLE archive_schema(type TEXT NOT NULL,name TEXT NOT NULL,table_name TEXT NOT NULL,sql TEXT);");
    {Query schema(db.get(),"INSERT INTO archive_schema SELECT type,name,tbl_name,sql FROM legacy.sqlite_master ORDER BY type,name");schema.done();}
    if(scalar(db.get(),"SELECT count(*) FROM (SELECT type,name,tbl_name,sql FROM legacy.sqlite_master EXCEPT SELECT type,name,table_name,sql FROM archive_schema)") ||
       scalar(db.get(),"SELECT count(*) FROM (SELECT type,name,table_name,sql FROM archive_schema EXCEPT SELECT type,name,tbl_name,sql FROM legacy.sqlite_master)"))
        fail("legacy schema projection differs from its source");
    for(const auto &[name,kind]:tables) {
        interrupted();const auto old=identifier(name),projected=identifier("record_"+name);
        std::vector<std::string> columns;
        {Query columnsQuery(db.get(),"SELECT name,hidden FROM pragma_table_xinfo(?, 'legacy') ORDER BY cid");columnsQuery.bind(1,name);
         while(columnsQuery.row()) {const auto column=columnsQuery.text(0);
            // SELECT * includes generated columns, which table_info omits.
            // Their expressions may expose binary content outside chunks, so
            // unknown hidden/generated schema cannot be projected safely.
            if(columnsQuery.number(1)!=0)fail("legacy generated or hidden columns require explicit migration");
            if(column=="_legacy_rowid" || column=="rowid" || column=="_rowid_" || column=="oid")fail("legacy row identity is ambiguous");
            columns.push_back(column);if(columns.size()>256)fail("legacy table has too many columns");
         }}
        if(name=="chunks") {
            if(kind!="rowid" || columns!=std::vector<std::string>{"sha256","data"})fail("unsupported legacy chunks schema");
            Query hashes(db.get(),"SELECT 1 FROM legacy.chunks WHERE typeof(sha256)!='text' LIMIT 1");
            if(hashes.row())fail("legacy chunk identifiers must be text");
            execute(db.get(),("CREATE TABLE "+projected+" AS SELECT rowid AS _legacy_rowid,sha256,length(data) AS size FROM legacy."+old).c_str());
        } else {
            rejectBlobs(db.get(),name,columns);
            const auto rowid=kind=="rowid"?"rowid AS _legacy_rowid, ":"";
            execute(db.get(),("CREATE TABLE "+projected+" AS SELECT "+rowid+"* FROM legacy."+old).c_str());
        }
        const auto count=scalar(db.get(),("SELECT count(*) FROM legacy."+old).c_str());
        if(count<0 || scalar(db.get(),("SELECT count(*) FROM "+projected).c_str())!=count)fail("legacy metadata row count changed");
        std::string sourceColumns=kind=="rowid"?"rowid, ":"";
        std::string targetColumns=kind=="rowid"?"_legacy_rowid, ":"";
        if(name=="chunks") {sourceColumns+="sha256,length(data)";targetColumns+="sha256,size";result.chunks=std::uint64_t(count);}
        else {for(std::size_t i=0;i<columns.size();++i) {
            if(i) {sourceColumns+=',';targetColumns+=',';}
            const auto column=identifier(columns[i]);
            // SQLite considers integer 1 and real 1.0 equal in EXCEPT. Check
            // the storage class as well as the value so projection cannot
            // silently change a legacy field's representation.
            sourceColumns+=column+",typeof("+column+")";
            targetColumns+=column+",typeof("+column+")";
        }}
        const auto left="SELECT "+sourceColumns+" FROM legacy."+old;
        const auto right="SELECT "+targetColumns+" FROM "+projected;
        if(scalar(db.get(),("SELECT count(*) FROM ("+left+" EXCEPT "+right+")").c_str()) ||
           scalar(db.get(),("SELECT count(*) FROM ("+right+" EXCEPT "+left+")").c_str()))
            fail("legacy metadata projection differs from its source");
        ++result.tables;result.rows+=std::uint64_t(count);
    }
    execute(db.get(),"CREATE INDEX archive_object_paths ON record_objects(path);"
                     "CREATE INDEX archive_revision_keys ON record_revisions(object_key,version);");
    {Query record(db.get(),"INSERT INTO archive_manifest VALUES('iiFileProvider.LegacyMetadata',1,?,?)");
     record.bind(1,container);record.bind(2,label);record.done();}
    execute(db.get(),"PRAGMA application_id=0x534d4554; PRAGMA user_version=1;");
    interrupted();requireEmptyWal(source);
    if(fs::file_size(source)!=originalSize || fs::last_write_time(source)!=originalTime)fail("legacy database changed during projection");
    transaction.commit();
    if(scalar(db.get(),"PRAGMA application_id")!=archiveApplicationId)fail("legacy metadata archive identity was not published");
    return result;
}
} // namespace iiFileProvider
