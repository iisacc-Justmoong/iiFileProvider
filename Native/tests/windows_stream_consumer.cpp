#include "iiFileProviderStorage.h"
#include <filesystem>
#include <fstream>

bool writeWithStaticLibrary(const std::filesystem::path &);

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    const auto root = std::filesystem::path(argv[1]);
    const auto first = root / "provider-stream.txt";
    const auto second = root / "static-stream.txt";
    const auto third = root / "provider-read-write.txt";
    {
        iiFileProvider::native::OutputFile stream(first, std::ios::binary);
        stream << "provider";
        if (!stream.is_open() || !stream) return 3;
        stream.close();
        if (!stream) return 4;
    }
    if (!writeWithStaticLibrary(second)) return 5;
    {
        iiFileProvider::native::ReadWriteFile stream;
        stream.open(third, std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc);
        if (!stream.is_open()) return 6;
        stream << "readwrite";
        stream.seekg(0);
        std::string value;
        stream >> value;
        stream.close();
        if (value != "readwrite" || !stream) return 7;
    }
    std::ifstream a(first, std::ios::binary), b(second, std::ios::binary);
    std::string left, right;
    a >> left; b >> right;
    return left == "provider" && right == "static" ? 0 : 8;
}
