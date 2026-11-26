// Hardware tests for the encode path (label "hw"). HwVa only opens the render node:
// no virtual output, no CAP_SYS_ADMIN needed. HwConvert needs the virtual output (TearFree on),
// the edid_firmware parameter and CAP_SYS_ADMIN, like the S06 HwCapture tests.
#include <gtest/gtest.h>

#include <chrono>
#include <set>
#include <thread>

#include "clock.hpp"
#include "drm_device.hpp"
#include "hevc_headers.hpp"
#include "hw_common.hpp"
#include "kms_plane_capture.hpp"
#include "va_context.hpp"
#include "va_dmabuf_converter.hpp"

namespace maya {
namespace {

TEST(HwVa, OpenAndCaps) {
    auto dev = DrmDevice::open_amd_with_connector(hw::connector_name());
    ASSERT_TRUE(dev.ok()) << dev.error().message;
    const std::string node = dev.value().render_node_path();
    ASSERT_FALSE(node.empty());

    auto va = VaContext::open(node);
    ASSERT_TRUE(va.ok()) << va.error().message;
    const VaCaps &c = va.value().caps();
    std::printf("VA vendor: %s (VA-API %d.%d)\n", c.vendor.c_str(), c.va_major, c.va_minor);
    EXPECT_NE(va.value().display(), nullptr);
    EXPECT_TRUE(c.hevc_enc);
    EXPECT_TRUE(c.cqp);
    EXPECT_TRUE(c.vpp);
    EXPECT_TRUE(c.packed_headers_seq);
    EXPECT_TRUE(c.packed_headers_slice);
    EXPECT_EQ(c.quality_range, 32u);
    EXPECT_TRUE(check_encode_requirements(c).ok());
}

class HwConvert : public ::testing::Test {
  protected:
    void SetUp() override {
        auto r = hw::open_all();
        ASSERT_TRUE(r.ok()) << r.error().message;
        env = std::move(r).value();
    }

    // enable + TearFree on + settle, then capture + VA + converter for the active mode.
    void bring_up() {
        using namespace std::chrono_literals;
        ASSERT_TRUE(env->out->enable().ok());
        ASSERT_TRUE(env->out->set_tearfree(true).ok());
        std::this_thread::sleep_for(1500ms);
        auto rp = env->resolve_path();
        ASSERT_TRUE(rp.ok()) << rp.error().message;
        auto m = env->out->current_mode();
        ASSERT_TRUE(m.ok()) << m.error().message;
        auto cap = KmsPlaneCapture::create(*env->drm, env->path);
        ASSERT_TRUE(cap.ok()) << cap.error().message;
        capture = std::make_unique<KmsPlaneCapture>(std::move(cap).value());
        auto v = VaContext::open(env->drm->render_node_path());
        ASSERT_TRUE(v.ok()) << v.error().message;
        va = std::make_unique<VaContext>(std::move(v).value());
        const Size cs = coded_size(static_cast<uint32_t>(m.value().width),
                                   static_cast<uint32_t>(m.value().height));
        auto c = VaDmabufConverter::create(*va, {static_cast<uint32_t>(m.value().width),
                                                 static_cast<uint32_t>(m.value().height), cs.w,
                                                 cs.h, true});
        ASSERT_TRUE(c.ok()) << c.error().message;
        conv = std::move(c).value();
        capture->cache().set_on_evict([this](uint32_t id) { conv->on_evict(id); });
    }

    // Declaration order = reverse destruction: converter (VA objects) before the VA display,
    // capture before the output guard in env.
    std::unique_ptr<hw::Env> env;
    std::unique_ptr<KmsPlaneCapture> capture;
    std::unique_ptr<VaContext> va;
    std::unique_ptr<VaDmabufConverter> conv;
};

TEST_F(HwConvert, ImportOnceThenCacheHit) {
    ASSERT_NO_FATAL_FAILURE(bring_up());
    std::set<uint32_t> fbs;
    uint32_t hits_with_import = 0;
    for (int i = 0; i < 120; ++i) {
        auto f = capture->capture_current(now_us());
        ASSERT_TRUE(f.ok()) << "frame " << i << ": " << f.error().message;
        const bool is_new = fbs.insert(f.value().fb_id).second;
        auto s = conv->to_nv12(f.value());
        ASSERT_TRUE(s.ok()) << "frame " << i << ": " << s.error().message;
        if (!is_new && conv->last_timing().import_us != 0)
            ++hits_with_import;
        std::this_thread::sleep_for(std::chrono::milliseconds(7)); // ~1 vblank at 144 Hz
    }
    std::printf("fb_unique=%zu imports=%llu cached=%zu\n", fbs.size(),
                static_cast<unsigned long long>(conv->imports()), conv->cached());
    EXPECT_GE(fbs.size(), 1u);
    EXPECT_LE(fbs.size(), 4u);
    EXPECT_EQ(conv->imports(), fbs.size());
    EXPECT_EQ(hits_with_import, 0u) << "cache hit reported a non-zero import time";
}

TEST_F(HwConvert, EvictThenReimportSameFbId) {
    ASSERT_NO_FATAL_FAILURE(bring_up());
    auto a = capture->capture_current(now_us());
    ASSERT_TRUE(a.ok()) << a.error().message;
    ASSERT_TRUE(conv->to_nv12(a.value()).ok());
    EXPECT_EQ(conv->imports(), 1u);
    EXPECT_EQ(conv->cached(), 1u);

    capture->invalidate(); // clears the FbCache -> on_evict -> converter drops the surface
    EXPECT_EQ(conv->cached(), 0u);
    EXPECT_EQ(conv->evictions(), 1u);

    auto b = capture->capture_current(now_us());
    ASSERT_TRUE(b.ok()) << b.error().message;
    const uint64_t before = conv->imports();
    ASSERT_TRUE(conv->to_nv12(b.value()).ok());
    EXPECT_EQ(conv->imports(), before + 1) << "evicted fb_id was not re-imported";
    EXPECT_GT(conv->last_timing().import_us, 0u);
}

TEST_F(HwConvert, MismatchedSrcIsEinval) {
    ASSERT_NO_FATAL_FAILURE(bring_up());
    auto f = capture->capture_current(now_us());
    ASSERT_TRUE(f.ok()) << f.error().message;
    CapturedFrame bad = f.value();
    bad.src.w -= 8;
    const uint64_t before = conv->imports();
    auto s = conv->to_nv12(bad);
    ASSERT_FALSE(s.ok());
    EXPECT_EQ(s.error().code, EINVAL);
    EXPECT_EQ(conv->imports(), before) << "VA was touched for a mismatched source rect";
}

} // namespace
} // namespace maya
