#include <gtest/gtest.h>

#include <cerrno>
#include <vector>

#include "encode_pipeline.hpp"

namespace maya {
namespace {

struct FakeConverter : IFrameConverter {
    int calls = 0;
    int evicted = -1;
    bool fail = false;
    ConvertTiming timing{};
    Result<VASurfaceID> to_nv12(const CapturedFrame &) override {
        ++calls;
        if (fail)
            return Err(EIO, "convert");
        return Ok(static_cast<VASurfaceID>(7));
    }
    void on_evict(uint32_t id) override { evicted = static_cast<int>(id); }
    ConvertTiming last_timing() const override { return timing; }
};

struct FakeEncoder : IEncoder {
    int calls = 0, idr_requests = 0;
    bool fail = false, pending = true;
    size_t out_bytes = 1000;
    uint64_t encode_us = 100;
    std::vector<FrameParams> params;
    std::vector<uint8_t> buf;
    Result<void> configure(const EncoderConfig &) override { return Ok(); }
    Result<EncodedFrame> encode(VASurfaceID, const FrameParams &p) override {
        ++calls;
        params.push_back(p);
        if (fail) {
            pending = true;
            return Err(EIO, "encode");
        }
        buf.assign(out_bytes, 0);
        EncodedFrame f;
        f.data = buf;
        f.keyframe = p.force_idr || pending;
        f.refinement = p.kind == FrameKind::Refinement;
        f.qp = p.qp;
        f.encode_us = encode_us;
        pending = false;
        return Ok(f);
    }
    void request_idr() override {
        ++idr_requests;
        pending = true;
    }
    bool idr_pending() const override { return pending; }
};

struct Fixture : ::testing::Test {
    FakeConverter conv;
    FakeEncoder enc;
    RcConfig cfg = make_rc_config(2944, 1840, LinkClass::Usb2);
    int cb_count = 0;
    uint64_t cb_t = 0;
    size_t cb_size = 0;
    uint64_t t = 1000;
    EncodePipeline pipe{conv, enc, cfg, 2944, 1840, [this](const EncodedFrame &f, uint64_t tc) {
                            ++cb_count;
                            cb_t = tc;
                            cb_size = f.data.size();
                        }};
    CapturedFrame frame() {
        CapturedFrame f{};
        f.src = {0, 0, 2944, 1840};
        t += 16000;
        f.t_vblank_us = t;
        return f;
    }
};

TEST_F(Fixture, CallOrderAndForwarding) {
    CapturedFrame f = frame();
    ASSERT_TRUE(pipe.on_frame(f, FrameKind::Normal, false).ok());
    EXPECT_EQ(conv.calls, 1);
    EXPECT_EQ(enc.calls, 1);
    EXPECT_EQ(cb_count, 1);
    EXPECT_EQ(cb_t, f.t_vblank_us);
    EXPECT_EQ(cb_size, 1000u);
    EXPECT_EQ(enc.params[0].qp, pipe.last_record().qp);
    EXPECT_TRUE(enc.params[0].force_idr);
    EXPECT_EQ(pipe.stats().idr, 1u);
    EXPECT_EQ(pipe.stats().frames, 1u);
}

TEST_F(Fixture, ForceIdrPassedThrough) {
    ASSERT_TRUE(pipe.on_frame(frame(), FrameKind::Normal, false).ok());
    ASSERT_FALSE(enc.pending);
    ASSERT_TRUE(pipe.on_frame(frame(), FrameKind::Normal, false).ok());
    EXPECT_FALSE(enc.params[1].force_idr);
    ASSERT_TRUE(pipe.on_frame(frame(), FrameKind::Normal, true).ok());
    EXPECT_TRUE(enc.params[2].force_idr);
    RateController ref(cfg);
    EXPECT_EQ(enc.params[2].qp, ref.next_qp(FrameKind::Normal, true, 1.0));
}

TEST_F(Fixture, RefinementUsesQp19AndCountsOnlyRefinements) {
    ASSERT_TRUE(pipe.on_frame(frame(), FrameKind::Normal, false).ok());
    ASSERT_TRUE(pipe.on_frame(frame(), FrameKind::Refinement, false).ok());
    EXPECT_EQ(enc.params[1].qp, 19);
    EXPECT_EQ(pipe.stats().refinements, 1u);
}

TEST_F(Fixture, EncodeErrorRequestsIdrAndSkipsCallback) {
    ASSERT_TRUE(pipe.on_frame(frame(), FrameKind::Normal, false).ok());
    ASSERT_EQ(cb_count, 1);
    enc.fail = true;
    EXPECT_FALSE(pipe.on_frame(frame(), FrameKind::Normal, false).ok());
    EXPECT_EQ(cb_count, 1);
    EXPECT_EQ(enc.idr_requests, 1);
    EXPECT_EQ(pipe.stats().errors, 1u);
    enc.fail = false;
    enc.pending = false; // even if the encoder forgot, the pipeline remembers
    ASSERT_TRUE(pipe.on_frame(frame(), FrameKind::Normal, false).ok());
    EXPECT_TRUE(enc.params.back().force_idr);
    EXPECT_EQ(cb_count, 2);
}

TEST_F(Fixture, ConverterErrorDoesNotTouchEncoder) {
    conv.fail = true;
    EXPECT_FALSE(pipe.on_frame(frame(), FrameKind::Normal, false).ok());
    EXPECT_EQ(enc.calls, 0);
    EXPECT_EQ(cb_count, 0);
    EXPECT_EQ(pipe.stats().errors, 1u);
    conv.fail = false;
    ASSERT_TRUE(pipe.on_frame(frame(), FrameKind::Normal, false).ok());
    RateController ref(cfg);
    EXPECT_EQ(enc.params[0].qp, ref.next_qp(FrameKind::Normal, true, 1.0));
}

TEST_F(Fixture, SizeMismatchIsEinvalWithoutVaCalls) {
    CapturedFrame f = frame();
    f.src.w = 1472;
    auto r = pipe.on_frame(f, FrameKind::Normal, false);
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, EINVAL);
    EXPECT_EQ(conv.calls, 0);
    EXPECT_EQ(enc.calls, 0);
}

TEST_F(Fixture, OverCapCounters) {
    enc.out_bytes = cfg.idr_cap_bytes + 1;
    ASSERT_TRUE(pipe.on_frame(frame(), FrameKind::Normal, false).ok());
    EXPECT_EQ(pipe.stats().over_cap_idr, 1u);
    enc.out_bytes = cfg.p_cap_bytes;
    ASSERT_TRUE(pipe.on_frame(frame(), FrameKind::Normal, false).ok());
    EXPECT_EQ(pipe.stats().over_cap_p, 0u);
    enc.out_bytes = cfg.p_cap_bytes + 1;
    ASSERT_TRUE(pipe.on_frame(frame(), FrameKind::Normal, false).ok());
    EXPECT_EQ(pipe.stats().over_cap_p, 1u);
    enc.out_bytes = cfg.refine_cap_bytes + 1;
    ASSERT_TRUE(pipe.on_frame(frame(), FrameKind::Refinement, false).ok());
    EXPECT_EQ(pipe.stats().over_cap_refine, 1u);
    EXPECT_EQ(pipe.stats().over_cap_p, 1u);
    EXPECT_EQ(pipe.stats().over_cap_idr, 1u);
}

TEST_F(Fixture, RcFeedback) {
    ASSERT_TRUE(pipe.on_frame(frame(), FrameKind::Normal, false).ok());
    enc.out_bytes = cfg.p_cap_bytes * 3;
    for (int i = 0; i < 8; ++i)
        ASSERT_TRUE(pipe.on_frame(frame(), FrameKind::Normal, false).ok());
    EXPECT_GT(enc.params.back().qp, enc.params[1].qp);
    EXPECT_LE(enc.params.back().qp, 42);
}

TEST_F(Fixture, OnEvictForwarded) {
    pipe.on_evict(443);
    EXPECT_EQ(conv.evicted, 443);
}

TEST_F(Fixture, StageTimesRecorded) {
    conv.timing = {300, 1200};
    enc.encode_us = 2500;
    ASSERT_TRUE(pipe.on_frame(frame(), FrameKind::Normal, false).ok());
    const auto &r = pipe.last_record();
    EXPECT_EQ(r.t.import_us, 300u);
    EXPECT_EQ(r.t.vpp_us, 1200u);
    EXPECT_EQ(r.t.encode_us, 2500u);
    EXPECT_GE(r.t.total_us, 0u);
}

} // namespace
} // namespace maya
