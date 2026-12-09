#pragma once
#include <cstddef>
#include <filesystem>
#include <span>
#include <string>

namespace iiFileProvider::native::document_scope {
/// Resolves and starts the caller's security-scoped bookmark. The returned
/// opaque retained URL is owned by the caller and must be passed to release.
/// No UI is shown and a stale bookmark or path mismatch is an explicit error.
void* acquire(const std::filesystem::path& expected, std::span<const std::byte> bookmark,
              std::string& code, std::string& message);
/// Balances a successful acquire exactly once; null is not accepted.
void release(void* scope) noexcept;
}
