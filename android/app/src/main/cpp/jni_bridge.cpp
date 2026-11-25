#include <jni.h>

#include <string>

#include "log.hpp"
#include "session.hpp"

namespace {

// Intentionally leaked: avoids static-destruction ordering issues with live threads at process exit.
maya::client::Session &session() {
    static maya::client::Session *s = new maya::client::Session();
    return *s;
}

} // namespace

extern "C" {

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM * /*vm*/, void * /*reserved*/) {
    MAYA_LOGI("libmayaclient loaded");
    return JNI_VERSION_1_6;
}

JNIEXPORT jboolean JNICALL Java_dev_mayamirror_client_NativeBridge_start(JNIEnv *env, jobject,
                                                                         jstring caps) {
    if (caps == nullptr)
        return JNI_FALSE;
    const char *utf = env->GetStringUTFChars(caps, nullptr);
    if (utf == nullptr)
        return JNI_FALSE;
    std::string json(utf);
    env->ReleaseStringUTFChars(caps, utf);
    return session().start(std::move(json)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_dev_mayamirror_client_NativeBridge_stop(JNIEnv *, jobject) {
    session().stop();
}

JNIEXPORT void JNICALL Java_dev_mayamirror_client_NativeBridge_surfaceCreated(JNIEnv *env, jobject,
                                                                              jobject surface) {
    session().set_surface(env, surface);
}

JNIEXPORT void JNICALL Java_dev_mayamirror_client_NativeBridge_surfaceDestroyed(JNIEnv *env,
                                                                                jobject) {
    session().set_surface(env, nullptr);
}

JNIEXPORT void JNICALL Java_dev_mayamirror_client_NativeBridge_setOverlay(JNIEnv *, jobject,
                                                                          jboolean enabled) {
    session().set_overlay(enabled == JNI_TRUE);
}

JNIEXPORT void JNICALL Java_dev_mayamirror_client_NativeBridge_setDisplayMode(JNIEnv *, jobject,
                                                                              jint w, jint h,
                                                                              jint hz) {
    session().set_display_mode(static_cast<uint16_t>(w), static_cast<uint16_t>(h),
                               static_cast<uint16_t>(hz));
}

JNIEXPORT jstring JNICALL Java_dev_mayamirror_client_NativeBridge_lastStatsLine(JNIEnv *env,
                                                                                jobject) {
    return env->NewStringUTF(session().last_stats_line().c_str());
}

} // extern "C"
