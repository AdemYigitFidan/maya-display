// Hardware tests for the encode path (label "hw"). HwVa only opens the render node:
// no virtual output, no CAP_SYS_ADMIN needed. HwConvert needs the virtual output (TearFree on),
// the edid_firmware parameter and CAP_SYS_ADMIN, like the S06 HwCapture tests.
#include <gtest/gtest.h>

#include <xf86drm.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "clock.hpp"
#include "drm_device.hpp"
#include "gpu_clock_boost.hpp"
#include "hevc_encoder.hpp"
#include "hevc_headers.hpp"
#include "hevc_sps_parse.hpp"
#include "hw_common.hpp"
#include "kms_plane_capture.hpp"
#include "va_context.hpp"
#include "va_dmabuf_converter.hpp"
#include "vblank_util.hpp"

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

// Starts gen_activity.sh scroll so TearFree flips between its buffers; always stops it.
class Activity {
  public:
    static void run(const char *verb) {
        const std::string cmd =
            std::string("'") + MAYA_GEN_ACTIVITY_PATH + "' " + verb + " >/dev/null 2>&1";
        (void)!std::system(cmd.c_str());
    }
    Activity() {
        run("stop"); // stale xterm from a killed run
        started_ = true;
        run("scroll");
    }
    Activity(const Activity &) = delete;
    Activity &operator=(const Activity &) = delete;
    ~Activity() {
        if (started_)
            run("stop");
    }

  private:
    bool started_ = false;
};

// Blocks for one vblank (relative 1) on the given CRTC; EBUSY is retried per vblank_util.
bool wait_one_vblank(int fd, uint32_t crtc_index) {
    const uint64_t t0 = now_us();
    for (;;) {
        drmVBlank vbl{};
        vbl.request.type =
            static_cast<drmVBlankSeqType>(DRM_VBLANK_RELATIVE | vblank_type_flags(crtc_index));
        vbl.request.sequence = 1;
        const int rc = drmWaitVBlank(fd, &vbl);
        if (rc == 0)
            return true;
        const int e = (rc == -1) ? errno : -rc;
        auto delay = vblank_retry_delay_us(e, now_us() - t0);
        if (!delay)
            return false;
        std::this_thread::sleep_for(std::chrono::microseconds(*delay));
    }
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
    Activity activity; // damage first, so TearFree flips between its buffers
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    std::set<uint32_t> fbs;
    uint32_t hits = 0;
    for (int i = 0; i < 120; ++i) {
        ASSERT_TRUE(wait_one_vblank(env->drm->fd(), env->path.crtc_index)) << "vblank wait failed";
        auto f = capture->capture_current(now_us());
        ASSERT_TRUE(f.ok()) << "frame " << i << ": " << f.error().message;
        const bool is_new = fbs.insert(f.value().fb_id).second;
        auto s = conv->to_nv12(f.value());
        ASSERT_TRUE(s.ok()) << "frame " << i << ": " << s.error().message;
        if (is_new) {
            EXPECT_GT(conv->last_timing().import_us, 0u) << "new fb_id " << f.value().fb_id;
        } else {
            ++hits;
            EXPECT_EQ(conv->last_timing().import_us, 0u) << "cache hit imported again";
        }
    }
    std::printf("fb_unique=%zu imports=%llu hits=%u cached=%zu\n", fbs.size(),
                static_cast<unsigned long long>(conv->imports()), hits, conv->cached());
    EXPECT_GE(fbs.size(), 2u) << "no flips observed: the cache was not exercised";
    EXPECT_LE(fbs.size(), 4u);
    EXPECT_EQ(conv->imports(), fbs.size());
    EXPECT_GE(hits, 100u);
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

// ---------------------------------------------------------------------------------------------
// HwEncode: HevcEncoder on the real VCN4 with frames from the converter (or synthetic surfaces).

struct Nal {
    uint8_t type;
    size_t off, size; // off = first byte after the 00 00 00 01 start code
};

// Splits an Annex B access unit (4-byte start codes, as the packed writers and Mesa emit).
std::vector<Nal> split_nals(std::span<const uint8_t> d) {
    std::vector<Nal> v;
    for (size_t i = 0; i + 4 < d.size(); ++i) {
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 0 && d[i + 3] == 1) {
            if (!v.empty())
                v.back().size = i - v.back().off;
            v.push_back({static_cast<uint8_t>((d[i + 4] >> 1) & 0x3f), i + 4, 0});
            i += 3;
        }
    }
    if (!v.empty())
        v.back().size = d.size() - v.back().off;
    return v;
}

