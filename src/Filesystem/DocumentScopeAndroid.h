#pragma once
#include <string>
#include <string_view>

namespace iiFileProvider::native::document_scope {
struct AndroidDocumentScope;
/// Borrows the current thread's JNIEnv and ContentResolver for this call. The
/// returned scope owns a global ParcelFileDescriptor reference and a borrowed
/// native fd. closeAndroidUri consumes it; no app-wide URI grant is revoked.
AndroidDocumentScope* openAndroidUri(void* environment, void* resolver, std::string_view uri,
    std::string_view mode, int& descriptor, std::string& code, std::string& message);
/// Closes the parcel normally or signals an explicit UTF-8 failure to its peer.
/// Consumes the scope even on error and reports JNI or provider close failures.
bool closeAndroidUri(AndroidDocumentScope* scope, std::string_view failure, bool checkPeer,
                     std::string& code, std::string& message);
}
