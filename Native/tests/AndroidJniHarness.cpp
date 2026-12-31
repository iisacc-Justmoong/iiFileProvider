#include "../../src/Filesystem/DocumentScopeAndroid.h"
#include <jni.h>
#include <fcntl.h>
#include <unistd.h>
#include <string>
#include <thread>

namespace {
void diagnostics(JNIEnv* env, jobjectArray output, const std::string& code, const std::string& message) {
    jstring codeText = env->NewStringUTF(code.c_str());
    jclass stringType = env->FindClass("java/lang/String");
    jmethodID constructor = env->GetMethodID(stringType, "<init>", "([BLjava/lang/String;)V");
    jbyteArray bytes = env->NewByteArray(static_cast<jsize>(message.size()));
    if (!message.empty()) env->SetByteArrayRegion(bytes, 0, static_cast<jsize>(message.size()),
        reinterpret_cast<const jbyte*>(message.data()));
    jstring charset = env->NewStringUTF("UTF-8");
    auto messageText = static_cast<jstring>(env->NewObject(stringType, constructor, bytes, charset));
    env->SetObjectArrayElement(output, 0, codeText);
    env->SetObjectArrayElement(output, 1, messageText);
    env->DeleteLocalRef(codeText); env->DeleteLocalRef(messageText); env->DeleteLocalRef(charset);
    env->DeleteLocalRef(bytes); env->DeleteLocalRef(stringType);
}
}
extern "C" JNIEXPORT jint JNICALL
Java_com_iisacc_iifileprovider_test_ScopeHarness_nativeOpen(JNIEnv* env, jclass, jstring path) {
    const char* value = env->GetStringUTFChars(path, nullptr);
    if (!value) return -1;
    const int descriptor = ::open(value, O_RDWR | O_CLOEXEC);
    env->ReleaseStringUTFChars(path, value);
    return descriptor;
}
extern "C" JNIEXPORT jint JNICALL
Java_com_iisacc_iifileprovider_test_ScopeHarness_nativeClose(JNIEnv*, jclass, jint descriptor) { return ::close(descriptor); }
extern "C" JNIEXPORT jboolean JNICALL
Java_com_iisacc_iifileprovider_test_ScopeHarness_nativeValid(JNIEnv*, jclass, jint descriptor) { return ::fcntl(descriptor, F_GETFD) >= 0; }
extern "C" JNIEXPORT jlong JNICALL
Java_com_iisacc_iifileprovider_test_ScopeHarness_nativeAcquire(JNIEnv* env, jclass, jobject resolver,
    jstring uri, jstring mode, jintArray output, jobjectArray errors) {
    const char* text = env->GetStringUTFChars(uri, nullptr);
    if (!text) return 0;
    const char* modeText = env->GetStringUTFChars(mode, nullptr);
    if (!modeText) { env->ReleaseStringUTFChars(uri, text); return 0; }
    std::string code, message;
    int descriptor = -1;
    auto* scope = iiFileProvider::native::document_scope::openAndroidUri(env, resolver, text, modeText, descriptor, code, message);
    env->ReleaseStringUTFChars(mode, modeText); env->ReleaseStringUTFChars(uri, text);
    const jint result = descriptor;
    env->SetIntArrayRegion(output, 0, 1, &result);
    diagnostics(env, errors, code, message);
    return reinterpret_cast<jlong>(scope);
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_iisacc_iifileprovider_test_ScopeHarness_nativeRelease(JNIEnv* env, jclass, jlong raw,
    jbyteArray failure, jboolean checkPeer, jobjectArray errors) {
    const auto length = env->GetArrayLength(failure);
    std::string reason(static_cast<std::size_t>(length), '\0');
    if (length) env->GetByteArrayRegion(failure, 0, length, reinterpret_cast<jbyte*>(reason.data()));
    std::string code, message;
    auto* scope = reinterpret_cast<iiFileProvider::native::document_scope::AndroidDocumentScope*>(raw);
    const bool ok = iiFileProvider::native::document_scope::closeAndroidUri(scope, reason, checkPeer, code, message);
    diagnostics(env, errors, code, message);
    return ok;
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_iisacc_iifileprovider_test_ScopeHarness_nativeReleaseWorker(JNIEnv* env, jclass, jlong raw,
    jbyteArray failure, jboolean checkPeer, jobjectArray errors) {
    const auto length = env->GetArrayLength(failure);
    std::string reason(static_cast<std::size_t>(length), '\0');
    if (length) env->GetByteArrayRegion(failure, 0, length, reinterpret_cast<jbyte*>(reason.data()));
    std::string code, message;
    bool ok = false;
    auto* scope = reinterpret_cast<iiFileProvider::native::document_scope::AndroidDocumentScope*>(raw);
    std::thread worker([&] { ok = iiFileProvider::native::document_scope::closeAndroidUri(scope, reason, checkPeer, code, message); });
    worker.join();
    diagnostics(env, errors, code, message);
    return ok;
}
