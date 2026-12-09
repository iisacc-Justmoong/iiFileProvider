#include "TestWorkspace.h"
#include "ObjectSource.h"
#include "ObjectStore.h"
#include <sqlite3.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>

using namespace iiFileProvider;
namespace fs=std::filesystem;

// Failures in this fixture are contract failures, not recoverable test skips.
void require(bool ok,const char *message) { if(!ok) throw std::runtime_error(message); }
template<class F> void rejects(F work) {
    bool rejected=false; try { work(); } catch(const std::exception &) { rejected=true; }
    require(rejected,"expected a guarded replacement to be rejected");
}
void write(const fs::path &path,const std::string &bytes) {
    std::ofstream out(path,std::ios::binary|std::ios::trunc); out<<bytes; require(bool(out),"fixture write");
}
std::string read(const fs::path &path) {
    std::ifstream in(path,std::ios::binary); return {std::istreambuf_iterator<char>(in),{}};
}
void sql(const fs::path &path,const char *statement) {
    sqlite3 *db=nullptr; const auto name=path.u8string();
    require(sqlite3_open(reinterpret_cast<const char *>(name.c_str()),&db)==SQLITE_OK,"fixture database");
    sqlite3_busy_timeout(db,5000); const auto code=sqlite3_exec(db,statement,nullptr,nullptr,nullptr);
    sqlite3_close(db); require(code==SQLITE_OK,"fixture SQL");
}
bool tableExists(const fs::path &path,const char *name) {
    sqlite3 *db=nullptr; const auto value=path.u8string();
    require(sqlite3_open_v2(reinterpret_cast<const char *>(value.c_str()),&db,SQLITE_OPEN_READONLY,nullptr)==SQLITE_OK,"read fixture database");
    sqlite3_stmt *query=nullptr;
    require(sqlite3_prepare_v2(db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name=?",-1,&query,nullptr)==SQLITE_OK,"fixture query");
    require(sqlite3_bind_text(query,1,name,-1,SQLITE_STATIC)==SQLITE_OK,"fixture binding");
    const auto found=sqlite3_step(query)==SQLITE_ROW; sqlite3_finalize(query); sqlite3_close(db); return found;
}
std::string scalarText(const fs::path &path,const char *statement) {
    sqlite3 *db=nullptr; const auto value=path.u8string();
    require(sqlite3_open_v2(reinterpret_cast<const char *>(value.c_str()),&db,SQLITE_OPEN_READONLY,nullptr)==SQLITE_OK,"read fixture scalar");
    sqlite3_stmt *query=nullptr;
    require(sqlite3_prepare_v2(db,statement,-1,&query,nullptr)==SQLITE_OK && sqlite3_step(query)==SQLITE_ROW,"fixture scalar query");
    require(sqlite3_column_type(query,0)==SQLITE_TEXT,"fixture scalar type");
    const auto *bytes=reinterpret_cast<const char *>(sqlite3_column_text(query,0));
    const std::string result(bytes,static_cast<std::size_t>(sqlite3_column_bytes(query,0)));
    sqlite3_finalize(query); sqlite3_close(db); return result;
}

int main() try {
    const auto root=provider_test::root(OBJECT_TEST_DIRECTORY)/("replacement-"+
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directory(root);
    const auto source=root/fs::path(u8"원본.txt"),replacement=root/fs::path(u8"교체.txt");
    write(source,"first original"); write(replacement,"replacement bytes");
    const auto package=root/"package",database=package/"objects.sqlite3";
    {
    ObjectStore store(package,"replacement-fixture",true);
    const auto session=store.beginSession({"local:test","writer","Writer"},"device","path replacement");
    RawMetadata oldMetadata; oldMetadata.originalName="original.txt"; oldMetadata.annotations.title="old classification";
    RawMetadata newMetadata; newMetadata.originalName="replacement.txt"; newMetadata.annotations.title="new classification";
    const auto original=store.importDocument(source,"files/report.txt",oldMetadata,session.key);
    const ObjectRevisionGuard guard{original.file.key,original.file.version,original.file.validationKey};
    auto expected=ObjectSource::inspect(replacement);
    require(store.replacements().empty() && !tableExists(database,"object_path_replacements"),
            "reading replacement history must not initialize an extension");
    { ObjectStore reader(package,"replacement-fixture",ObjectStore::Access::ReadOnly);
      require(reader.replacements().empty() && !tableExists(database,"object_path_replacements"),
              "read-only history on an older package does not create the extension"); }
    const auto beforeCount=store.count(true);
    const auto beforeJournal=store.journal().size();
    const auto intact=[&] {
        const auto live=store.lookupPath("files/report.txt");
        return live && live->key==guard.key && live->version==guard.version &&
            live->validationKey==guard.validationKey && store.count(true)==beforeCount && store.journal().size()==beforeJournal;
    };
    rejects([&] { auto stale=guard; ++stale.version; (void)store.replaceDocument(replacement,"files/report.txt",stale,expected,newMetadata,session.key); });
    rejects([&] { auto stale=guard; stale.validationKey="wrong"; (void)store.replaceDocument(replacement,"files/report.txt",stale,expected,newMetadata,session.key); });
    rejects([&] { (void)store.replaceDocument(replacement,"files/other.txt",guard,expected,newMetadata,session.key); });
    auto staleSource=expected; staleSource.stamp+="stale";
    rejects([&] { (void)store.replaceDocument(replacement,"files/report.txt",guard,staleSource,newMetadata,session.key); });
    ObjectWriteOptions spoofed; spoofed.sourceStamp="another source";
    rejects([&] { (void)store.replaceDocument(replacement,"files/report.txt",guard,expected,newMetadata,session.key,spoofed); });
    write(replacement,"changed after observation");
    rejects([&] { (void)store.replaceDocument(replacement,"files/report.txt",guard,expected,newMetadata,session.key); });
    write(replacement,"replacement bytes"); expected=ObjectSource::inspect(replacement);
    std::stop_source cancelled; cancelled.request_stop(); ObjectWriteOptions cancelledOptions;
    cancelledOptions.cancellation=cancelled.get_token();
    rejects([&] { (void)store.replaceDocument(replacement,"files/report.txt",guard,expected,newMetadata,session.key,cancelledOptions); });
    require(intact() && !tableExists(database,"object_path_replacements"),"invalid preconditions leave no events or partial objects");

    // A failure after the old tombstone and RAW preparation must roll back the
    // complete SQLite transaction, including the new relationship extension.
    sql(database,"CREATE TRIGGER injected_replacement_failure BEFORE INSERT ON revisions "
                 "WHEN NEW.operation='replace-in' BEGIN SELECT RAISE(ABORT,'fixture failure'); END;");
    rejects([&] { (void)store.replaceDocument(replacement,"files/report.txt",guard,expected,newMetadata,session.key); });
    require(intact() && !tableExists(database,"object_path_replacements"),"publication failure rolls back both occupants and evidence");
    sql(database,"DROP TRIGGER injected_replacement_failure;");

    const auto result=store.replaceDocument(replacement,"files/report.txt",guard,expected,newMetadata,session.key);
    require(result.previous.deleted && result.previous.key==guard.key && result.previous.version==guard.version+1,
            "the previous identity is retained as a tombstone");
    require(result.replacement.file.key!=guard.key && result.replacement.file.path=="files/report.txt" &&
            result.replacement.file.version==1 && !result.replacement.file.deleted,"the new occupant has a distinct live identity");
    require(store.lookupPath("files/report.txt")->key==result.replacement.file.key &&
            store.original(guard.key).metadata==oldMetadata && store.original(result.replacement.file.key).metadata==newMetadata,
            "both originals and their distinct metadata remain available");
    store.extract(guard.key,guard.version,root/"old-restored.txt");
    store.extract(result.replacement.file.key,1,root/"new-restored.txt");
    require(read(root/"old-restored.txt")=="first original" && read(root/"new-restored.txt")=="replacement bytes" &&
            read(source)=="first original" && read(replacement)=="replacement bytes","both historical payloads and source files survive");
    require(store.validateReplacement(result.event.sequence,true),"replacement evidence and both payloads validate");
    const auto events=store.replacements(0,1);
    require(events.size()==1 && events[0].sequence==result.event.sequence && events[0].previousKey==guard.key &&
            events[0].replacementKey==result.replacement.file.key && events[0].path=="files/report.txt" &&
            store.replacements(events[0].sequence,1).empty(),"replacement events are bounded and cursor ordered");
    const auto bySuccessor=store.replacementFor(result.replacement.file.key);
    require(bySuccessor && bySuccessor->sequence==result.event.sequence && !store.replacementFor(guard.key),
            "a successor can find its verified path event without scanning the entire journal");
    { ObjectStore reader(package,"replacement-fixture",ObjectStore::Access::ReadOnly);
      require(reader.validateReplacement(result.event.sequence,true) && reader.replacements().size()==1,"read-only history survives reopening");
      rejects([&] { (void)reader.replaceDocument(replacement,"files/report.txt",guard,expected,newMetadata,session.key); }); }
    rejects([&] { (void)store.replaceDocument(replacement,"files/report.txt",guard,expected,newMetadata,session.key); });

    // Concurrent guarded writers cannot publish two successors for one head.
    write(source,"replacement bytes"); const auto same=ObjectSource::inspect(source);
    const auto current=result.replacement.file;
    const ObjectRevisionGuard next{current.key,current.version,current.validationKey};
    sql(database,"CREATE TRIGGER injected_event_tamper AFTER UPDATE OF validation_key ON object_path_replacements "
                 "WHEN NEW.sequence>1 BEGIN UPDATE object_path_replacements SET path='files/changed-by-trigger' WHERE sequence=NEW.sequence; END;");
    rejects([&] { (void)store.replaceDocument(source,"files/report.txt",next,same,newMetadata,session.key); });
    require(store.lookupPath("files/report.txt")->key==current.key && store.replacements().size()==1,
            "modified event evidence must roll back both path occupants");
    sql(database,"DROP TRIGGER injected_event_tamper;");
    ObjectStore competitor(package,"replacement-fixture");
    const auto competingSession=competitor.beginSession({"local:test","rival","Rival"},"device-2","replacement race");
    const auto attempt=[&](ObjectStore &owner,const std::string &work) {
        try { (void)owner.replaceDocument(source,"files/report.txt",next,same,newMetadata,work); return true; }
        catch(const std::exception &) { return false; }
    };
    auto one=std::async(std::launch::async,[&] { return attempt(store,session.key); });
    auto two=std::async(std::launch::async,[&] { return attempt(competitor,competingSession.key); });
    require(int(one.get())+int(two.get())==1,"only one concurrent successor may commit");
    const auto latest=store.lookupPath("files/report.txt");
    require(latest && latest->key!=current.key && latest->sha256==current.sha256,
            "equal bytes never merge independent path occupants");
    require(store.replacements().size()==2 && store.validateReplacement(result.event.sequence,true),
            "the first event and both historical payloads remain verifiable after another replacement");

    // A later missing original makes byte recovery unverifiable, but does not
    // erase the separately recorded fact that these paths changed occupants.
    const auto oldRaw=store.original(guard.key).record;
    (void)store.erase(oldRaw.key,oldRaw.version,session.key);
    require(store.validateReplacement(result.event.sequence,false) && store.replacements().size()==2 &&
            !store.validateReplacement(result.event.sequence,true),"missing bytes do not invent or erase event evidence");
    sql(database,"UPDATE object_path_replacements SET path='files/tampered.txt' WHERE sequence=1;");
    require(!store.validateReplacement(result.event.sequence,false),"tampered evidence is not accepted");
    rejects([&] { (void)store.replacements(); });
    rejects([&] { (void)store.replacementFor(result.replacement.file.key); });
    }
    {
        const auto unknown=root/"unknown-extension";
        ObjectStore foreign(unknown,"foreign-fixture",true);
        const auto work=foreign.beginSession({"local:test","writer","Writer"},"device","foreign table");
        RawMetadata metadata; metadata.originalName="source.txt";
        const auto original=foreign.importDocument(source,"files/foreign.txt",metadata,work.key);
        sql(unknown/"objects.sqlite3","CREATE TABLE object_path_replacements(note TEXT); INSERT INTO object_path_replacements VALUES('preserve');");
        const ObjectRevisionGuard expectedOld{original.file.key,original.file.version,original.file.validationKey};
        const auto currentSource=ObjectSource::inspect(replacement);
        rejects([&] { (void)foreign.replacements(); });
        rejects([&] { (void)foreign.replaceDocument(replacement,"files/foreign.txt",expectedOld,currentSource,metadata,work.key); });
        require(foreign.lookupPath("files/foreign.txt")->key==original.file.key && foreign.history(original.file.key).size()==1 &&
                scalarText(unknown/"objects.sqlite3","SELECT note FROM object_path_replacements")=="preserve",
                "an unrelated extension is preserved without modifying objects");
    }
    fs::remove_all(root); std::cout<<"Atomic object replacement contract passed\n"; return 0;
} catch(const std::exception &error) { std::cerr<<error.what()<<'\n'; return 1; }
