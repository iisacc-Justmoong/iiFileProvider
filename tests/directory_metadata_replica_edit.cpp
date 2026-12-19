#include "DirectoryMetadataIndex.h"
#include "TestWorkspace.h"
#include <iiFileProviderNative.h>
#include <atomic>
#include <barrier>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using iiFileProvider::DirectoryMetadataIndex;
using iiFileProvider::ReplicaEditRequest;
using iiFileProvider::ReplicaMetadataProof;

/// A failure must stop the isolated contract rather than hide a conflict.
static void check(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
template<class F> static void rejects(F work) {
    bool rejected=false; try { work(); } catch (const std::exception &) { rejected=true; }
    check(rejected,"operation unexpectedly succeeded");
}
/// Fixture files bypass the owner API so exact preservation can be observed.
static void writeFile(const fs::path &path,const std::string &bytes) {
    std::ofstream out(path,std::ios::binary|std::ios::trunc);out<<bytes;check(bool(out),"fixture write failed");
}
static std::string readFile(const fs::path &path) {
    std::ifstream in(path,std::ios::binary);return {std::istreambuf_iterator<char>(in),{}};
}
static std::string replaced(std::string value,const std::string &before,const std::string &after) {
    const auto at=value.find(before);check(at!=std::string::npos,"fixture field is missing");
    value.replace(at,before.size(),after);return value;
}
static ReplicaEditRequest stage(const std::string &asset,const std::string &document,const std::string &expected) {
    ReplicaEditRequest request;request.action=ReplicaEditRequest::Action::Stage;
    request.asset=asset;request.document=document;request.expected=expected;return request;
}
static ReplicaEditRequest inspect(const std::string &asset) {
    ReplicaEditRequest request;request.action=ReplicaEditRequest::Action::Inspect;request.asset=asset;return request;
}

int main(int argc,char **argv) try {
    const auto base=provider_test::root(argc>1?fs::path(argv[1]):fs::current_path());
    const auto root=base/("replica-edit-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto host=root/"host",client=root/"client";fs::create_directories(host/"Files");fs::create_directories(client/"Files");
    const std::string asset="Files/report.txt",other="Files/other.txt",payload="verified host bytes";
    writeFile(host/asset,payload);writeFile(client/asset,payload);writeFile(host/other,payload);writeFile(client/other,payload);
    DirectoryMetadataIndex source(host,DirectoryMetadataIndex::Access::Create);
    const auto original=source.observeAsset(asset),otherOriginal=source.observeAsset(other);
    writeFile(client/(asset+".iisacc.json"),original);writeFile(client/(other+".iisacc.json"),otherOriginal);
    const auto proofFor=[&](const std::string &document) {
        return ReplicaMetadataProof{std::string(64,'a'),"host-peer","container-id","authority-id",
            std::string(64,'1'),std::string(64,'2'),iiFileProvider::native::sha256(payload),
            iiFileProvider::native::sha256(document),payload.size(),document.size()};
    };
    const auto proof=proofFor(original),otherProof=proofFor(otherOriginal);
    DirectoryMetadataIndex receiver(client,DirectoryMetadataIndex::Access::Create);
    receiver.acceptReplicaBinding(asset,proof);receiver.acceptReplicaBinding(other,otherProof);
    auto edited=replaced(original,"\"title\":\"\"","\"title\":\"First draft\"");
    edited=replaced(edited,"\"revision\":1","\"revision\":2");
    auto otherEdit=replaced(otherOriginal,"\"title\":\"\"","\"title\":\"Other draft\"");
    otherEdit=replaced(otherEdit,"\"revision\":1","\"revision\":2");
    const auto first=receiver.replicaEdit(stage(asset,edited,original));
    check(first.found && first.applicable && first.base && first.document==edited && first.confirmedDocument==original && first.asset==asset,
          "verified local edit was not staged");
    check(first.base->accountScope==proof.accountScope && first.base->assetRevision==proof.assetRevision &&
          first.base->documentRevision==proof.documentRevision,"draft lost its authenticated base");
    check(receiver.read(asset)==original && readFile(client/(asset+".iisacc.json"))==original && readFile(client/asset)==payload,
          "staging changed a confirmed document or original");
    (void)receiver.replicaEdit(stage(asset,edited,original)); // An exact retry is idempotent.
    (void)receiver.replicaEdit(stage(other,otherEdit,otherOriginal));
    ReplicaEditRequest page;page.action=ReplicaEditRequest::Action::Page;page.limit=1;
    const auto one=receiver.replicaEdit(page);check(one.assets.size()==1 && one.next.has_value(),"first draft page is incomplete");
    page.cursor=*one.next;const auto two=receiver.replicaEdit(page);
    check(two.assets.size()==1 && !two.next && std::set<std::string>{one.assets[0],two.assets[0]}==std::set<std::string>{asset,other},
          "draft paging lost or duplicated an asset");
    auto editedAgain=replaced(edited,"First draft","Second draft");editedAgain=replaced(editedAgain,"\"revision\":2","\"revision\":3");
    rejects([&] { (void)receiver.replicaEdit(stage(asset,editedAgain,original)); });
    check(receiver.replicaEdit(inspect(asset)).document==edited,"a stale writer replaced the staged edit");
    const auto second=receiver.replicaEdit(stage(asset,editedAgain,edited));
    check(second.applicable && second.document==editedAgain,"a revision-checked draft update failed");
    auto wrongOwner=replaced(editedAgain,"\"revision\":3","\"revision\":4");
    const auto keyAt=wrongOwner.find("\"fileKey\":\"file-")+std::string("\"fileKey\":\"file-").size();
    check(keyAt<wrongOwner.size(),"fixture owner key is missing");
    wrongOwner[keyAt]=wrongOwner[keyAt]=='0'?'1':'0';
    rejects([&] { (void)receiver.replicaEdit(stage(asset,wrongOwner,editedAgain)); });
    {
        DirectoryMetadataIndex concurrent(client,DirectoryMetadataIndex::Access::ReadWrite);
        auto left=replaced(otherEdit,"Other draft","Concurrent left");left=replaced(left,"\"revision\":2","\"revision\":3");
        auto right=replaced(otherEdit,"Other draft","Concurrent right");right=replaced(right,"\"revision\":2","\"revision\":3");
        std::barrier start(3);std::atomic<int> successes=0,conflicts=0;
        auto attempt=[&](DirectoryMetadataIndex &index,const std::string &candidate) {
            start.arrive_and_wait();try {(void)index.replicaEdit(stage(other,candidate,otherEdit));++successes;}
            catch(const std::exception &) {++conflicts;}
        };
        std::thread firstWriter(attempt,std::ref(receiver),std::cref(left));
        std::thread secondWriter(attempt,std::ref(concurrent),std::cref(right));
        start.arrive_and_wait();firstWriter.join();secondWriter.join();
        check(successes==1 && conflicts==1,"concurrent writers did not retain exactly one revision");
        const auto winner=receiver.replicaEdit(inspect(other)).document;
        check(winner==left || winner==right,"concurrent winner was not preserved");
    }
    {
        const auto journal=client/".iisacc-file-provider"/"replica-edits"/iiFileProvider::native::sha256(other);
        const auto orphan=journal/".iifile-stage-interrupted.json";writeFile(orphan,"unfinished private stage");
        check(receiver.replicaEdit(inspect(other)).found && readFile(orphan)=="unfinished private stage",
              "interrupted stage was removed or mistaken for a committed draft");
        std::string rootRecord;
        for(const auto &entry:fs::directory_iterator(journal)) {
            const auto name=entry.path().filename().string();
            if(name.size()==69 && name.ends_with(".json")) {
                const auto bytes=readFile(entry.path());
                if(bytes.find("\"previous\":\"\"")!=std::string::npos) {rootRecord=bytes;break;}
            }
        }
        check(!rootRecord.empty(),"fixture root draft is missing");
        const auto competing=replaced(rootRecord,"Other draft","Competing draft");
        const auto branch=journal/(iiFileProvider::native::sha256(competing)+".json");
        writeFile(branch,competing);
#ifndef _WIN32
        fs::permissions(branch,fs::perms::owner_read|fs::perms::owner_write);
#endif
        rejects([&] { (void)receiver.replicaEdit(inspect(other)); });
        fs::remove(branch);
        const auto bad=journal/(std::string(64,'c')+".json");const auto originalFile=client/other;
        std::error_code error;fs::create_symlink(originalFile,bad,error);
        if(!error) {rejects([&] { (void)receiver.replicaEdit(inspect(other)); });fs::remove(bad);}
        error.clear();fs::create_hard_link(originalFile,bad,error);
        if(!error) {rejects([&] { (void)receiver.replicaEdit(inspect(other)); });fs::remove(bad);}
        check(readFile(originalFile)==payload && receiver.replicaEdit(inspect(other)).found,
              "redirected journal entries changed the original or existing drafts");
    }
    {
        DirectoryMetadataIndex reopened(client,DirectoryMetadataIndex::Access::ReadOnly);
        const auto retained=reopened.replicaEdit(inspect(asset));
        check(retained.found && retained.applicable && retained.document==editedAgain,"draft was not durable across reopen");
        rejects([&] { (void)reopened.replicaEdit(stage(asset,editedAgain,editedAgain)); });
    }
    writeFile(client/(asset+".iisacc.json"),original+" ");
    const auto changedDocument=receiver.replicaEdit(inspect(asset));
    check(changedDocument.found && !changedDocument.applicable && !changedDocument.base && changedDocument.document==editedAgain &&
          changedDocument.confirmedDocument==original,
          "a changed confirmed document lost or falsely validated the draft");
    writeFile(client/(asset+".iisacc.json"),original);
    check(receiver.replicaEdit(inspect(asset)).applicable,"restoring confirmed bytes did not restore the draft base");
    const auto oldTime=fs::last_write_time(client/asset);
    writeFile(client/asset,std::string(payload.size(),'x'));fs::last_write_time(client/asset,oldTime);
    const auto changedAsset=receiver.replicaEdit(inspect(asset));
    check(changedAsset.found && !changedAsset.applicable && !changedAsset.base && changedAsset.document==editedAgain,
          "a modified original lost or falsely validated the draft");
    check(readFile(client/(asset+".iisacc.json"))==original,"draft inspection altered the confirmed document");
    std::cout<<"replica edit staging contract passed\n";return 0;
} catch(const std::exception &error) {std::cerr<<error.what()<<'\n';return 1;}
