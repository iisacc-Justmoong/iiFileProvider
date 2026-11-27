#include <iiFileProvider>
#include <filesystem>
#ifndef IIFILEPROVIDER_HAS_DOCUMENT_WORKFLOWS
#error "The installed native target did not export its document workflow capability"
#endif
int main() {
    const auto root = std::filesystem::current_path().lexically_normal();
    const auto result = iiFileProvider::native::NamedSaveDestination{}.execute(root, "example.txt", "text/plain", false);
    return result.ok && result.path == root / "example.txt" ? 0 : 1;
}
