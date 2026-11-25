#include <jni.h>

#include "log.hpp"

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* /*vm*/, void* /*reserved*/) {
  MAYA_LOGI("libmayaclient loaded");
  return JNI_VERSION_1_6;
}
