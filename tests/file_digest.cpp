#include <FileDigest.h>
#include <FileOperations.h>
#include <PathInfo.h>
#include <chrono>
#include <iiFileProviderNative.h>
#include <stdexcept>

/// The project runner supplies an isolated, disposable directory.
int main(int argc, char** argv) {
    using namespace iiFileProvider::native;
    if (argc != 2) return 2;
    const auto path = std::filesystem::path(argv[1]) / "digest";
    std::string data(131077, 'x');
    data[65537] = 0;
    using namespace std::chrono;
    const auto before = floor<milliseconds>(system_clock::now()).time_since_epoch().count();
    File::create(path, data);
    const auto modified = iiFileProvider::fsio::PathInfo(iiFileProvider::fsio::text(path)).modifiedMillis();
    const auto after = floor<milliseconds>(system_clock::now()).time_since_epoch().count();
    if (!modified || *modified < before-2000 || *modified > after+2000)
        throw std::runtime_error("Modification time does not use Unix milliseconds");
    if (iiFileProvider::fsio::PathInfo(iiFileProvider::fsio::text(path.parent_path()/"absent")).modifiedMillis())
        throw std::runtime_error("Missing path has a timestamp");
    if (sha256File(path) != sha256(data)) throw std::runtime_error("Invalid file digest");
    namespace io = iiFileProvider::fsio;
    auto root=path.parent_path();
    auto copy=root/"duplicate";
    if(!io::confined(root,copy) || io::confined(root,root/".."/"outside"))
        throw std::runtime_error("Invalid containment test");
    if(!io::copyFile(path,copy) || io::copyFile(path,copy) || File::read(copy)!=data)
        throw std::runtime_error("Invalid exclusive copy");
    File::write(copy, "old");
    if(io::copyFile(path,copy,true,65536) || File::read(copy)!="old")
        throw std::runtime_error("Limit failure replaced a file");
    if(!io::copyFile(path,copy,true) || File::read(copy)!=data)
        throw std::runtime_error("Invalid replacement");
    std::error_code ec;
    auto link=root/"redirect";
    std::filesystem::create_directory_symlink(root,link,ec);
    if(!ec && (io::confined(root,link/"digest") || io::ordinary(link,true)))
        throw std::runtime_error("Redirect followed");
    if(io::text(io::path("한글/경로"))!="한글/경로") throw std::runtime_error("UTF-8 lost");
    int calls=0;
    try { (void)sha256FileChecked(path,[&]{return ++calls==3;}); return 1; }
    catch(const FileError&) { if(calls!=3) return 2; }
    std::stop_source source;
    source.request_stop();
    try { (void)sha256File(path, source.get_token()); }
    catch (const FileError&) { return 0; }
    return 1;
}