class HwEncode : public HwConvert {
  protected:
    void make_encoder() {
        auto m = env->out->current_mode();
        ASSERT_TRUE(m.ok()) << m.error().message;
        cfg = make_encoder_config(static_cast<uint32_t>(m.value().width),
                                  static_cast<uint32_t>(m.value().height));
        enc = make_hevc_encoder(*va);
        auto r = enc->configure(cfg);
        ASSERT_TRUE(r.ok()) << r.error().message;
    }

    // One real frame: vblank -> capture -> VPP -> encode. Fails the test on error.
    bool encode_one(const FrameParams &fp, EncodedFrame &out) {
        if (!wait_one_vblank(env->drm->fd(), env->path.crtc_index)) {
            ADD_FAILURE() << "vblank wait failed";
            return false;
        }
        auto f = capture->capture_current(now_us());
        if (!f.ok()) {
            ADD_FAILURE() << "capture: " << f.error().message;
            return false;
        }
        auto s = conv->to_nv12(f.value());
        if (!s.ok()) {
            ADD_FAILURE() << "to_nv12: " << s.error().message;
            return false;
        }
        auto e = enc->encode(s.value(), fp);
        if (!e.ok()) {
            ADD_FAILURE() << "encode: " << e.error().message;
            return false;
        }
        out = e.value();
        return true;
    }

    EncoderConfig cfg{};
    std::unique_ptr<IEncoder> enc; // destroyed before conv/va (base members)
};

TEST_F(HwEncode, IdrThenPFramesNoB) {
    ASSERT_NO_FATAL_FAILURE(bring_up());
    ASSERT_NO_FATAL_FAILURE(make_encoder());
    EXPECT_TRUE(enc->idr_pending());
    for (int i = 0; i < 60; ++i) {
        EncodedFrame f;
        ASSERT_TRUE(encode_one({FrameKind::Normal, false, 26}, f)) << "frame " << i;
        ASSERT_GT(f.data.size(), 6u) << "frame " << i;
        const auto nals = split_nals(f.data);
        ASSERT_FALSE(nals.empty());
        if (i == 0) {
            EXPECT_TRUE(f.keyframe);
            const uint8_t head[] = {0, 0, 0, 1, 0x40, 0x01};
            ASSERT_GE(f.data.size(), sizeof head);
            EXPECT_EQ(std::memcmp(f.data.data(), head, sizeof head), 0)
                << "AU does not start with VPS";
            ASSERT_GE(nals.size(), 4u);
            EXPECT_EQ(nals[0].type, 32); // VPS
            EXPECT_EQ(nals[1].type, 33); // SPS
            EXPECT_EQ(nals[2].type, 34); // PPS
            EXPECT_EQ(nals[3].type, 19); // IDR_W_RADL
            EXPECT_FALSE(enc->idr_pending());
        } else {
            EXPECT_FALSE(f.keyframe) << "frame " << i;
            EXPECT_EQ(nals[0].type, 1) << "frame " << i << ": expected TRAIL_R first";
            EXPECT_EQ(nals.size(), 1u) << "frame " << i << ": single slice, no parameter sets";
        }
    }
}

