#include "DirectoryMetadataIndex.h"
#include "TestWorkspace.h"
#include <iiFileProviderNative.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace fs=std::filesystem;
using namespace iiFileProvider;

/// A rejected transition must remain visible without destroying either version.
static void check(bool value,const char *message) {if(!value)throw std::runtime_error(message);}
template<class F> static void rejects(F action) {
    try {action();} catch(const std::exception &) {return;}
    throw std::runtime_error("unverified replica advance was accepted");
}
static void write(const fs::path &path,const std::string &bytes) {
    std::ofstream output(path,std::ios::binary|std::ios::trunc);output<<bytes;check(bool(output),"fixture write failed");
}
static std::string replace(std::string value,const std::string &before,const std::string &after) {
    const auto at=value.find(before);check(at!=std::string::npos,"fixture field missing");
    value.replace(at,before.size(),after);return value;
}

int main(int argc,char **argv) try {
    const auto base=provider_test::root(argc>1?fs::path(argv[1]):fs::current_path());
    const auto root=base/("replica-advance-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto host=root/"host",client=root/"client";
    fs::create_directories(host/"Files");fs::create_directories(client/"Files");
    const std::string asset="Files/report.txt",payload="authority-owned data";
    write(host/asset,payload);write(client/asset,payload);
    DirectoryMetadataIndex source(host,DirectoryMetadataIndex::Access::Create);
    const auto original=source.observeAsset(asset);
    write(client/(asset+".iisacc.json"),original);
    ReplicaMetadataProof old{std::string(64,'a'),"host","container","authority",std::string(64,'1'),std::string(64,'2'),
        native::sha256(payload),native::sha256(original),payload.size(),original.size()};
    auto changed=replace(original,"\"title\":\"\"","\"title\":\"Host confirmed\"");
    changed=replace(changed,"\"revision\":1","\"revision\":2");
    auto accepted=old;accepted.documentRevision=std::string(64,'3');accepted.documentHash=native::sha256(changed);accepted.documentSize=changed.size();
    DirectoryMetadataIndex receiver(client,DirectoryMetadataIndex::Access::Create);
    receiver.acceptReplicaBinding(asset,old);
    ReplicaEditRequest stage;stage.action=ReplicaEditRequest::Action::Stage;stage.asset=asset;stage.expected=original;stage.document=changed;
    check(receiver.replicaEdit(stage).applicable,"local draft was not staged");
    ReplicaEditRequest premature;premature.action=ReplicaEditRequest::Action::Acknowledge;premature.asset=asset;premature.document=changed;
    rejects([&] {(void)receiver.replicaEdit(premature);});
    // An authenticated synchronizer installs the accepted document first. The
    // old binding makes it unavailable until the explicit advance succeeds.
    write(client/(asset+".iisacc.json"),changed);
    rejects([&] {(void)receiver.read(asset);});
    auto wrong=accepted;wrong.accountScope=std::string(64,'b');
    rejects([&] {receiver.advanceReplicaBinding(asset,old,original,wrong);});
    wrong=accepted;wrong.assetRevision=std::string(64,'4');
    rejects([&] {receiver.advanceReplicaBinding(asset,old,original,wrong);});
    wrong=accepted;wrong.documentRevision=old.documentRevision;
    rejects([&] {receiver.advanceReplicaBinding(asset,old,original,wrong);});
    rejects([&] {receiver.advanceReplicaBinding(asset,old,original+" ",accepted);});
    std::stop_source stop;stop.request_stop();
    rejects([&] {receiver.advanceReplicaBinding(asset,old,original,accepted,stop.get_token());});
    auto wrongOwner=changed;const auto keyAt=wrongOwner.find("\"fileKey\":\"file-")+std::string("\"fileKey\":\"file-").size();
    check(keyAt<wrongOwner.size(),"fixture owner key is missing");wrongOwner[keyAt]=wrongOwner[keyAt]=='0'?'1':'0';
    write(client/(asset+".iisacc.json"),wrongOwner);
    wrong=accepted;wrong.documentHash=native::sha256(wrongOwner);wrong.documentSize=wrongOwner.size();
    rejects([&] {receiver.advanceReplicaBinding(asset,old,original,wrong);});
    write(client/(asset+".iisacc.json"),changed);
    check(receiver.replicaEdit({.action=ReplicaEditRequest::Action::Inspect,.asset=asset}).document==changed,
          "rejected advance destroyed the draft");
    receiver.advanceReplicaBinding(asset,old,original,accepted);
    check(receiver.read(asset)==changed,"accepted document was not bound to the same original");
    const auto retained=receiver.replicaEdit({.action=ReplicaEditRequest::Action::Inspect,.asset=asset});
    check(retained.found && !retained.applicable && retained.confirmedDocument==original && retained.document==changed,
          "advance silently discarded or reused the previous draft");
    receiver.advanceReplicaBinding(asset,old,original,accepted); // Recovery after a lost reply is idempotent.
    DirectoryMetadataIndex reopened(client,DirectoryMetadataIndex::Access::ReadWrite);
    reopened.advanceReplicaBinding(asset,old,original,accepted);
    check(reopened.read(asset)==changed,"advanced binding was not durable");
    ReplicaEditRequest ack;ack.action=ReplicaEditRequest::Action::Acknowledge;ack.asset=asset;ack.document=changed;
    {
        DirectoryMetadataIndex readOnly(client,DirectoryMetadataIndex::Access::ReadOnly);
        rejects([&] {(void)readOnly.replicaEdit(ack);});
    }
    check(reopened.replicaEdit(ack).acknowledged,"matching confirmed draft was not acknowledged");
    check(!reopened.replicaEdit({.action=ReplicaEditRequest::Action::Inspect,.asset=asset}).found,
          "an acknowledged draft remained in the pending queue");
    check(reopened.replicaEdit(ack).acknowledged,"acknowledgement was not idempotent");
    auto later=replace(changed,"Host confirmed","Next local draft");later=replace(later,"\"revision\":2","\"revision\":3");
    stage.expected=changed;stage.document=later;
    check(reopened.replicaEdit(stage).applicable,"a new edit could not follow an acknowledged draft");
    check(reopened.replicaEdit(ack).acknowledged,"old acknowledgement retry was lost");
    check(reopened.replicaEdit({.action=ReplicaEditRequest::Action::Inspect,.asset=asset}).document==later,
          "an old acknowledgement consumed a newer draft");
    write(client/asset,"different data");
    rejects([&] {reopened.advanceReplicaBinding(asset,old,original,accepted);});
    check(fs::exists(client/(asset+".iisacc.json")),"rejected advance removed the confirmed document");
    std::cout<<"replica binding advance contract passed\n";return 0;
} catch(const std::exception &error) {std::cerr<<error.what()<<'\n';return 1;}
