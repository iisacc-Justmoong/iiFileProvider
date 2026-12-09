#include "DocumentScopeAndroid.h"
#include <jni.h>
#include <utf8proc.h>
#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace iiFileProvider::native::document_scope {
/// Owns a global JNI reference, permitting release on a different attached
/// thread. The VM must remain alive for the lifetime of this value.
struct AndroidDocumentScope { JavaVM* vm; jobject parcel; };
namespace {
// JNI's modified UTF-8 is not valid standard UTF-8 for supplementary Unicode
// characters. Decode the Java UTF-16 string before returning diagnostics.
std::string javaUtf8(JNIEnv* env, jstring value) {
    const auto length = env->GetStringLength(value);
    const jchar* units = env->GetStringChars(value, nullptr);
    if (!units) return {};
    std::string output;
    try {
        for (jsize index = 0; index < length; ++index) {
            utf8proc_int32_t character = units[index];
            if (character >= 0xd800 && character <= 0xdbff && index + 1 < length &&
                units[index + 1] >= 0xdc00 && units[index + 1] <= 0xdfff) {
                character = 0x10000 + ((character - 0xd800) << 10) + (units[++index] - 0xdc00);
            } else if (character >= 0xd800 && character <= 0xdfff) character = 0xfffd;
            utf8proc_uint8_t encoded[4];
            const auto count = utf8proc_encode_char(character, encoded);
            output.append(reinterpret_cast<const char*>(encoded), static_cast<std::size_t>(count));
        }
    } catch (...) { env->ReleaseStringChars(value, units); throw; }
    env->ReleaseStringChars(value, units);
    return output;
}
// Convert a pending Java exception to a value and clear it before returning to
// a native client; no local JNI reference escapes the executing thread.
bool exception(JNIEnv* env, std::string& message) {
    if (!env->ExceptionCheck()) return false;
    jthrowable failure = env->ExceptionOccurred();
    env->ExceptionClear();
    message = "Android document provider rejected the request";
    if (!failure) return true;
    jclass type = env->GetObjectClass(failure);
    if (type) {
        jmethodID toString = env->GetMethodID(type, "toString", "()Ljava/lang/String;");
        if (toString && !env->ExceptionCheck()) {
            auto description = static_cast<jstring>(env->CallObjectMethod(failure, toString));
            if (!env->ExceptionCheck() && description) {
                auto text = javaUtf8(env, description);
                if (!env->ExceptionCheck()) message = std::move(text);
                env->DeleteLocalRef(description);
            }
        }
        env->DeleteLocalRef(type);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(failure);
    return true;
}
// Preserve the provider's reliable close protocol on all acquisition failures.
void closeParcel(JNIEnv* env, jobject parcel) {
    jclass type = env->GetObjectClass(parcel);
    if (env->ExceptionCheck()) { env->ExceptionClear(); return; }
    if (!type) return;
    jmethodID close = env->GetMethodID(type, "close", "()V");
    if (!env->ExceptionCheck() && close) env->CallVoidMethod(parcel, close);
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(type);
}
// JNI's modified UTF-8 cannot encode supplementary characters directly.
// Convert explicitly so a provider receives the original Unicode error text.
jstring javaString(JNIEnv* env, std::string_view text) {
    std::vector<jchar> units;
    const auto* bytes = reinterpret_cast<const utf8proc_uint8_t*>(text.data());
    std::size_t position = 0;
    while (position < text.size()) {
        utf8proc_int32_t character = 0;
        const auto count = utf8proc_iterate(bytes + position,
            static_cast<utf8proc_ssize_t>(text.size() - position), &character);
        if (count < 0) { character = 0xfffd; ++position; }
        else position += static_cast<std::size_t>(count);
        if (character <= 0xffff) units.push_back(static_cast<jchar>(character));
        else {
            character -= 0x10000;
            units.push_back(static_cast<jchar>(0xd800 + (character >> 10)));
            units.push_back(static_cast<jchar>(0xdc00 + (character & 0x3ff)));
        }
    }
    return env->NewString(units.data(), static_cast<jsize>(units.size()));
}
}
AndroidDocumentScope* openAndroidUri(void* environment, void* resolver, std::string_view uri,
    std::string_view modeName, int& descriptor, std::string& code, std::string& message) {
    descriptor = -1;
    auto* env = static_cast<JNIEnv*>(environment);
    auto object = static_cast<jobject>(resolver);
    if (!env || !object) { code = "invalid_request"; message = "Current JNIEnv and ContentResolver are required"; return nullptr; }
    if (!uri.starts_with("content://") || std::any_of(uri.begin(), uri.end(),
        [](unsigned char c) { return c < 33 || c > 126; })) {
        code = "invalid_uri"; message = "A percent-encoded content URI is required"; return nullptr;
    }
    if (modeName != "r" && modeName != "w" && modeName != "wa" && modeName != "wt" && modeName != "rw" && modeName != "rwt") {
        code = "invalid_mode"; message = "Unknown Android document open mode"; return nullptr;
    }
    JavaVM* vm = nullptr;
    if (env->GetJavaVM(&vm) != JNI_OK || !vm) { code = "scope_denied"; message = "Cannot obtain the current Java VM"; return nullptr; }
    code = "scope_denied"; message = "Cannot access the Android document";
    jclass uriType = env->FindClass("android/net/Uri");
    if (exception(env, message) || !uriType) return nullptr;
    jmethodID parse = env->GetStaticMethodID(uriType, "parse", "(Ljava/lang/String;)Landroid/net/Uri;");
    if (exception(env, message) || !parse) { env->DeleteLocalRef(uriType); return nullptr; }
    const std::string uriText(uri);
    jstring uriString = env->NewStringUTF(uriText.c_str());
    if (exception(env, message) || !uriString) { env->DeleteLocalRef(uriType); return nullptr; }
    jobject parsed = env->CallStaticObjectMethod(uriType, parse, uriString);
    env->DeleteLocalRef(uriString); env->DeleteLocalRef(uriType);
    if (exception(env, message) || !parsed) return nullptr;
    jclass resolverType = env->GetObjectClass(object);
    if (exception(env, message) || !resolverType) { env->DeleteLocalRef(parsed); return nullptr; }
    jmethodID open = env->GetMethodID(resolverType, "openFileDescriptor", "(Landroid/net/Uri;Ljava/lang/String;)Landroid/os/ParcelFileDescriptor;");
    env->DeleteLocalRef(resolverType);
    if (exception(env, message) || !open) { env->DeleteLocalRef(parsed); return nullptr; }
    const std::string modeText(modeName);
    jstring mode = env->NewStringUTF(modeText.c_str());
    if (exception(env, message) || !mode) { env->DeleteLocalRef(parsed); return nullptr; }
    jobject parcel = env->CallObjectMethod(object, open, parsed, mode);
    env->DeleteLocalRef(parsed); env->DeleteLocalRef(mode);
    if (exception(env, message) || !parcel) return nullptr;
    jclass descriptorType = env->GetObjectClass(parcel);
    if (exception(env, message) || !descriptorType) { closeParcel(env, parcel); env->DeleteLocalRef(parcel); return nullptr; }
    jmethodID getFd = env->GetMethodID(descriptorType, "getFd", "()I");
    env->DeleteLocalRef(descriptorType);
    if (exception(env, message) || !getFd) { closeParcel(env, parcel); env->DeleteLocalRef(parcel); return nullptr; }
    const jint fd = env->CallIntMethod(parcel, getFd);
    if (exception(env, message) || fd < 0) { closeParcel(env, parcel); env->DeleteLocalRef(parcel); return nullptr; }
    jobject global = env->NewGlobalRef(parcel);
    if (exception(env, message) || !global) { closeParcel(env, parcel); env->DeleteLocalRef(parcel); return nullptr; }
    env->DeleteLocalRef(parcel);
    try {
        auto scope = std::make_unique<AndroidDocumentScope>(vm, global);
        descriptor = fd; code.clear(); message.clear();
        return scope.release();
    } catch (...) {
        closeParcel(env, global); env->DeleteGlobalRef(global); throw;
    }
}
bool closeAndroidUri(AndroidDocumentScope* value, std::string_view failure, bool checkPeer,
                     std::string& code, std::string& message) {
    std::unique_ptr<AndroidDocumentScope> scope(value);
    if (!scope) { code = "invalid_request"; message = "Android scope is absent"; return false; }
    JNIEnv* env = nullptr;
    bool attached = false;
    const auto state = scope->vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (state == JNI_EDETACHED) {
#ifdef __ANDROID__
        const auto result = scope->vm->AttachCurrentThread(&env, nullptr);
#else
        const auto result = scope->vm->AttachCurrentThread(reinterpret_cast<void**>(&env), nullptr);
#endif
        if (result == JNI_OK) attached = true;
    }
    if (!env) { code = "scope_release_failed"; message = "Cannot attach to the document's Java VM"; return false; }
    struct ReferenceGuard {
        JavaVM* vm; JNIEnv* env; jobject parcel; bool attached;
        ~ReferenceGuard() { env->DeleteGlobalRef(parcel); if (attached) vm->DetachCurrentThread(); }
    } reference{scope->vm, env, scope->parcel, attached};
    bool ok = true;
    bool peerOk = true;
    bool signalOk = true;
    std::string peerCode = "peer_error", peerMessage;
    jclass type = nullptr;
    try {
        type = env->GetObjectClass(scope->parcel);
        if (exception(env, message) || !type) ok = false;
        if (ok && (checkPeer || !failure.empty())) {
            jmethodID canDetect = env->GetMethodID(type, "canDetectErrors", "()Z");
            if (exception(env, peerMessage) || !canDetect) {
                if (checkPeer) peerOk = false;
                if (!failure.empty()) signalOk = false;
            }
            else {
                const auto detectable = env->CallBooleanMethod(scope->parcel, canDetect);
                if (exception(env, peerMessage)) {
                    if (checkPeer) peerOk = false;
                    if (!failure.empty()) signalOk = false;
                }
                else if (!detectable) {
                    if (checkPeer) { peerOk = false; peerCode = "peer_check_unavailable"; }
                    if (!failure.empty()) signalOk = false;
                    peerMessage = "The provider does not support reliable peer-error detection";
                } else if (checkPeer) {
                    jmethodID check = env->GetMethodID(type, "checkError", "()V");
                    if (exception(env, peerMessage) || !check) peerOk = false;
                    else { env->CallVoidMethod(scope->parcel, check); if (exception(env, peerMessage)) peerOk = false; }
                }
            }
        }
        if (ok) {
            const bool failed = !failure.empty();
            jmethodID close = env->GetMethodID(type, failed ? "closeWithError" : "close", failed ? "(Ljava/lang/String;)V" : "()V");
            if (exception(env, message) || !close) ok = false;
            else if (failed) {
                jstring reason = javaString(env, failure);
                if (exception(env, message) || !reason) ok = false;
                else { env->CallVoidMethod(scope->parcel, close, reason); env->DeleteLocalRef(reason); if (exception(env, message)) ok = false; }
            } else { env->CallVoidMethod(scope->parcel, close); if (exception(env, message)) ok = false; }
        }
    } catch (const std::exception& error) { ok = false; message = error.what(); }
    catch (...) { ok = false; message = "Unexpected Android document close failure"; }
    if (!ok) closeParcel(env, scope->parcel);
    if (type) env->DeleteLocalRef(type);
    if (!ok) { code = "close_failed"; return false; }
    if (!signalOk) { code = "error_signal_unavailable"; message = peerMessage.empty() ? "Cannot signal provider failure" : std::move(peerMessage); return false; }
    if (!peerOk) { code = std::move(peerCode); message = peerMessage.empty() ? "Cannot check provider peer" : std::move(peerMessage); return false; }
    code.clear(); message.clear(); return true;
}
}