TEST_F(HwEncode, SpsFromMesaMatchesTarget) {
    ASSERT_NO_FATAL_FAILURE(bring_up());
    ASSERT_NO_FATAL_FAILURE(make_encoder());
    EncodedFrame f;
    ASSERT_TRUE(encode_one({FrameKind::Normal, false, 26}, f));
    ASSERT_TRUE(f.keyframe);
    const auto nals = split_nals(f.data);
    const Nal *sps_nal = nullptr;
    for (const Nal &n : nals)
        if (n.type == 33)
            sps_nal = &n;
    ASSERT_NE(sps_nal, nullptr) << "no SPS in the IDR access unit";
    auto sps = parse_hevc_sps(f.data.subspan(sps_nal->off, sps_nal->size));
    ASSERT_TRUE(sps.ok()) << sps.error().message;
    const HevcSps &s = sps.value();
    const HevcSeq seq = make_hevc_seq(cfg, 0, 0); // only used for the conformance offsets
    const CropOffsets crop = conformance_offsets(seq);
    EXPECT_EQ(s.max_dec_pic_buffering_minus1, 1);
    EXPECT_EQ(s.max_num_reorder_pics, 0);
    EXPECT_EQ(s.max_latency_increase_plus1, 0);
    EXPECT_TRUE(s.video_full_range_flag);
    EXPECT_EQ(s.colour_primaries, 1);
    EXPECT_EQ(s.transfer_characteristics, 1);
    EXPECT_EQ(s.matrix_coefficients, 1);
    EXPECT_EQ(s.pic_width, cfg.coded_width);
    EXPECT_EQ(s.pic_height, cfg.coded_height);
    EXPECT_EQ(s.conf_right, crop.right);
    EXPECT_EQ(s.conf_bottom, crop.bottom);
}

TEST_F(HwEncode, QpControlsSize) {
    ASSERT_NO_FATAL_FAILURE(bring_up());
    ASSERT_NO_FATAL_FAILURE(make_encoder());
    EncodedFrame f;
    ASSERT_TRUE(encode_one({FrameKind::Normal, false, 26}, f)); // IDR to start the chain
    size_t size[3] = {};
    const uint8_t qps[3] = {22, 30, 40};
    for (int k = 0; k < 3; ++k) {
        // Force an IDR per QP so every size measures the same content (an I frame).
        ASSERT_TRUE(encode_one({FrameKind::Normal, true, qps[k]}, f));
        EXPECT_EQ(f.qp, qps[k]);
        size[k] = f.data.size();
    }
    std::printf("IDR bytes qp22=%zu qp30=%zu qp40=%zu\n", size[0], size[1], size[2]);
    EXPECT_GT(size[0], size[1]);
    EXPECT_GT(size[1], size[2]);
}

TEST_F(HwEncode, ForceIdrMidStream) {
    ASSERT_NO_FATAL_FAILURE(bring_up());
    ASSERT_NO_FATAL_FAILURE(make_encoder());
    for (int i = 0; i < 60; ++i) {
        EncodedFrame f;
        ASSERT_TRUE(encode_one({FrameKind::Normal, i == 30, 26}, f)) << "frame " << i;
        EXPECT_EQ(f.keyframe, i == 0 || i == 30) << "frame " << i;
        const auto nals = split_nals(f.data);
        ASSERT_FALSE(nals.empty());
        EXPECT_EQ(nals[0].type, f.keyframe ? 32 : 1) << "frame " << i;
    }
}

// Encoder only: a synthetic NV12 surface of the new mode, no virtual output needed.
TEST(HwEncodeReconfigure, ReconfigureOtherMode) {
    auto dev = DrmDevice::open_amd_with_connector(hw::connector_name());
    ASSERT_TRUE(dev.ok()) << dev.error().message;
    auto va = VaContext::open(dev.value().render_node_path());
    ASSERT_TRUE(va.ok()) << va.error().message;
    auto enc = make_hevc_encoder(va.value());

    for (const auto &[w, h] : {std::pair<uint32_t, uint32_t>{2944, 1840}, {1472, 920}}) {
        const EncoderConfig cfg = make_encoder_config(w, h);
        ASSERT_TRUE(enc->configure(cfg).ok());
        EXPECT_TRUE(enc->idr_pending());
        VASurfaceID surf = VA_INVALID_SURFACE;
        ASSERT_EQ(vaCreateSurfaces(va.value().display(), VA_RT_FORMAT_YUV420, cfg.coded_width,
                                   cfg.coded_height, &surf, 1, nullptr, 0),
                  VA_STATUS_SUCCESS);
        auto e = enc->encode(surf, {FrameKind::Normal, false, 30});
        ASSERT_TRUE(e.ok()) << e.error().message;
        EXPECT_TRUE(e.value().keyframe);
        const auto nals = split_nals(e.value().data);
        const Nal *sn = nullptr;
        for (const Nal &n : nals)
            if (n.type == 33)
                sn = &n;
        ASSERT_NE(sn, nullptr);
        auto sps = parse_hevc_sps(e.value().data.subspan(sn->off, sn->size));
        ASSERT_TRUE(sps.ok()) << sps.error().message;
        EXPECT_EQ(sps.value().pic_width, cfg.coded_width);
        EXPECT_EQ(sps.value().pic_height, cfg.coded_height);
        EXPECT_EQ(sps.value().conf_bottom, (cfg.coded_height - h) / 2);
        if (w == 1472) {
            EXPECT_EQ(sps.value().pic_height, 928u);
            EXPECT_EQ(sps.value().conf_bottom, 4u);
        }
        // The next frame is a P frame (no IDR pending after a successful encode).
        auto p = enc->encode(surf, {FrameKind::Normal, false, 30});
        ASSERT_TRUE(p.ok()) << p.error().message;
        EXPECT_FALSE(p.value().keyframe);
        vaDestroySurfaces(va.value().display(), &surf, 1);
    }
}

