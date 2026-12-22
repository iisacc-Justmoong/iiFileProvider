#include "TestWorkspace.h"
#include "LegacyMetadataArchive.h"
#include "ObjectStore.h"
#include <sqlite3.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>

using namespace iiFileProvider;
namespace fs=std::filesystem;
namespace {
void require(bool value,const char *message) {if(!value)throw std::runtime_error(message);}
template<class F> void rejects(F &&action) {
    bool rejected=false;try {action();} catch(const std::exception &) {rejected=true;}
    require(rejected,"unsafe legacy projection must be rejected");
}
using Connection=std::unique_ptr<sqlite3,decltype(&sqlite3_close_v2)>;
Connection open(const fs::path &path,int flags) {
    sqlite3 *raw=nullptr;const auto name=path.u8string();
    const auto status=sqlite3_open_v2(reinterpret_cast<const char *>(name.c_str()),&raw,flags,nullptr);
    Connection result(raw,sqlite3_close_v2);require(status==SQLITE_OK,"fixture database unavailable");return result;
}
void sql(sqlite3 *db,const char *statement) {
    char *message=nullptr;const auto status=sqlite3_exec(db,statement,nullptr,nullptr,&message);
    const std::string error=message?message:"fixture SQL failed";sqlite3_free(message);
    if(status!=SQLITE_OK)throw std::runtime_error(error);
}
long long count(sqlite3 *db,const char *statement) {
    sqlite3_stmt *raw=nullptr;require(sqlite3_prepare_v2(db,statement,-1,&raw,nullptr)==SQLITE_OK,"fixture query failed");
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> query(raw,sqlite3_finalize);
    require(sqlite3_step(raw)==SQLITE_ROW,"fixture query returned no row");return sqlite3_column_int64(raw,0);
}
std::string bytes(const fs::path &path) {
    std::ifstream file(path,std::ios::binary);require(bool(file),"fixture file unavailable");
    return {std::istreambuf_iterator<char>(file),std::istreambuf_iterator<char>()};
}
}

int main() try {
    const auto root=provider_test::root(OBJECT_TEST_DIRECTORY)/("legacy-metadata-archive-"+
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    require(fs::create_directory(root),"fixture directory unavailable");
    const std::string marker="PAYLOAD-MUST-NEVER-APPEAR-IN-METADATA-97e2d0c9";
    {std::ofstream out(root/"payload",std::ios::binary);out<<marker;require(bool(out),"fixture payload unavailable");}
    {
        ObjectStore writer(root/"legacy","archive-test",ObjectStore::Access::Create,0);
        const auto session=writer.beginSession({"local:test","editor","Editor"},"fixture","history");
        RawMetadata raw;raw.originalName="payload";
        const auto imported=writer.importDocument(root/"payload","Files/document.txt",raw,session.key);
        (void)writer.reviseFile(imported.file.key,root/"payload",imported.file.version,session.key);
    }
    const auto legacy=root/"legacy/objects.sqlite3", archive=root/"history.sqlite3";
    {
        auto db=open(legacy,SQLITE_OPEN_READWRITE);
        sql(db.get(),"CREATE TABLE metadata_types(value BLOB); INSERT INTO metadata_types VALUES(1),(1.5),('1'),(NULL);");
    }
    const auto report=LegacyMetadataArchive::create(legacy,archive,"archive-test","root");
    require(report.tables>=5 && report.rows>=5 && report.chunks>=1,"projection omitted records");
    require(bytes(archive).find(marker)==std::string::npos,"metadata archive retained the source bytes");
    {
        auto projected=open(archive,SQLITE_OPEN_READONLY);
        require(count(projected.get(),"SELECT count(*) FROM archive_manifest WHERE format='iiFileProvider.LegacyMetadata' AND source_label='root' AND container_key='archive-test'")==1,"archive provenance missing");
        require(count(projected.get(),"SELECT count(*) FROM record_revisions WHERE path='Files/document.txt'")==2,"file revision metadata missing");
        require(count(projected.get(),"SELECT count(*) FROM record_chunks WHERE size>0")==static_cast<long long>(report.chunks),"chunk metadata missing");
        require(count(projected.get(),"SELECT count(*) FROM pragma_table_info('record_chunks') WHERE name='data'")==0,"payload column retained");
        require(count(projected.get(),"SELECT count(*) FROM archive_schema WHERE type='table' AND name='objects'")==1,"legacy schema missing");
        auto original=open(legacy,SQLITE_OPEN_READONLY);
        require(count(projected.get(),"SELECT count(*) FROM archive_schema WHERE sql IS NULL") ==
                count(original.get(),"SELECT count(*) FROM sqlite_master WHERE sql IS NULL"),"nullable schema SQL changed");
        require(count(projected.get(),"SELECT count(*) FROM record_metadata_types WHERE typeof(value)='integer'")==1 &&
                count(projected.get(),"SELECT count(*) FROM record_metadata_types WHERE typeof(value)='real'")==1 &&
                count(projected.get(),"SELECT count(*) FROM record_metadata_types WHERE typeof(value)='text'")==1 &&
                count(projected.get(),"SELECT count(*) FROM record_metadata_types WHERE typeof(value)='null'")==1,
                "metadata value storage classes changed");
    }
    rejects([&]{(void)LegacyMetadataArchive::create(legacy,archive,"archive-test","root");});
    require(bytes(archive).find(marker)==std::string::npos,"existing archive changed");
    rejects([&]{(void)LegacyMetadataArchive::create(legacy,root/"wrong.sqlite3","wrong-owner","root");});
    {
        auto db=open(legacy,SQLITE_OPEN_READWRITE);
        sql(db.get(),"CREATE TABLE unrecognized_binary(payload BLOB); INSERT INTO unrecognized_binary VALUES(X'001122');");
    }
    rejects([&]{(void)LegacyMetadataArchive::create(legacy,root/"unknown.sqlite3","archive-test","root");});
    {
        auto db=open(legacy,SQLITE_OPEN_READWRITE);
        sql(db.get(),"DROP TABLE unrecognized_binary; CREATE TABLE generated_extension(value TEXT, secret BLOB GENERATED ALWAYS AS (X'001122') VIRTUAL); INSERT INTO generated_extension(value) VALUES('metadata');");
    }
    rejects([&]{(void)LegacyMetadataArchive::create(legacy,root/"generated.sqlite3","archive-test","root");});
    {
        auto db=open(legacy,SQLITE_OPEN_READWRITE);
        sql(db.get(),"DROP TABLE generated_extension; UPDATE chunks SET sha256=X'001122' WHERE rowid=(SELECT min(rowid) FROM chunks);");
    }
    rejects([&]{(void)LegacyMetadataArchive::create(legacy,root/"binary-key.sqlite3","archive-test","root");});
    {
        std::ofstream wal(legacy.string()+"-wal",std::ios::binary);wal<<"uncheckpointed";
    }
    rejects([&]{(void)LegacyMetadataArchive::create(legacy,root/"unsafe.sqlite3","archive-test","root");});
    require(bytes(legacy.string()+"-wal")=="uncheckpointed","source journal was modified");
    fs::remove_all(root);
    std::cout<<"legacy metadata projection contract passed\n";return 0;
} catch(const std::exception &failure) {std::cerr<<failure.what()<<'\n';return 1;}
