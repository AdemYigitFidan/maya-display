#include <jni.h>

#include <cstring>
#include <unistd.h>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <media/NdkImageReader.h>

#include "core/au_pool.hpp"
#include "core/event.hpp"
#include "core/stats.hpp"
#include "decoder.hpp"
#include "log.hpp"
#include "session.hpp"

namespace {

using namespace maya::client;

// ---- instrumented self-test: product decoder path (AuPool -> AuQueue -> Decoder) into an
// offscreen AImageReader whose listener drains images. No EGL, no network, independent of Session.
// The JNI caller thread is the pool consumer (acquires slots); the decoder worker releases them.
constexpr size_t kSelfTestSlots = 4;
constexpr size_t kSelfTestSlotBytes = 2 * 1024 * 1024;
constexpr int kSelfTestPushTimeoutMs = 5000;

struct SelfTest final : DecoderEvents {
    Stats stats;
    AuPool pool{kSelfTestSlots, kSelfTestSlotBytes};
    AuQueue queue;
    Event au_ready;
    Decoder decoder{pool, queue, au_ready, stats, *this};
    AImageReader *reader = nullptr;
    // Slots acquired by the pusher but never queued. Only the decoder worker may release into the
    // pool while running, so they are parked here and released in end() after the worker is joined.
    std::mutex held_mu;
    std::vector<AuSlot *> held;

    void park(AuSlot *s) {
        std::lock_guard<std::mutex> lk(held_mu);
        held.push_back(s);
    }

    void on_decoder_idr_needed(uint32_t reason) override {
        MAYA_LOGW("selftest: decoder wants IDR (reason %u)", reason);
    }

    bool begin(int w, int h) {
        if (AImageReader_newWithUsage(w, h, AIMAGE_FORMAT_PRIVATE,
                                      AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE, 4,
                                      &reader) != AMEDIA_OK ||
            reader == nullptr) {
            reader = nullptr;
            return false;
        }
        AImageReader_ImageListener lst{};
        lst.context = nullptr;
        lst.onImageAvailable = [](void *, AImageReader *rd) {
            AImage *img = nullptr;
            if (AImageReader_acquireLatestImage(rd, &img) == AMEDIA_OK && img != nullptr)
                AImage_delete(img);
        };
        AImageReader_setImageListener(reader, &lst);
        ANativeWindow *win = nullptr;
        if (AImageReader_getWindow(reader, &win) != AMEDIA_OK || win == nullptr)
            return false;
        DecoderParams p;
        p.name = "c2.mtk.hevc.decoder.lowlatency";
        p.fallback_name = "c2.mtk.hevc.decoder";
        p.w = static_cast<uint16_t>(w);
        p.h = static_cast<uint16_t>(h);
        return decoder.start(p, win, MAYA_IDR_REASON_START);
    }

    // Idempotent: decoder first (joins the worker, releases queued slots), then the reader.
    void end() {
        decoder.stop();
        {
            std::lock_guard<std::mutex> lk(held_mu);
            for (AuSlot *s : held)
                pool.release(s);
            held.clear();
        }
        if (reader != nullptr) {
            AImageReader_setImageListener(reader, nullptr);
            AImageReader_delete(reader);
            reader = nullptr;
        }
    }

    ~SelfTest() override { end(); }
};

std::mutex g_st_mu;
std::shared_ptr<SelfTest> g_st;

std::shared_ptr<SelfTest> self_test() {
    std::lock_guard<std::mutex> lk(g_st_mu);
    return g_st;
}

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

JNIEXPORT jboolean JNICALL Java_dev_mayamirror_client_NativeBridge_selfTestBegin(JNIEnv *, jobject,
                                                                                jint w, jint h) {
    std::shared_ptr<SelfTest> old;
    {
        std::lock_guard<std::mutex> lk(g_st_mu);
        old = std::move(g_st);
    }
    old.reset(); // tear down a previous run first
    auto st = std::make_shared<SelfTest>();
    if (!st->begin(w, h)) {
        MAYA_LOGE("selftest: begin(%d,%d) failed", w, h);
        st->end();
        return JNI_FALSE;
    }
    std::lock_guard<std::mutex> lk(g_st_mu);
    g_st = std::move(st);
    return JNI_TRUE;
}

JNIEXPORT jboolean JNICALL Java_dev_mayamirror_client_NativeBridge_selfTestPush(
    JNIEnv *env, jobject, jbyteArray buf, jint off, jint len, jboolean keyframe, jint seq) {
    auto st = self_test();
    if (!st || buf == nullptr || off < 0 || len <= 0 ||
        static_cast<size_t>(len) > kSelfTestSlotBytes ||
        static_cast<int64_t>(off) + len > env->GetArrayLength(buf))
        return JNI_FALSE;
    AuSlot *s = st->pool.acquire_wait(kSelfTestPushTimeoutMs);
    if (s == nullptr) {
        MAYA_LOGE("selftest: push seq %d timed out waiting for a slot", seq);
        return JNI_FALSE;
    }
    env->GetByteArrayRegion(buf, off, len, reinterpret_cast<jbyte *>(s->data));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        st->park(s);
        return JNI_FALSE;
    }
    s->size = static_cast<uint32_t>(len);
    s->seq = static_cast<uint32_t>(seq);
    s->flags = keyframe == JNI_TRUE ? MAYA_FLAG_KEYFRAME : 0;
    s->t_recv_us = s->t_capture_us = now_us();
    const uint64_t deadline = now_us() + kSelfTestPushTimeoutMs * 1000ull;
    while (!st->queue.try_push(s)) {
        if (now_us() >= deadline) {
            MAYA_LOGE("selftest: push seq %d timed out waiting for queue space", seq);
            st->park(s);
            return JNI_FALSE;
        }
        st->au_ready.signal();
        usleep(1000);
    }
    st->stats.recv.fetch_add(1, std::memory_order_relaxed);
    st->au_ready.signal();
    return JNI_TRUE;
}

JNIEXPORT void JNICALL Java_dev_mayamirror_client_NativeBridge_selfTestInjectError(
    JNIEnv *, jobject, jboolean fatal) {
    if (auto st = self_test())
        st->decoder.inject_error_for_test(fatal == JNI_TRUE);
}

JNIEXPORT jintArray JNICALL Java_dev_mayamirror_client_NativeBridge_selfTestResult(JNIEnv *env,
                                                                                  jobject) {
    jint v[4] = {0, 0, 0, 0};
    if (auto st = self_test()) {
        v[0] = static_cast<jint>(st->stats.decoded.load());
        v[1] = static_cast<jint>(st->decoder.errors.load());
        v[2] = static_cast<jint>(st->decoder.recoveries.load());
        v[3] = static_cast<jint>(st->stats.dropped.load());
    }
    jintArray arr = env->NewIntArray(4);
    if (arr != nullptr)
        env->SetIntArrayRegion(arr, 0, 4, v);
    return arr;
}

JNIEXPORT void JNICALL Java_dev_mayamirror_client_NativeBridge_selfTestEnd(JNIEnv *, jobject) {
    std::shared_ptr<SelfTest> st;
    {
        std::lock_guard<std::mutex> lk(g_st_mu);
        st = std::move(g_st);
    }
    if (st)
        st->end(); // the destructor repeats it harmlessly
}

} // extern "C"