const char *kBoostHint =
    "[KULLANICI] udev adimi: install host/packaging/udev/70-maya-mirror.rules and chgrp/chmod the "
    "DPM files (see task 7 step 7), or give the test binary cap_sys_admin via "
    "host/scripts/dev-setcap.sh (setcap) and re-run.";

std::string slurp_trim(const std::string &path) {
    std::ifstream f(path);
    std::stringstream ss;
    ss << f.rdbuf();
    std::string s = ss.str();
    while (!s.empty() && (s.back() == '\n' || s.back() == ' '))
        s.pop_back();
    return s;
}

TEST(HwClockBoost, WhichPathWorks) {
    auto dev = DrmDevice::open_amd_with_connector(hw::connector_name());
    ASSERT_TRUE(dev.ok()) << dev.error().message;
    int ok_count = 0;
    const std::string vclk_path = dev.value().sysfs_card_path() + "/device/pp_dpm_vclk";
    {
        auto r = ClockBoost::acquire_stable_pstate(dev.value().render_node_path());
        if (r.ok()) {
            ++ok_count;
            std::printf("stable_pstate: Ok, level=%s\n", to_string(r.value().level()));
            std::printf("pp_dpm_vclk with %s held:\n%s\n", to_string(r.value().level()),
                        slurp_trim(vclk_path).c_str());
            r.value().release();
            std::printf("pp_dpm_vclk after release:\n%s\n", slurp_trim(vclk_path).c_str());
        } else {
            std::printf("stable_pstate: errno=%d %s\n", r.error().code, r.error().message.c_str());
        }
    } // released before the sysfs attempt (the two must not overlap)
    {
        auto r = ClockBoost::acquire_sysfs(dev.value().sysfs_card_path() + "/device");
        if (r.ok()) {
            ++ok_count;
            std::printf("sysfs: Ok\n");
        } else {
            std::printf("sysfs: errno=%d %s\n", r.error().code, r.error().message.c_str());
        }
    }
    EXPECT_GE(ok_count, 1) << kBoostHint;
}

TEST(HwClockBoost, SysfsReleaseRestoresAuto) {
    auto dev = DrmDevice::open_amd_with_connector(hw::connector_name());
    ASSERT_TRUE(dev.ok()) << dev.error().message;
    const std::string dir = dev.value().sysfs_card_path() + "/device";
    auto b = ClockBoost::acquire_sysfs(dir);
    ASSERT_TRUE(b.ok()) << b.error().message << "\n" << kBoostHint;
    EXPECT_EQ(slurp_trim(dir + "/power_dpm_force_performance_level"), "manual");
    const std::string table = slurp_trim(dir + "/pp_dpm_vclk");
    std::printf("pp_dpm_vclk while boosted:\n%s\n", table.c_str());
    // The highest entry (last line in the G5 table) carries the '*' marker.
    const size_t last_nl = table.rfind('\n');
    const std::string last = last_nl == std::string::npos ? table : table.substr(last_nl + 1);
    EXPECT_NE(last.find('*'), std::string::npos) << "top vclk not selected: " << last;
    b.value().release();
    EXPECT_EQ(slurp_trim(dir + "/power_dpm_force_performance_level"), "auto");
}

} // namespace
} // namespace maya
