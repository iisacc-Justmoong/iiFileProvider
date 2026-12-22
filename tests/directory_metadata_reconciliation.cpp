#include "DirectoryMetadataIndex.h"
#include "TestWorkspace.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <stop_token>

namespace fs = std::filesystem;
using iiFileProvider::DirectoryMetadataIndex;

/// Report a violated lifecycle contract without operating on a real drive.
static void require(bool value, const char *message) {
    if (!value) throw std::runtime_error(message);
}

/// Create small independent asset bytes for one isolated fixture.
static void write(const fs::path &name, const char *value) {
    std::ofstream output(name, std::ios::binary); output << value;
    require(bool(output), "fixture write failed");
}

int main(int argc,char **argv) try {
    const auto base=provider_test::root(argc>1?fs::path(argv[1]):fs::current_path());
    const auto root=base/("metadata-reconciliation-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root/"files/group");
    write(root/"files/deleted.txt","deleted asset");
    write(root/"files/moved.txt","moved asset");
    write(root/"files/group/member.txt","directory member");
    write(root/"files/kept.txt","kept asset");
    DirectoryMetadataIndex index(root,DirectoryMetadataIndex::Access::Create);
    (void)index.observeAsset("files/deleted.txt");
    (void)index.observeAsset("files/moved.txt");
    (void)index.observeAsset("files/group/member.txt");
    const auto kept=index.observeAsset("files/kept.txt");
    fs::remove(root/"files/deleted.txt");
    fs::rename(root/"files/moved.txt",root/"files/renamed.txt");
    fs::rename(root/"files/group",root/"files/renamed-group");
    const auto result=index.reconcileMissing({"files"});
    require(result.removed==1 && result.relocated==2,"deleted and moved assets were not distinguished");
    require(!index.contains("files/deleted.txt") && !fs::exists(root/"files/deleted.txt.iisacc.json"),
            "externally deleted metadata was retained");
    require(!index.contains("files/moved.txt") && index.contains("files/renamed.txt") &&
            !index.contains("files/group/member.txt") && index.contains("files/renamed-group/member.txt"),
            "verified move did not preserve its metadata owner");
    require(index.history("files/renamed.txt").size()==2 && index.history("files/renamed-group/member.txt").size()==2,
            "move did not preserve metadata-only history");
    require(index.read("files/kept.txt")==kept,"reconciliation changed another file's metadata");
    fs::remove_all(root/"files/renamed-group");
    require(index.reconcileMissing({"files"}).removed==1 && !index.contains("files/renamed-group/member.txt"),
            "deleting a directory retained a descendant index or history");
    fs::remove(root/"files/kept.txt");
    std::stop_source cancelled;cancelled.request_stop();bool rejected=false;
    try {(void)index.reconcileMissing({"files"},cancelled.get_token());} catch(const std::exception &) {rejected=true;}
    require(rejected && index.contains("files/kept.txt"),"cancelled scan removed metadata");
    rejected=false;
    try {(void)index.reconcileMissing({"missing"});} catch(const std::exception &) {rejected=true;}
    require(rejected && index.contains("files/kept.txt"),"an unavailable scope caused deletion");
    require(index.reconcileMissing({"files"}).removed==1 && fs::exists(root/"files/renamed.txt"),
            "reconciliation affected an unrelated resident asset");
    fs::remove_all(root);
    std::cout<<"External metadata deletion and moves verified\n";return 0;
} catch(const std::exception &error) {std::cerr<<error.what()<<'\n';return 1;}
