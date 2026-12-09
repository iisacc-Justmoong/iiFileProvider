#include "TestWorkspace.h"
#include <FileCatalog.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs=std::filesystem;
using namespace iiFileProvider;
/// Fail on a violated catalog invariant.
static void require(bool ok,const char *message) { if(!ok)throw std::runtime_error(message); }
/// Require a guarded operation to fail without silently changing its target.
template<class F> static void rejects(F action) {
    bool failed=false;try {action();} catch(const std::exception &) {failed=true;}
    require(failed,"stale catalog removal was accepted");
}
/// Check guarded removal does not remove native files or unrelated records.
int main() try {
    const auto root=provider_test::root(CATALOG_TEST_DIRECTORY)/
        ("catalog-forget-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root/"library");
    {std::ofstream file(root/"library/a.txt");file<<"a";}
    {std::ofstream file(root/"library/b.txt");file<<"b";}
    {
        FileCatalog catalog(root/"library");
        FileMetadata first;first.title="selected keyword";
        FileMetadata second;second.title="unrelated keyword";
        const auto a=catalog.registerFile("a.txt",first),b=catalog.registerFile("b.txt",second);
        require(a.metadataWritten && b.metadataWritten,"metadata fixture publication failed");
        fs::rename(root/"library/a.txt",root/"library/moved.txt");
        const auto identity=catalog.lookupIdentity("moved.txt");
        require(identity && identity->key==a.file.key && catalog.count()==2,"read-only identity lookup failed to find the moved file");
        fs::rename(root/"library/moved.txt",root/"library/a.txt");
        rejects([&]{catalog.forget(a.file.key,a.file.revision+1);});
        require(catalog.lookup(a.file.key).has_value() && catalog.count()==2,"stale removal modified the catalog");
        catalog.forget(a.file.key,a.file.revision);
        require(!catalog.lookup(a.file.key) && catalog.lookup(b.file.key).has_value() && catalog.count()==1,
                "catalog removal lost an unrelated record");
        require(catalog.search({.text="selected"}).files.empty() && catalog.search({.text="unrelated"}).files.size()==1,
                "catalog search retained removed metadata");
        require(fs::exists(root/"library/a.txt") && fs::exists(root/"library/a.txt.iisacc.json"),
                "catalog removal deleted native data");

        const auto before=catalog.prepareReplacement(b.file.key);
        {std::ofstream file(root/"library/replacement");file<<"replacement";}
        fs::rename(root/"library/replacement",root/"library/b.txt");
        const auto candidate=catalog.inspectReplacement(before);
        auto stale=candidate;stale.contentVersion+="-stale";
        rejects([&]{(void)catalog.rebindReplacement(before,stale);});
        const auto rebound=catalog.rebindReplacement(before,candidate);
        require(rebound.metadataWritten && rebound.file.key==b.file.key &&
                rebound.file.metadata==b.file.metadata && rebound.file.revision==b.file.revision+1,
                "explicit replacement did not retain the classification owner");
        require(catalog.matchesIdentity(b.file.key,"b.txt"),"replacement identity was not rebound");
        rejects([&]{(void)catalog.rebindReplacement(before,candidate);});
        const auto guarded=catalog.prepareReplacement(b.file.key);
        {std::ofstream file(root/"library/next");file<<"next";}
        fs::rename(root/"library/next",root/"library/b.txt");
        const auto next=catalog.inspectReplacement(guarded);
        {std::ofstream document(guarded.companion,std::ios::app);document<<' ';}
        rejects([&]{(void)catalog.rebindReplacement(guarded,next);});
        {std::ofstream document(guarded.companion,std::ios::trunc);document<<guarded.document;}
        const auto recovered=catalog.rebindReplacement(guarded,next);
        require(recovered.metadataWritten && recovered.file.key==b.file.key,
                "guarded companion recovery lost the classification");
    }
    fs::remove_all(root);std::cout<<"Guarded catalog removal verified\n";return 0;
} catch(const std::exception &error) {std::cerr<<error.what()<<'\n';return 1;}
