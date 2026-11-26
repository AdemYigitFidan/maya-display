#pragma once

#include <cstdio>

#ifdef __ANDROID__
#include <android/log.h>
#define MAYA_LOG_(prio, ...) __android_log_print(prio, "MAYACLIENT", __VA_ARGS__)
#define MAYA_LOGI(...) MAYA_LOG_(ANDROID_LOG_INFO, __VA_ARGS__)
#define MAYA_LOGW(...) MAYA_LOG_(ANDROID_LOG_WARN, __VA_ARGS__)
#define MAYA_LOGE(...) MAYA_LOG_(ANDROID_LOG_ERROR, __VA_ARGS__)
#else
#define MAYA_LOG_(level, ...)                      \
  do {                                             \
    std::fprintf(stderr, "MAYACLIENT %s: ", level); \
    std::fprintf(stderr, __VA_ARGS__);             \
    std::fputc('\n', stderr);                      \
  } while (0)
#define MAYA_LOGI(...) MAYA_LOG_("I", __VA_ARGS__)
#define MAYA_LOGW(...) MAYA_LOG_("W", __VA_ARGS__)
#define MAYA_LOGE(...) MAYA_LOG_("E", __VA_ARGS__)
#endif
