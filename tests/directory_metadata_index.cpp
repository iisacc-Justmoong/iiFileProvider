#include "DirectoryMetadataIndex.h"
#include "FileCatalog.h"
#ifdef _WIN32
#include <iiFileProviderPresentation.h>
#endif
#include "TestWorkspace.h"
#include <sqlite3.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stop_token>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
using iiFileProvider::DirectoryMetadataIndex;

/// Report a violated storage contract without leaving a false-success result.
void check(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
/// Require a rejected operation; these tests use isolated fixtures only.
template<class F> void rejects(F work) { bool rejected=false; try { work(); } catch (const std::exception &) { rejected=true; } check(rejected,"operation should have failed"); }
/// Write a native fixture without using the metadata implementation under test.
void writeFile(const fs::path &path, const std::string &value) { std::ofstream file(path,std::ios::binary); file<<value; check(bool(file),"fixture write failed"); }
/// Read a complete small fixture to verify exact preservation.
std::string readFile(const fs::path &path) { std::ifstream file(path,std::ios::binary); return {std::istreambuf_iterator<char>(file),{}}; }

int main(int argc,char **argv) try {
    const auto base=provider_test::root(argc>1?fs::path(argv[1]):fs::current_path());
    const auto root=base/("directory-metadata-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root/"nested");
    writeFile(root/"nested/one.txt","resident bytes");
    writeFile(root/"nested/two.txt","other bytes");
    const std::string first=R"({"format":"iiFileProvider.Metadata","schema":1,"fileKey":"file-11111111111111111111111111111111","path":"nested/one.txt","revision":1,"metadata":{"title":"private classification"},"collections":[]})";
    const std::string second=R"({"format":"iiFileProvider.Metadata","schema":1,"fileKey":"file-11111111111111111111111111111111","path":"nested/one.txt","revision":2,"metadata":{"title":"updated classification"},"collections":[]})";
    const std::string thirdA=R"({"format":"iiFileProvider.Metadata","schema":1,"fileKey":"file-11111111111111111111111111111111","path":"nested/one.txt","revision":3,"metadata":{"title":"writer A"},"collections":[]})";
    const std::string thirdB=R"({"format":"iiFileProvider.Metadata","schema":1,"fileKey":"file-11111111111111111111111111111111","path":"nested/one.txt","revision":3,"metadata":{"title":"writer B"},"collections":[]})";
    const std::string orphan=R"({"format":"iiFileProvider.Metadata","schema":1,"fileKey":"file-22222222222222222222222222222222","path":"nested/two.txt","revision":1,"metadata":{},"collections":[]})";
    const auto sidecar=root/"nested/one.txt.iisacc.json";
    const auto database=root/".iisacc-file-provider/metadata-paths.sqlite3";
    {
        DirectoryMetadataIndex index(root,DirectoryMetadataIndex::Access::Create);
        index.put("nested/one.txt",first);
        check(index.contains("nested/one.txt") && !index.contains("nested/two.txt"),"address-only lookup returned the wrong owner");
        check(readFile(sidecar)==first,"metadata is not stored alongside its asset");
        check(index.read("nested/one.txt")==first,"metadata did not round trip");
        check(index.paths()==std::vector<std::string>{"nested/one.txt.iisacc.json"},"index does not contain the metadata address");
#ifndef _WIN32
        const auto saved=root/"nested/owned-metadata.tmp";
        fs::rename(sidecar,saved);fs::create_symlink(root/"nested/two.txt",sidecar);
        rejects([&]{(void)index.read("nested/one.txt");});
        fs::remove(sidecar);fs::rename(saved,sidecar);
        check(readFile(sidecar)==first && readFile(root/"nested/two.txt")=="other bytes","redirected metadata changed another file");
#endif
        index.put("nested/one.txt",first);
        rejects([&]{index.put("nested/one.txt",first,std::string("stale"));});
        rejects([&]{index.put("nested/two.txt",R"({"format":"iiFileProvider.Metadata","schema":1,"fileKey":"x","path":"nested/two.txt","revision":1,"metadata":{},"collections":[]})");});
        rejects([&]{index.put("nested/one.txt",second);});
        rejects([&]{index.put("nested/one.txt",second,std::string("stale"));});
        check(readFile(sidecar)==first,"conflicting update overwrote metadata");
        index.put("nested/one.txt",second,first);
        check(index.read("nested/one.txt")==second,"guarded metadata update failed");
        rejects([&]{index.put("nested/one.txt",R"({"format":"iiFileProvider.Metadata","format":"iiFileProvider.Metadata","schema":1,"fileKey":"x","path":"nested/one.txt","revision":3,"metadata":{},"collections":[]})",second);});
        rejects([&]{index.put("../outside",first);});
        rejects([&]{index.put("nested/two.txt",first);});
        check(readFile(root/"nested/one.txt")=="resident bytes" && readFile(root/"nested/two.txt")=="other bytes","metadata operation changed payloads");
    }
    {
        sqlite3 *db=nullptr; const auto name=database.u8string();
        check(sqlite3_open_v2(reinterpret_cast<const char *>(name.c_str()),&db,SQLITE_OPEN_READONLY,nullptr)==SQLITE_OK,"index open failed");
        sqlite3_stmt *q=nullptr;
        check(sqlite3_prepare_v2(db,"SELECT name,type FROM pragma_table_info('metadata_paths')",-1,&q,nullptr)==SQLITE_OK,"schema query failed");
        check(sqlite3_step(q)==SQLITE_ROW && std::string(reinterpret_cast<const char *>(sqlite3_column_text(q,0)))=="path" &&
              std::string(reinterpret_cast<const char *>(sqlite3_column_text(q,1)))=="TEXT" && sqlite3_step(q)==SQLITE_DONE,"SQLite stores fields other than metadata addresses");
        sqlite3_finalize(q);
        check(sqlite3_prepare_v2(db,"SELECT path FROM metadata_paths",-1,&q,nullptr)==SQLITE_OK && sqlite3_step(q)==SQLITE_ROW,"path query failed");
        check(std::string(reinterpret_cast<const char *>(sqlite3_column_text(q,0)))=="nested/one.txt.iisacc.json" && sqlite3_step(q)==SQLITE_DONE,"SQLite contains an unexpected value");
        sqlite3_finalize(q);sqlite3_close(db);
    }
    {
        DirectoryMetadataIndex reader(root,DirectoryMetadataIndex::Access::ReadOnly);
        check(reader.read("nested/one.txt")==second,"reader did not find local metadata");
        rejects([&]{reader.erase("nested/one.txt",second);});
    }
    std::string finalDocument;
    {
        DirectoryMetadataIndex a(root,DirectoryMetadataIndex::Access::ReadWrite),b(root,DirectoryMetadataIndex::Access::ReadWrite);
        const auto attempt=[&](DirectoryMetadataIndex &index,const std::string &next) {
            try { index.put("nested/one.txt",next,second); return true; } catch(const std::exception &) { return false; }
        };
        auto one=std::async(std::launch::async,[&]{return attempt(a,thirdA);});
        auto two=std::async(std::launch::async,[&]{return attempt(b,thirdB);});
        check(int(one.get())+int(two.get())==1,"concurrent metadata writers did not enforce the expected revision");
        finalDocument=*a.read("nested/one.txt");
        check(finalDocument==thirdA || finalDocument==thirdB,"concurrent update published unexpected metadata");
    }
    {
        DirectoryMetadataIndex index(root,DirectoryMetadataIndex::Access::ReadWrite);
        rejects([&]{index.erase("nested/one.txt",first);});
        check(index.erase("nested/one.txt",finalDocument),"guarded metadata removal failed");
        check(!fs::exists(sidecar) && index.paths().empty() && fs::exists(root/"nested/one.txt"),"metadata deletion affected payload or left index entries");
        check(!index.erase("nested/one.txt",finalDocument),"repeated removal was not idempotent");
        writeFile(root/"nested/two.txt.iisacc.json",orphan);
        rejects([&]{(void)index.read("nested/two.txt");});
        rejects([&]{(void)index.observeAsset("nested/two.txt");});
        rejects([&]{(void)index.currentHash("nested/two.txt");});
        rejects([&]{(void)index.indexAsset("nested/two.txt");});
        check(readFile(root/"nested/two.txt.iisacc.json")==orphan,"unindexed metadata was modified");
        fs::remove(root/"nested/two.txt.iisacc.json");
        index.put("nested/two.txt",orphan);
        rejects([&]{(void)index.indexAsset("nested/two.txt");});
        check(index.read("nested/two.txt")==orphan,"hashing adopted unbound legacy metadata");
        check(index.erase("nested/two.txt",orphan),"unbound fixture cleanup failed");
    }
    // A legacy catalog document must survive an explicit, non-destructive
    // copy into the new adjacent-document index without losing its old copy.
    {
        const auto section=root/"migration/section",vault=root/"migration/vault";
        fs::create_directories(section); writeFile(section/"asset.txt","legacy asset");
        std::string document,oldKey;
        {
            iiFileProvider::FileCatalog catalog(section,iiFileProvider::FileCatalog::Access::Create,vault);
            iiFileProvider::FileMetadata metadata; metadata.title="preserved legacy title";
            const auto item=catalog.registerFile("asset.txt",metadata);
            check(item.metadataWritten,"legacy catalog fixture was not published");
            oldKey=item.file.key; document=catalog.metadataDocument(oldKey);
        }
        DirectoryMetadataIndex index(section,DirectoryMetadataIndex::Access::Create);
        index.put("asset.txt",document);
        check(index.read("asset.txt")==document,"legacy metadata could not be indexed beside its file");
        check(!iiFileProvider::FileCatalog::classificationDocument(section/"asset.txt").empty(),"new metadata is unreadable by the existing catalog");
        check(fs::exists(vault/"asset.txt.iisacc.json"),"migration removed the legacy metadata");
        check(index.erase("asset.txt",document),"fixture metadata removal failed");
        check(readFile(section/"asset.txt")=="legacy asset","fixture migration changed the asset");
    }
    // An explicitly replaced file can retain its metadata only when the
    // caller presents both the old document and the exact observed new state.
    {
        const auto asset=root/"nested/replaced.txt",replacement=root/"nested/replacement.tmp";
        writeFile(asset,"old bytes");
        DirectoryMetadataIndex index(root,DirectoryMetadataIndex::Access::ReadWrite);
        const auto old=index.observeAsset("nested/replaced.txt");
        const auto original=index.inspectAsset("nested/replaced.txt");
        writeFile(replacement,"new bytes"); fs::remove(asset);fs::rename(replacement,asset);
        rejects([&]{(void)index.read("nested/replaced.txt");});
        const auto candidate=index.inspectReplacement("nested/replaced.txt",old);
        check(candidate.identity!=original.identity,"fixture replacement retained native identity");
        auto stale=candidate; stale.contentVersion+="changed";
        rejects([&]{(void)index.rebindReplacement("nested/replaced.txt",old,stale);});
        rejects([&]{(void)index.rebindReplacement("nested/replaced.txt",old+" ",candidate);});
        const auto updated=index.rebindReplacement("nested/replaced.txt",old,candidate);
        check(index.read("nested/replaced.txt")==updated && index.inspectAsset("nested/replaced.txt").identity==candidate.identity,
              "guarded replacement lost metadata ownership");
        check(index.erase("nested/replaced.txt",updated),"replacement fixture cleanup failed");
    }
    // An application project package is a single asset; its internals must
    // not become separately indexed documents.
    {
        const auto project=root/"nested/Project.iiproject";
        fs::create_directory(project); writeFile(project/"manifest.json","{}");
        fs::create_directory(root/"nested/Broken.iiproject");
        const std::string metadata=R"({"format":"iiFileProvider.Metadata","schema":1,"fileKey":"file-33333333333333333333333333333333","path":"nested/Project.iiproject","revision":1,"metadata":{},"collections":[]})";
        const std::string internal=R"({"format":"iiFileProvider.Metadata","schema":1,"fileKey":"file-44444444444444444444444444444444","path":"nested/Project.iiproject/manifest.json","revision":1,"metadata":{},"collections":[]})";
        DirectoryMetadataIndex index(root,DirectoryMetadataIndex::Access::ReadWrite);
        rejects([&]{index.put("nested/Broken.iiproject",R"({"format":"iiFileProvider.Metadata","schema":1,"fileKey":"file-55555555555555555555555555555555","path":"nested/Broken.iiproject","revision":1,"metadata":{},"collections":[]})");});
        index.put("nested/Project.iiproject",metadata);
        check(index.read("nested/Project.iiproject")==metadata,"project package metadata did not round trip");
        rejects([&]{index.put("nested/Project.iiproject/manifest.json",internal);});
        check(index.erase("nested/Project.iiproject",metadata),"project metadata removal failed");
        check(readFile(project/"manifest.json")=="{}","project package contents were changed");
    }
    // Startup and event handlers can request small pages and file byte ranges;
    // the index remains path-only and a changed file invalidates an old token.
    {
        writeFile(root/"nested/lazy-a.txt","0123456789");
        writeFile(root/"nested/lazy-b.txt","second");
        const std::string a=R"({"format":"iiFileProvider.Metadata","schema":1,"fileKey":"file-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","path":"nested/lazy-a.txt","revision":1,"metadata":{},"collections":[]})";
        const std::string b=R"({"format":"iiFileProvider.Metadata","schema":1,"fileKey":"file-bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb","path":"nested/lazy-b.txt","revision":1,"metadata":{},"collections":[]})";
        DirectoryMetadataIndex index(root,DirectoryMetadataIndex::Access::ReadWrite);
        index.put("nested/lazy-a.txt",a); index.put("nested/lazy-b.txt",b);
        const auto companion=root/"nested/lazy-a.txt.iisacc.json",held=root/"nested/held-metadata.tmp";
        fs::rename(companion,held);
        check(index.pathsPage({},1).paths==std::vector<std::string>{"nested/lazy-a.txt.iisacc.json"},
              "listing addresses unexpectedly loaded metadata documents");
        rejects([&]{(void)index.readAsset("nested/lazy-a.txt",0,1);});
        fs::rename(held,companion);
        const auto first=index.pathsPage({},1);
        check(first.paths==std::vector<std::string>{"nested/lazy-a.txt.iisacc.json"} && first.next.has_value(),"first lazy page is incorrect");
        const auto second=index.pathsPage(*first.next,1);
        check(second.paths==std::vector<std::string>{"nested/lazy-b.txt.iisacc.json"} && !second.next,"last lazy page is incorrect");
        rejects([&]{(void)index.pathsPage({},0);});
        rejects([&]{(void)index.pathsPage("../outside.iisacc.json",1);});
        const auto state=index.inspectAsset("nested/lazy-a.txt");
        check(!state.identity.empty() && !state.contentVersion.empty() && state.size==10,
              "metadata-only asset inspection is incorrect");
        const auto chunk=index.readAsset("nested/lazy-a.txt",2,4);
        check(std::string(reinterpret_cast<const char *>(chunk.bytes.data()),chunk.bytes.size())=="2345" &&
              chunk.offset==2 && chunk.size==10 && !chunk.eof && chunk.contentVersion==state.contentVersion &&
              chunk.identity==state.identity,"lazy file range is incorrect");
        const auto tail=index.readAsset("nested/lazy-a.txt",6,8,chunk.contentVersion);
        check(std::string(reinterpret_cast<const char *>(tail.bytes.data()),tail.bytes.size())=="6789" && tail.eof,
              "lazy file continuation is incorrect");
        rejects([&]{(void)index.readAsset("nested/lazy-a.txt",0,0);});
        rejects([&]{(void)index.readAsset("nested/lazy-a.txt",0,1024*1024+1);});
        rejects([&]{(void)index.readAsset("nested/two.txt",0,1);});
        rejects([&]{(void)index.readAsset("nested/lazy-a.txt",11,1);});
        writeFile(root/"nested/lazy-a.txt","changed bytes!");
        rejects([&]{(void)index.readAsset("nested/lazy-a.txt",0,4,chunk.contentVersion);});
        const auto modified=index.inspectAsset("nested/lazy-a.txt");
        check(modified.identity==state.identity && modified.contentVersion!=state.contentVersion,
              "in-place content change lost the file identity or retained an obsolete version");
        const auto changed=index.readAsset("nested/lazy-a.txt",0,7);
        check(std::string(reinterpret_cast<const char *>(changed.bytes.data()),changed.bytes.size())=="changed" &&
              changed.contentVersion!=chunk.contentVersion,"lazy reader did not observe the current file");
        check(index.erase("nested/lazy-a.txt",a) && index.erase("nested/lazy-b.txt",b),"lazy fixture metadata was not removed");
    }
    // A selected file gains only adjacent metadata and a path; a different
    // file at the same path must never inherit that document automatically.
    {
        const auto path=root/"nested/selected.txt",held=root/"nested/selected-held.txt";
        writeFile(path,"initial content");
        DirectoryMetadataIndex index(root,DirectoryMetadataIndex::Access::ReadWrite);
        check(index.paths().empty(),"unselected file was indexed eagerly");
        const auto first=index.observeAsset("nested/selected.txt");
        const auto state=index.inspectAsset("nested/selected.txt");
        check(first.find(state.identity)!=std::string::npos && index.read("nested/selected.txt")==first,
              "selected asset metadata is not bound to its native identity");
        check(index.observeAsset("nested/selected.txt")==first,"repeat observation rewrote metadata");
        writeFile(path,"changed content");
        check(index.observeAsset("nested/selected.txt")==first && index.inspectAsset("nested/selected.txt").identity==state.identity,
              "in-place edit did not retain metadata ownership");
        fs::rename(path,held);writeFile(path,"independent replacement");
        rejects([&]{(void)index.inspectAsset("nested/selected.txt");});
        rejects([&]{(void)index.readAsset("nested/selected.txt",0,1);});
        rejects([&]{(void)index.observeAsset("nested/selected.txt");});
        check(readFile(held)=="changed content" && readFile(path)=="independent replacement",
              "replacement conflict altered either file");
        fs::remove(path);fs::rename(held,path);
        check(index.erase("nested/selected.txt",first),"selected metadata cleanup failed");
    }
    {
        writeFile(root/"nested/simultaneous.txt","one selected file");
        DirectoryMetadataIndex first(root,DirectoryMetadataIndex::Access::ReadWrite),second(root,DirectoryMetadataIndex::Access::ReadWrite);
        auto one=std::async(std::launch::async,[&]{return first.observeAsset("nested/simultaneous.txt");});
        auto two=std::async(std::launch::async,[&]{return second.observeAsset("nested/simultaneous.txt");});
        const auto value=one.get();
        check(two.get()==value && first.paths().size()==1,"concurrent selection created competing metadata owners");
        check(first.erase("nested/simultaneous.txt",value),"concurrent selection fixture cleanup failed");
    }
    // Both a plain native rename and an asset+companion rename preserve the
    // verified owner and move only the single path stored in SQLite.
    {
        const auto before=root/"nested/move-before.txt",after=root/"nested/move-after.txt";
        writeFile(before,"moving without a snapshot");
        DirectoryMetadataIndex index(root,DirectoryMetadataIndex::Access::ReadWrite);
        const auto metadata=index.indexAsset("nested/move-before.txt");
        const auto digest=index.currentHash("nested/move-before.txt");
        check(digest.has_value(),"move fixture was not hashed");
        const auto identity=index.inspectAsset("nested/move-before.txt").identity;
        fs::rename(before,after);
        const auto moved=index.relocateAsset("nested/move-before.txt","nested/move-after.txt",metadata);
        check(!fs::exists(root/"nested/move-before.txt.iisacc.json") &&
              index.paths()==std::vector<std::string>{"nested/move-after.txt.iisacc.json"} &&
              index.read("nested/move-after.txt")==moved && index.inspectAsset("nested/move-after.txt").identity==identity &&
              readFile(after)=="moving without a snapshot","metadata did not follow a verified native move");
        check(!index.currentHash("nested/move-after.txt"),"move retained an unverified hash state");
        const auto rehashed=index.indexAsset("nested/move-after.txt");
        check(index.currentHash("nested/move-after.txt")==digest,"moved file hash was not refreshed");
        const auto final=root/"nested/move-final.txt";
        fs::rename(after,final);
        fs::rename(root/"nested/move-after.txt.iisacc.json",root/"nested/move-final.txt.iisacc.json");
        const auto movedAgain=index.relocateAsset("nested/move-after.txt","nested/move-final.txt",rehashed);
        check(index.paths()==std::vector<std::string>{"nested/move-final.txt.iisacc.json"} &&
              index.inspectAsset("nested/move-final.txt").identity==identity,"companion move lost metadata ownership");
        check(index.erase("nested/move-final.txt",movedAgain),"move fixture metadata cleanup failed");
    }
    // A whole-directory move can remove the old parent hierarchy. The new
    // owner must still match and a redirected old hierarchy must be rejected.
    {
        fs::create_directories(root/"nested/group-before/sub");
        writeFile(root/"nested/group-before/sub/member.txt","directory asset");
        DirectoryMetadataIndex index(root,DirectoryMetadataIndex::Access::ReadWrite);
        const auto metadata=index.observeAsset("nested/group-before/sub/member.txt");
        fs::rename(root/"nested/group-before",root/"nested/group-after");
        fs::create_directory_symlink(root/"nested/group-after",root/"nested/group-before");
        rejects([&]{(void)index.relocateAsset("nested/group-before/sub/member.txt","nested/group-after/sub/member.txt",metadata);});
        fs::remove(root/"nested/group-before");
        const auto moved=index.relocateAsset("nested/group-before/sub/member.txt","nested/group-after/sub/member.txt",metadata);
        check(!index.contains("nested/group-before/sub/member.txt") &&
              index.read("nested/group-after/sub/member.txt")==moved,
              "whole-directory move did not update descendant metadata");
        check(index.erase("nested/group-after/sub/member.txt",moved),"directory move metadata cleanup failed");
        fs::remove_all(root/"nested/group-after");
    }
    {
        writeFile(root/"nested/owner.txt","original owner");
        writeFile(root/"nested/unrelated.txt","unrelated destination");
        DirectoryMetadataIndex index(root,DirectoryMetadataIndex::Access::ReadWrite);
        const auto original=index.observeAsset("nested/owner.txt");
        rejects([&]{(void)index.relocateAsset("nested/owner.txt","nested/unrelated.txt",original);});
        check(index.read("nested/owner.txt")==original && readFile(root/"nested/unrelated.txt")=="unrelated destination",
              "move transferred metadata to an unrelated file");
        check(index.erase("nested/owner.txt",original),"guarded move fixture cleanup failed");
    }
#ifdef _WIN32
    {
        DirectoryMetadataIndex index(root,DirectoryMetadataIndex::Access::ReadWrite);
        const auto asset=root/"nested/stream-preview.txt";
        const std::string payload(4097,'a');
        writeFile(asset,payload);
        const auto first=index.indexAsset("nested/stream-preview.txt");
        // An NTFS preview stream is derived, including when a renderer refreshes
        // it while the digest document is already indexed.
        const auto preview=iiFileProvider::native::Presentation::prepare(asset);
        check(!preview.document.empty(),"Windows preview was not published");
        check(index.indexAsset("nested/stream-preview.txt")==first,"a preview rewrote the digest document");
        // Simulate the render thread publishing NTFS streams while a reader
        // verifies the cached hash. Use a real, single-pixel BGRA bitmap.
        const auto image=root/"nested/render.bmp";
        std::string bmp(58, '\0');
        bmp[0]='B';bmp[1]='M';bmp[2]=58;bmp[10]=54;bmp[14]=40;
        bmp[18]=1;bmp[22]=1;bmp[26]=1;bmp[28]=32;bmp[34]=4;bmp[57]=char(255);
        writeFile(image,bmp);
        const auto raster=iiFileProvider::native::Presentation::prepare(image).preview;
        const auto expected=index.currentHash("nested/stream-preview.txt");
        check(expected.has_value(),"missing initial digest");
        // NTFS records the closing USN only when this other handle is
        // released. A second preview must not introduce the first preview's
        // raw change time into a digest backed by the same file bytes.
        for(int i=0;i<3;++i) {
            std::ifstream reader(asset,std::ios::binary);
            check(bool(reader),"cannot hold the preview source open");
            const auto rendered=iiFileProvider::native::Presentation::attach(asset,raster,{{"whileOpen",std::to_string(i)}});
            reader.close();
            check(!rendered.document.empty(),"reader-held preview did not publish");
            check(index.currentHash("nested/stream-preview.txt")==expected,"delayed close changed a preview-only digest");
        }
        auto writer=std::async(std::launch::async,[&] {
            for(int i=0;i<24;++i)
                (void)iiFileProvider::native::Presentation::attach(asset,raster,{{"pass",std::to_string(i)}});
        });
        do {
            check(index.currentHash("nested/stream-preview.txt")==expected,"provider preview invalidated the digest");
        } while(writer.wait_for(std::chrono::milliseconds(0))!=std::future_status::ready);
        writer.get();
        check(index.indexAsset("nested/stream-preview.txt")==first,"concurrent previews rewrote the document");
        const auto timestamp=fs::last_write_time(asset);
        writeFile(asset,std::string(payload.size(),'b')); fs::last_write_time(asset,timestamp);
        check(!index.currentHash("nested/stream-preview.txt"),"restored mtime concealed an actual edit");
        check(index.erase("nested/stream-preview.txt",first),"preview fixture cleanup failed");
    }
#endif
    // A requested file is indexed as a streamed SHA-256 and local metadata,
    // never as payload chunks. An unchanged hash is an idempotent operation.
    {
        const auto asset=root/"nested/large.txt";
        const std::string payload(2*1024*1024+7,'a');
        writeFile(asset,payload);
        DirectoryMetadataIndex index(root,DirectoryMetadataIndex::Access::ReadWrite);
        std::stop_source stopped; stopped.request_stop();
        rejects([&]{(void)index.indexAsset("nested/large.txt",stopped.get_token());});
        check(!index.contains("nested/large.txt") && !fs::exists(asset.string()+".iisacc.json"),
              "cancelled indexing published metadata");
        const auto first=index.indexAsset("nested/large.txt");
        check(first.find("9894227c2ddb433377d6e71695ea85c203eaabb67f7dadedf4ae462d41e715e6")!=std::string::npos &&
              first.find("\"algorithm\":\"sha256\"")!=std::string::npos &&
              first.find("\"contentVersion\":")!=std::string::npos && index.read("nested/large.txt")==first,
              "hash and metadata were not published beside the selected file");
        check(index.currentHash("nested/large.txt")=="9894227c2ddb433377d6e71695ea85c203eaabb67f7dadedf4ae462d41e715e6",
              "current hash is not available without reading the file");
        check(index.indexAsset("nested/large.txt")==first,"unchanged indexing rewrote the document");
        auto classified=first;
        const auto title=classified.find("\"title\":\"\"");
        const auto version=classified.find("\"revision\":1");
        check(title!=std::string::npos && version!=std::string::npos,"metadata fixture has an unexpected format");
        classified.replace(version,std::string("\"revision\":1").size(),"\"revision\":2");
        const auto updatedTitle=classified.find("\"title\":\"\"");
        classified.replace(updatedTitle,std::string("\"title\":\"\"").size(),"\"title\":\"keep this title\"");
        index.put("nested/large.txt",classified,first);
        writeFile(asset,"updated resident bytes");
        check(!index.currentHash("nested/large.txt"),"a stale hash was reported as current");
        const auto changed=index.indexAsset("nested/large.txt");
        check(changed!=first && changed.find("81dc27852364197096e11a6abfea38b55a34fe4eb46c746a58cf632a848d05fb")!=std::string::npos,
              "updated resident bytes did not refresh the metadata hash");
        check(changed.find("keep this title")!=std::string::npos,"hash refresh discarded existing metadata");
        check(index.currentHash("nested/large.txt")=="81dc27852364197096e11a6abfea38b55a34fe4eb46c746a58cf632a848d05fb",
              "refreshed hash is not current");
        check(readFile(asset)=="updated resident bytes","indexing changed the source file");
        check(index.erase("nested/large.txt",changed),"hashed metadata cleanup failed");
        writeFile(root/"nested/empty.txt","");
        const auto empty=index.indexAsset("nested/empty.txt");
        check(empty.find("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")!=std::string::npos,
              "empty file hash is incorrect");
        check(index.erase("nested/empty.txt",empty),"empty metadata cleanup failed");
    }
    // Independent concurrent indexers must converge on one sidecar and one
    // address rather than create competing ownership or content copies.
    {
        writeFile(root/"nested/concurrent-hash.txt","shared hash input");
        DirectoryMetadataIndex first(root,DirectoryMetadataIndex::Access::ReadWrite),second(root,DirectoryMetadataIndex::Access::ReadWrite);
        auto one=std::async(std::launch::async,[&]{return first.indexAsset("nested/concurrent-hash.txt");});
        auto two=std::async(std::launch::async,[&]{return second.indexAsset("nested/concurrent-hash.txt");});
        const auto document=one.get();
        check(two.get()==document && first.paths()==std::vector<std::string>{"nested/concurrent-hash.txt.iisacc.json"},
              "concurrent hashing did not converge on one metadata owner");
        check(first.erase("nested/concurrent-hash.txt",document),"concurrent hash fixture cleanup failed");
    }
#ifndef _WIN32
    fs::create_symlink(root/"nested",root/"link");
    {DirectoryMetadataIndex index(root,DirectoryMetadataIndex::Access::ReadWrite);rejects([&]{index.put("link/two.txt",first);});}
#endif
    fs::remove_all(root);
    std::cout<<"Directory metadata and path-only SQLite index verified\n";return 0;
} catch(const std::exception &failure) {std::cerr<<failure.what()<<'\n';return 1;}
