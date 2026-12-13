#include <filesystem>
#include <fstream>

bool writeWithStaticLibrary(const std::filesystem::path &path) {
    {
        std::ofstream stream(path, std::ios::binary);
        stream << "static";
        if (!stream.is_open() || !stream) return false;
    }
    std::fstream stream(path, std::ios::binary | std::ios::in | std::ios::out);
    return stream.is_open() && bool(stream);
}
