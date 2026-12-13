#include <FileCatalog.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
using namespace iiFileProvider;

void require(bool value, const char *message) {
    if (!value) throw std::runtime_error(message);
}

int main(int argc, char **argv) try {
    require(argc == 2, "A private test workspace is required");
    auto root = fs::absolute(fs::path(argv[1])) / fs::path(u8"사용자.📁");
    while (root.native().size() < 175) root /= "segment-xy";
    const auto files = root / "Files";
    const auto classifications = root / ".society-runtime" / "classifications" / "models" / "Checkpoint";
    require(classifications.native().size() < 245, "Fixture parent is unexpectedly long");
    require((classifications / ".iifile-stage-0123456789abcdef0123456789abcdef").native().size() >= 260,
            "Fixture stage does not exceed the Win32 legacy path limit");
    fs::create_directories(files);
    fs::create_directories(classifications);
    { std::ofstream file(files / "asset.bin", std::ios::binary); file << "preserved payload"; require(bool(file), "Cannot create fixture asset"); }
    FileCatalog catalog(files, FileCatalog::Access::Create, classifications);
    FileMetadata metadata; metadata.title = "First title";
    const auto created = catalog.registerFile("asset.bin", metadata);
    if (!created.metadataWritten) throw std::runtime_error(created.metadataError);
    require(fs::is_regular_file(classifications / "asset.bin.iisacc.json"), "Classification was not published");
    metadata.title = "Updated title";
    const auto updated = catalog.updateMetadata(created.file.key, created.file.revision, metadata);
    if (!updated.metadataWritten) throw std::runtime_error(updated.metadataError);
    const auto current = catalog.lookup(created.file.key);
    require(current && current->metadata.title == "Updated title", "Updated classification was not retained");
    const auto body = catalog.read(created.file.key, 0, 64);
    require(std::string(reinterpret_cast<const char *>(body.bytes.data()), body.bytes.size()) == "preserved payload",
            "Original asset changed");
    const auto longName = std::string(70, 'x') + ".bin";
    const auto longClassification = classifications / (longName + ".iisacc.json");
    require(longClassification.native().size() >= 260, "Fixture destination does not exceed the Win32 legacy path limit");
    { std::ofstream file(files / longName, std::ios::binary); file << "long-name payload"; require(bool(file), "Cannot create long-name fixture asset"); }
    metadata.title = "Long name";
    const auto longCreated = catalog.registerFile(longName, metadata);
    if (!longCreated.metadataWritten) throw std::runtime_error(longCreated.metadataError);
    metadata.title = "Long name updated";
    const auto longUpdated = catalog.updateMetadata(longCreated.file.key, longCreated.file.revision, metadata);
    if (!longUpdated.metadataWritten) throw std::runtime_error(longUpdated.metadataError);
    const auto longCurrent = catalog.lookup(longCreated.file.key);
    require(longCurrent && longCurrent->metadata.title == "Long name updated", "Long destination update was not retained");
    const auto longBody = catalog.read(longCreated.file.key, 0, 64);
    require(std::string(reinterpret_cast<const char *>(longBody.bytes.data()), longBody.bytes.size()) == "long-name payload",
            "Long-name asset changed");
    for (const auto &entry : fs::directory_iterator(classifications))
        require(!entry.path().filename().string().starts_with(".iifile-stage-"), "A staging file was left behind");
    std::cout << "Long Unicode catalog publication and replacement verified\n";
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
