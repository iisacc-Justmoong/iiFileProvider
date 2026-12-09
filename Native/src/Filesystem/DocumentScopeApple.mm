#include "DocumentScopeApple.h"
#import <Foundation/Foundation.h>
#import <TargetConditionals.h>

namespace iiFileProvider::native::document_scope {
void* acquire(const std::filesystem::path& expected, std::span<const std::byte> bookmark,
              std::string& code, std::string& message) {
    @autoreleasepool {
        NSData* data = [NSData dataWithBytes:bookmark.data() length:bookmark.size()];
        BOOL stale = NO;
        NSError* failure = nil;
#if TARGET_OS_OSX || TARGET_OS_MACCATALYST
        const auto options = NSURLBookmarkResolutionWithSecurityScope | NSURLBookmarkResolutionWithoutUI | NSURLBookmarkResolutionWithoutMounting;
#else
        // iOS bookmarks carry an ephemeral scope. Defer its implicit start so
        // this lease owns exactly one explicit start/stop pair.
        NSURLBookmarkResolutionOptions options;
        if (@available(iOS 14.2, tvOS 14.2, watchOS 7.2, *))
            options = NSURLBookmarkResolutionWithoutImplicitStartAccessing | NSURLBookmarkResolutionWithoutUI | NSURLBookmarkResolutionWithoutMounting;
        else {
            code = "unsupported_scope"; message = "A balanced bookmark scope requires iOS 14.2 or later";
            return nullptr;
        }
#endif
        NSURL* url = [NSURL URLByResolvingBookmarkData:data
            options:options
            relativeToURL:nil bookmarkDataIsStale:&stale error:&failure];
        if (!url || !url.isFileURL) {
            code = "invalid_bookmark";
            message = failure ? failure.localizedDescription.UTF8String : "Bookmark does not resolve to a local file";
            return nullptr;
        }
        if (stale) { code = "stale_bookmark"; message = "Bookmark must be refreshed by the application"; return nullptr; }
        const char* resolved = url.fileSystemRepresentation;
        if (!resolved || std::filesystem::path(resolved).lexically_normal() != expected) {
            code = "bookmark_path_mismatch"; message = "Resolved bookmark does not name the requested document"; return nullptr;
        }
        if (![url startAccessingSecurityScopedResource]) {
            code = "scope_denied"; message = "The operating system denied the security-scoped grant"; return nullptr;
        }
        return (__bridge_retained void*)url;
    }
}
void release(void* scope) noexcept {
    @autoreleasepool {
        NSURL* url = (__bridge_transfer NSURL*)scope;
        [url stopAccessingSecurityScopedResource];
    }
}
}
