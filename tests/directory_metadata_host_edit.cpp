#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "DirectoryMetadataIndexC.h"
#endif
#include "DirectoryMetadataIndex.h"
#include "TestWorkspace.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace fs=std::filesystem;
using namespace iiFileProvider;

/// Every conflict must remain visible and leave both user versions recoverable.
static void check(bool value,const char *message) {if(!value)throw std::runtime_error(message);}
template<class F> static void rejects(F action) {
    try {action();} catch(const std::exception &) {return;}
    throw std::runtime_error("unverified host edit unexpectedly succeeded");
}
static void write(const fs::path &path,const std::string &bytes) {
    std::ofstream out(path,std::ios::binary|std::ios::trunc);out<<bytes;check(bool(out),"fixture write failed");
}
static std::string read(const fs::path &path) {
    std::ifstream in(path,std::ios::binary);return {std::istreambuf_iterator<char>(in),{}};
}
static std::string replace(std::string value,const std::string &before,const std::string &after) {
    const auto at=value.find(before);check(at!=std::string::npos,"fixture field missing");value.replace(at,before.size(),after);return value;
}

int main(int argc,char **argv) try {
    const auto base=provider_test::root(argc>1?fs::path(argv[1]):fs::current_path());
    const auto root=base/("host-metadata-edit-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root/"Files");
    const std::string asset="Files/report.txt",payload="host original",operation(64,'1'),context(64,'a');
    write(root/asset,payload);
    check(!DirectoryMetadataIndex::hostMetadataEditsPending(root),"an uninitialized root reported a pending host edit");
    DirectoryMetadataIndex host(root,DirectoryMetadataIndex::Access::Create);
    const auto original=host.observeAsset(asset);const auto state=host.inspectAsset(asset);
    auto proposed=replace(original,"\"title\":\"\"","\"title\":\"Accepted edit\"");
    proposed=replace(proposed,"\"revision\":1","\"revision\":2");
    DirectoryMetadataIndex::validateHostMetadataEdit(asset,original,proposed);
    HostMetadataEditRequest request;request.action=HostMetadataEditRequest::Action::Prepare;
    request.asset=asset;request.operation=operation;request.context=context;
    request.expected=original;request.document=proposed;request.original=state;
    check(!host.hostMetadataEditPending(asset),"new host asset reported a pending edit");
    auto wrong=request;wrong.original.identity+="x";
    rejects([&] {(void)host.hostMetadataEdit(wrong);});
    auto invalid=request;const auto key=invalid.document.find("\"fileKey\":\"file-")+std::string("\"fileKey\":\"file-").size();
    check(key<invalid.document.size(),"fixture owner key missing");invalid.document[key]=invalid.document[key]=='0'?'1':'0';
    rejects([&] {DirectoryMetadataIndex::validateHostMetadataEdit(asset,original,invalid.document);});
    check(!DirectoryMetadataIndex::hostMetadataEditsPending(root),"validation created an active intent");
    rejects([&] {(void)host.hostMetadataEdit(invalid);});
    check(host.hostMetadataEdit(request).phase==HostMetadataEditResult::Phase::Prepared,"host edit was not prepared");
    check(host.hostMetadataEditPending(asset),"prepared host edit was not visible to a scanner");
    check(DirectoryMetadataIndex::hostMetadataEditsPending(root),"root-only inspection missed a prepared host edit");
    check(read(root/asset)==payload && read(root/(asset+".iisacc.json"))==original,"preparation modified confirmed files");
    rejects([&] {(void)host.read(asset);});
    rejects([&] {host.put(asset,proposed,original);});
    check(host.hostMetadataEdit(request).phase==HostMetadataEditResult::Phase::Prepared,"preparation retry was not idempotent");
    invalid=request;invalid.context=std::string(64,'b');rejects([&] {(void)host.hostMetadataEdit(invalid);});
    auto inspect=request;inspect.action=HostMetadataEditRequest::Action::Inspect;
    {
        DirectoryMetadataIndex reopened(root,DirectoryMetadataIndex::Access::ReadOnly);
        const auto retained=reopened.hostMetadataEdit(inspect);
        check(retained.phase==HostMetadataEditResult::Phase::Prepared && retained.expected==original && retained.document==proposed,
              "prepared operation did not survive reopening");
        rejects([&] {(void)reopened.hostMetadataEdit(request);});
    }
    auto publish=request;publish.action=HostMetadataEditRequest::Action::Publish;
#ifdef _WIN32
    check(!iifp_directory_metadata_windows_exchange_available(nullptr),"invalid transaction root accepted");
    check(iifp_directory_metadata_windows_exchange_available(root.c_str()),"transaction support unavailable");
    // A denied delete share must abort the transaction and keep both
    // documents intact. A retry can then commit the same prepared operation.
    const auto target=root/(asset+".iisacc.json");
    const auto deny=CreateFileW(target.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,
        nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    check(deny!=INVALID_HANDLE_VALUE,"cannot hold the current document");
    rejects([&] {(void)host.hostMetadataEdit(publish);});
    CloseHandle(deny);
    check(host.hostMetadataEdit(request).phase==HostMetadataEditResult::Phase::Prepared,
        "failed exchange did not retain the prepared versions");
#endif
    check(host.hostMetadataEdit(publish).phase==HostMetadataEditResult::Phase::Published,"host edit was not conditionally published");
    check(read(root/(asset+".iisacc.json"))==proposed && read(root/asset)==payload,"publication changed the wrong file");
    rejects([&] {(void)host.read(asset);});
    DirectoryMetadataIndex reopened(root,DirectoryMetadataIndex::Access::ReadWrite);
    const auto retained=reopened.hostMetadataEdit(inspect);
    check(retained.phase==HostMetadataEditResult::Phase::Published && retained.expected==original && retained.document==proposed,
          "published operation lost its recovery evidence");
    auto complete=request;complete.action=HostMetadataEditRequest::Action::Complete;
    rejects([&] {(void)reopened.hostMetadataEdit(complete);});
    complete.receipt=std::string(64,'c');
    check(reopened.hostMetadataEdit(complete).phase==HostMetadataEditResult::Phase::Completed,"host edit was not completed");
    check(!reopened.hostMetadataEditPending(asset),"completed host edit still blocks scanners");
    check(!DirectoryMetadataIndex::hostMetadataEditsPending(root),"root-only inspection retained a completed host edit");
    check(reopened.read(asset)==proposed,"completed host document was not readable");
    check(reopened.hostMetadataEdit(complete).phase==HostMetadataEditResult::Phase::Completed,"completion retry was not idempotent");
    const auto activeParent=root/".iisacc-file-provider"/"host-edit-active";
    const auto savedParent=root/".iisacc-file-provider"/"host-edit-active.saved";
    fs::rename(activeParent,savedParent);
    rejects([&] {(void)reopened.hostMetadataEdit(complete);});
    fs::rename(savedParent,activeParent);
    check(reopened.hostMetadataEdit(complete).phase==HostMetadataEditResult::Phase::Completed,
          "completion retry did not recover its archive source");
    write(activeParent/"unknown-marker","retained");
    check(DirectoryMetadataIndex::hostMetadataEditsPending(root),"unknown active evidence did not block a scanner");
    check(fs::remove(activeParent/"unknown-marker"),"fixture marker could not be removed");
    auto wrongReceipt=complete;wrongReceipt.receipt=std::string(64,'d');rejects([&] {(void)reopened.hostMetadataEdit(wrongReceipt);});
    auto next=replace(proposed,"Accepted edit","Pending edit");next=replace(next,"\"revision\":2","\"revision\":3");
    request.operation=std::string(64,'2');request.expected=proposed;request.document=next;request.original=reopened.inspectAsset(asset);
    check(reopened.hostMetadataEdit(request).phase==HostMetadataEditResult::Phase::Prepared,"next host edit was not prepared");
    check(reopened.hostMetadataEdit(complete).phase==HostMetadataEditResult::Phase::Completed,"old retry consumed a newer operation");
    write(root/asset,"external change");publish=request;publish.action=HostMetadataEditRequest::Action::Publish;
    rejects([&] {(void)reopened.hostMetadataEdit(publish);});
    inspect=request;inspect.action=HostMetadataEditRequest::Action::Inspect;
    const auto conflict=reopened.hostMetadataEdit(inspect);
    check(reopened.hostMetadataEditPending(asset),"conflicting host edit did not block scanners");
    check(conflict.phase==HostMetadataEditResult::Phase::Conflict && conflict.expected==proposed && conflict.document==next,
          "external asset change lost host edit evidence");
    check(read(root/asset)=="external change" && read(root/(asset+".iisacc.json"))==proposed,
          "conflicting host edit changed user data");
    const std::string other="Files/other.txt";write(root/other,"other payload");
    const auto otherOriginal=reopened.observeAsset(other);const auto otherState=reopened.inspectAsset(other);
    auto otherProposal=replace(otherOriginal,"\"title\":\"\"","\"title\":\"Pending\"");
    otherProposal=replace(otherProposal,"\"revision\":1","\"revision\":2");
    auto otherRequest=request;otherRequest.asset=other;otherRequest.operation=std::string(64,'3');
    otherRequest.expected=otherOriginal;otherRequest.document=otherProposal;otherRequest.original=otherState;
    check(reopened.hostMetadataEdit(otherRequest).phase==HostMetadataEditResult::Phase::Prepared,"second asset was not prepared");
    auto external=replace(otherOriginal,"\"title\":\"\"","\"title\":\"External\"");
    external=replace(external,"\"revision\":1","\"revision\":2");write(root/(other+".iisacc.json"),external);
    auto otherPublish=otherRequest;otherPublish.action=HostMetadataEditRequest::Action::Publish;
    rejects([&] {(void)reopened.hostMetadataEdit(otherPublish);});
    auto otherInspect=otherRequest;otherInspect.action=HostMetadataEditRequest::Action::Inspect;
    const auto otherConflict=reopened.hostMetadataEdit(otherInspect);
    check(otherConflict.phase==HostMetadataEditResult::Phase::Conflict && otherConflict.expected==otherOriginal &&
          otherConflict.document==otherProposal && read(root/(other+".iisacc.json"))==external,
          "external metadata change was not preserved");
    std::cout<<"host metadata edit contract passed\n";return 0;
} catch(const std::exception &error) {std::cerr<<error.what()<<'\n';return 1;}
