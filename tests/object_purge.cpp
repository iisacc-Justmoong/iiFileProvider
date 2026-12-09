#include "TestWorkspace.h"
#include "ObjectStore.h"
#include "OntologyFileSystem.h"
#include <sqlite3.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs=std::filesystem;
using namespace iiFileProvider;

/// Treat any failed invariant as a failed isolated contract test.
static void require(bool ok,const char *message) { if(!ok)throw std::runtime_error(message); }
/// Confirm the tested operation refuses an invalid or cancelled request.
template<class F> static void rejects(F action) {
    bool rejected=false;try { action(); } catch(const std::exception &) { rejected=true; }
    require(rejected,"invalid purge was accepted");
}
/// Count stored payload blocks without reading their bytes.
static int chunks(const fs::path &directory) {
    sqlite3 *db=nullptr;
    const auto native=(directory/"objects.sqlite3").generic_u8string();
    const std::string database(reinterpret_cast<const char *>(native.data()),native.size());
    require(sqlite3_open_v2(database.c_str(),&db,SQLITE_OPEN_READONLY,nullptr)==SQLITE_OK,"open fixture database");
    sqlite3_stmt *query=nullptr;
    require(sqlite3_prepare_v2(db,"SELECT count(*) FROM chunks",-1,&query,nullptr)==SQLITE_OK,"prepare chunk count");
    require(sqlite3_step(query)==SQLITE_ROW,"read chunk count");
    const auto value=sqlite3_column_int(query,0);sqlite3_finalize(query);sqlite3_close(db);return value;
}
/// Purge one historical document while retaining a second document's data.
int main() try {
    const auto root=provider_test::root(OBJECT_TEST_DIRECTORY)/
        ("purge-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directory(root);
    {std::ofstream file(root/"a");file<<"shared original bytes";}
    {std::ofstream file(root/"b");file<<"shared original bytes";}
    {
    ObjectStore store(root/"objects","purge-fixture",true);
    const auto session=store.beginSession({"local:test","owner","Owner"},"device","purge test");
    const auto first=store.importDocument(root/"a","deleted/a",{"a"},session.key);
    const auto second=store.importDocument(root/"b","files/b",{"b"},session.key);
    {std::ofstream file(root/"a");file<<"unique revised bytes";}
    const auto revised=store.reviseFile(first.file.key,root/"a",1,session.key);
    require(chunks(root/"objects")==2,"fixture does not contain shared and unique blocks");
    OntologyFileSystem graph(store);
    graph.apply({OntologyClass{"Asset","Asset","",{}},
        OntologyProperty{"link","Link",OntologyValueKind::Resource,"Asset","Asset"},
        OntologyEntity{"note","Note","unrelated text mentioning file:"+first.file.key},
        OntologyTypeAssignment{OntologyResource::file(first.file.key),"Asset"},
        OntologyTypeAssignment{OntologyResource::file(second.file.key),"Asset"},
        OntologyDirectory{"Saved/Selected","Selected",{"Asset",true,{{"link",OntologyValue::resource(OntologyResource::file(first.file.key))}}}}},0,session.key);
    rejects([&]{store.purgeDocument(first.file.key,revised.version);});
    const auto erased=store.erase(first.file.key,revised.version,session.key);
    rejects([&]{store.purgeDocument(first.file.key,erased.version-1);});
    std::stop_source stopped;stopped.request_stop();
    rejects([&]{store.purgeDocument(first.file.key,erased.version,stopped.get_token());});
    rejects([&]{store.purgeDocument(first.file.key,erased.version);});
    require(store.lookup(first.file.key).has_value() && chunks(root/"objects")==2,"rejected purge changed history");
    graph.apply({OntologyRemoveDirectory{"Saved/Selected"}},graph.revision(),session.key);
    store.purgeDocument(first.file.key,erased.version);
    require(!store.lookup(first.file.key) && !store.lookup(first.original.record.key),"purge retained a document or original");
    require(store.journal({.objectKey=first.file.key}).empty(),"purge retained the selected journal");
    require(store.lookup(second.file.key).has_value() && store.validate(second.file.key,1,true),"purge damaged another document");
    require(store.original(second.file.key).record.sha256==second.original.record.sha256 && chunks(root/"objects")==1,
            "purge removed shared content or retained unshared content");
    require(graph.queryFiles({"Asset"}).files.size()==1,"purge did not preserve the unrelated ontology resource");
    bool unrelatedJournal=false;
    for(const auto &entry:graph.journal()) if(entry.operation=="entity" && entry.subject=="entity:note") unrelatedJournal=true;
    require(unrelatedJournal,"purge removed unrelated journal text containing a file identifier");
    require(fs::exists(root/"a") && fs::exists(root/"b"),"object purge removed a native source");
    store.endSession(session.key);
    }
    fs::remove_all(root);
    std::cout<<"Guarded purge preserves unrelated shared content and history\n";
    return 0;
} catch(const std::exception &error) {
    std::cerr<<error.what()<<'\n';return 1;
}
