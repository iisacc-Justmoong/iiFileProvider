#include <DocumentWorkflows.h>
#include <filesystem>
#include <fstream>
#include <iostream>

int main() {
    iiFileProvider::native::ScopedDocumentAccessLease lease;
    const auto result = lease.execute({});
    if (result.ok || result.code != "unsupported_lock") {
        std::cerr << "WebAssembly must not report a non-enforcing flock as a valid lease\n";
        return 1;
    }
    std::ofstream("/iifp-stage.bin", std::ios::binary) << "payload";
    const auto commit = iiFileProvider::native::AtomicOutputCommit{}.execute("/iifp-stage.bin", "/iifp-final.bin", false);
    if (commit.ok || commit.code != "unsupported_operation" ||
        !std::filesystem::exists("/iifp-stage.bin") || std::filesystem::exists("/iifp-final.bin")) {
        std::cerr << "WebAssembly must preserve the stage when atomic commit is unavailable\n";
        return 1;
    }
    return 0;
}
