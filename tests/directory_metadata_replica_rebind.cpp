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

/// A failed transition must preserve both the original and all proposals.
static void check(bool value,const char *message) {if(!value)throw std::runtime_error(message);}
template<class F> static void rejects(F action) {
    try {action();} catch(const std::exception &) {return;}
    throw std::runtime_error("unverified replica rebind unexpectedly succeeded");
}
static void write(const fs::path &file,const std::string &bytes) {
    std::ofstream output(file,std::ios::binary|std::ios::trunc);output<<bytes;check(bool(output),"fixture write failed");
}
static std::string read(const fs::path &file) {
    std::ifstream input(file,std::ios::binary);return {std::istreambuf_iterator<char>(input),{}};
}
static std::string replace(std::string value,const std::string &before,const std::string &after) {
    const auto at=value.find(before);check(at!=std::string::npos,"fixture field missing");value.replace(at,before.size(),after);return value;
}

int main(int argc,char **argv) try {
    const auto base=provider_test::root(argc>1?fs::path(argv[1]):fs::current_path());
    const auto root=base/("replica-rebind-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto host=root/"host",client=root/"client";
    fs::create_directories(host/"Files");fs::create_directories(client/"Files");
    const std::string asset="Files/report.txt",payload="same host original";
    write(host/asset,payload);write(client/asset,payload);
    DirectoryMetadataIndex source(host,DirectoryMetadataIndex::Access::Create);
    const auto previous=source.observeAsset(asset);
    write(client/(asset+".iisacc.json"),previous);
    ReplicaMetadataProof old{std::string(64,'a'),"host","container","authority",std::string(64,'1'),std::string(64,'2'),
        native::sha256(payload),native::sha256(previous),payload.size(),previous.size()};
    DirectoryMetadataIndex receiver(client,DirectoryMetadataIndex::Access::Create);
    check(!DirectoryMetadataIndex::replicaBindingPresentAt(client,asset),"unbound asset was reported as a replica");
    receiver.acceptReplicaBinding(asset,old);
    check(DirectoryMetadataIndex::replicaBindingPresentAt(client,asset),"replica ownership record was not found");
    auto proposed=replace(previous,"\"title\":\"\"","\"title\":\"Host update\"");
    proposed=replace(proposed,"\"revision\":1","\"revision\":2");
    auto accepted=old;accepted.documentRevision=std::string(64,'3');accepted.documentHash=native::sha256(proposed);accepted.documentSize=proposed.size();
    ReplicaRebindRequest request;request.action=ReplicaRebindRequest::Action::Prepare;request.asset=asset;
    request.operation=std::string(64,'4');request.document=proposed;request.accepted=accepted;
    auto wrong=request;wrong.accepted.accountScope=std::string(64,'b');rejects([&] {(void)receiver.replicaRebind(wrong);});
    wrong=request;wrong.accepted.assetRevision=std::string(64,'5');rejects([&] {(void)receiver.replicaRebind(wrong);});
    check(receiver.replicaRebind(request).phase==ReplicaRebindResult::Phase::Prepared,"replica rebind was not prepared");
    check(read(client/asset)==payload && read(client/(asset+".iisacc.json"))==previous,"preparation changed confirmed files");
    rejects([&] {(void)receiver.read(asset);});
    check(DirectoryMetadataIndex::hostMetadataEditsPending(client),"rebind did not block independent scanners");
    check(receiver.replicaRebind(request).phase==ReplicaRebindResult::Phase::Prepared,"preparation retry was not idempotent");
    auto inspect=request;inspect.action=ReplicaRebindRequest::Action::Inspect;
    {
        DirectoryMetadataIndex reopened(client,DirectoryMetadataIndex::Access::ReadOnly);
        const auto saved=reopened.replicaRebind(inspect);
        check(saved.phase==ReplicaRebindResult::Phase::Prepared && saved.previousDocument==previous && saved.document==proposed &&
              saved.previous && saved.accepted && saved.previous->documentRevision==old.documentRevision,
              "prepared rebind lost its previous authority");
        rejects([&] {(void)reopened.replicaRebind(request);});
    }
    auto publish=request;publish.action=ReplicaRebindRequest::Action::Publish;
#ifdef _WIN32
    rejects([&] {(void)receiver.replicaRebind(publish);});
    auto abort=request;abort.action=ReplicaRebindRequest::Action::Abort;
    check(receiver.replicaRebind(abort).phase==ReplicaRebindResult::Phase::Aborted,"unsupported rebind could not be aborted");
    check(receiver.read(asset)==previous,"unsupported rebind changed the confirmed document");
#else
    const auto published=receiver.replicaRebind(publish);
    check(published.phase==ReplicaRebindResult::Phase::Published && !published.documentIdentity.empty(),"replica rebind was not published");
    check(read(client/(asset+".iisacc.json"))==proposed && read(client/asset)==payload,"replica publication changed the wrong file");
    rejects([&] {(void)receiver.read(asset);});
    DirectoryMetadataIndex reopened(client,DirectoryMetadataIndex::Access::ReadWrite);
    check(reopened.replicaRebind(inspect).phase==ReplicaRebindResult::Phase::Published,"published rebind did not survive reopening");
    auto complete=request;complete.action=ReplicaRebindRequest::Action::Complete;
    const auto done=reopened.replicaRebind(complete);
    check(done.phase==ReplicaRebindResult::Phase::Completed && done.previousDocument==previous &&
          done.documentIdentity==published.documentIdentity,"replica completion lost installation evidence");
    check(reopened.read(asset)==proposed && !DirectoryMetadataIndex::hostMetadataEditsPending(client),"completed rebind is not readable");
    check(reopened.replicaRebind(complete).phase==ReplicaRebindResult::Phase::Completed,"completion retry was not idempotent");
    auto later=replace(proposed,"Host update","Next host update");later=replace(later,"\"revision\":2","\"revision\":3");
    auto nextProof=accepted;nextProof.documentRevision=std::string(64,'6');nextProof.documentHash=native::sha256(later);nextProof.documentSize=later.size();
    request.operation=std::string(64,'7');request.document=later;request.accepted=nextProof;
    check(reopened.replicaRebind(request).phase==ReplicaRebindResult::Phase::Prepared,"next rebind was not prepared");
    check(reopened.replicaRebind(complete).phase==ReplicaRebindResult::Phase::Completed,"old retry consumed the newer rebind");
    publish=request;publish.action=ReplicaRebindRequest::Action::Publish;
    check(reopened.replicaRebind(publish).phase==ReplicaRebindResult::Phase::Published,"next rebind was not published");
    auto early=request;early.action=ReplicaRebindRequest::Action::Finalize;
    rejects([&] {(void)reopened.replicaRebind(early);});
    auto bind=request;bind.action=ReplicaRebindRequest::Action::Bind;
    check(reopened.replicaRebind(bind).phase==ReplicaRebindResult::Phase::Bound,"replica verification was not retained");
    rejects([&] {(void)reopened.read(asset);});
    inspect=request;inspect.action=ReplicaRebindRequest::Action::Inspect;
    check(reopened.replicaRebind(inspect).phase==ReplicaRebindResult::Phase::Bound,"verified binding did not survive inspection");
    auto finalize=request;finalize.action=ReplicaRebindRequest::Action::Finalize;
    check(reopened.replicaRebind(finalize).phase==ReplicaRebindResult::Phase::Completed,"verified binding was not finalized");
    check(reopened.read(asset)==later,"finalized binding is not readable");
    auto conflictDocument=replace(later,"Next host update","Conflicting host update");
    conflictDocument=replace(conflictDocument,"\"revision\":3","\"revision\":4");
    auto conflictProof=nextProof;conflictProof.documentRevision=std::string(64,'8');
    conflictProof.documentHash=native::sha256(conflictDocument);conflictProof.documentSize=conflictDocument.size();
    request.operation=std::string(64,'9');request.document=conflictDocument;request.accepted=conflictProof;
    check(reopened.replicaRebind(request).phase==ReplicaRebindResult::Phase::Prepared,"conflict fixture was not prepared");
    write(client/(asset+".iisacc.json"),"external edit");
    publish=request;publish.action=ReplicaRebindRequest::Action::Publish;rejects([&] {(void)reopened.replicaRebind(publish);});
    inspect=request;inspect.action=ReplicaRebindRequest::Action::Inspect;const auto conflict=reopened.replicaRebind(inspect);
    check(conflict.phase==ReplicaRebindResult::Phase::Conflict && conflict.previousDocument==later && conflict.document==conflictDocument &&
          read(client/(asset+".iisacc.json"))=="external edit" && read(client/asset)==payload,
          "conflicting replica rebind did not preserve all candidates");
    const std::string secondAsset="Files/second.txt",secondPayload="unchanged payload";
    write(host/secondAsset,secondPayload);write(client/secondAsset,secondPayload);
    const auto secondOld=source.observeAsset(secondAsset);write(client/(secondAsset+".iisacc.json"),secondOld);
    auto secondProof=old;secondProof.assetHash=native::sha256(secondPayload);secondProof.assetSize=secondPayload.size();
    secondProof.documentHash=native::sha256(secondOld);secondProof.documentSize=secondOld.size();
    reopened.acceptReplicaBinding(secondAsset,secondProof);
    auto secondNew=replace(secondOld,"\"title\":\"\"","\"title\":\"Updated\"");
    secondNew=replace(secondNew,"\"revision\":1","\"revision\":2");
    auto secondAccepted=secondProof;secondAccepted.documentRevision=std::string(64,'a');
    secondAccepted.documentHash=native::sha256(secondNew);secondAccepted.documentSize=secondNew.size();
    ReplicaRebindRequest second;second.asset=secondAsset;second.operation=std::string(64,'b');
    second.document=secondNew;second.accepted=secondAccepted;second.action=ReplicaRebindRequest::Action::Prepare;
    check(reopened.replicaRebind(second).phase==ReplicaRebindResult::Phase::Prepared,"second rebind was not prepared");
    second.action=ReplicaRebindRequest::Action::Publish;(void)reopened.replicaRebind(second);
    second.action=ReplicaRebindRequest::Action::Bind;(void)reopened.replicaRebind(second);
    write(client/secondAsset,std::string(secondPayload.size(),'x'));
    second.action=ReplicaRebindRequest::Action::Finalize;rejects([&] {(void)reopened.replicaRebind(second);});
    second.action=ReplicaRebindRequest::Action::Inspect;const auto stale=reopened.replicaRebind(second);
    check(stale.previousDocument==secondOld && stale.document==secondNew &&
          DirectoryMetadataIndex::hostMetadataEditsPending(client),"stale verified original lost its recovery evidence");
    rejects([&] {(void)reopened.read(secondAsset);});
#endif
    std::cout<<"replica metadata rebind contract passed\n";return 0;
} catch(const std::exception &error) {std::cerr<<error.what()<<'\n';return 1;}
