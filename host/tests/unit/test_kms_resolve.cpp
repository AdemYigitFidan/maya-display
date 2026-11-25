#include <cerrno>
#include <gtest/gtest.h>

#include <map>

#include "drm_device.hpp"

using namespace maya;

namespace {

struct FakeKms : IKmsResources {
    std::vector<KmsConnector> conns;
    std::map<uint32_t, uint32_t> enc;
    std::vector<uint32_t> crtc_list;
    std::vector<KmsPlane> plane_list;

    std::vector<KmsConnector> connectors() const override { return conns; }
    uint32_t encoder_crtc(uint32_t e) const override {
        auto it = enc.find(e);
        return it == enc.end() ? 0 : it->second;
    }
    std::vector<uint32_t> crtcs() const override { return crtc_list; }
    std::vector<KmsPlane> planes() const override { return plane_list; }
};

FakeKms base() {
    FakeKms k;
    k.conns = {{10, "eDP-1", 20}, {11, "DP-5", 21}};
    k.enc = {{21, 368}};
    k.crtc_list = {367, 368};
    k.plane_list = {{149, true, 368, 0x2}};
    return k;
}

} // namespace

TEST(KmsResolve, ResolvesEnabledConnector) {
    auto r = resolve_kms_path(base(), "DP-5");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.value().connector_id, 11u);
    EXPECT_EQ(r.value().crtc_id, 368u);
    EXPECT_EQ(r.value().crtc_index, 1u);
    EXPECT_EQ(r.value().primary_plane_id, 149u);
}

TEST(KmsResolve, ConnectorNotFound) {
    auto r = resolve_kms_path(base(), "DP-9");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, ENOENT);
}

TEST(KmsResolve, NotEnabledNoEncoder) {
    auto k = base();
    k.conns[1].encoder_id = 0;
    auto r = resolve_kms_path(k, "DP-5");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, ENODEV);
    EXPECT_NE(r.error().message.find("enable"), std::string::npos);
}

TEST(KmsResolve, NotEnabledEncoderWithoutCrtc) {
    auto k = base();
    k.enc[21] = 0;
    auto r = resolve_kms_path(k, "DP-5");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, ENODEV);
    EXPECT_NE(r.error().message.find("enable"), std::string::npos);
}

TEST(KmsResolve, PrefersPlaneBoundToCrtc) {
    auto k = base();
    k.plane_list = {{100, true, 0, 0x2}, {149, true, 368, 0x2}};
    auto r = resolve_kms_path(k, "DP-5");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.value().primary_plane_id, 149u);
}

TEST(KmsResolve, FallsBackToPossibleCrtcs) {
    auto k = base();
    k.plane_list = {{100, true, 0, 0x1}, {101, true, 0, 0x2}};
    auto r = resolve_kms_path(k, "DP-5");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.value().primary_plane_id, 101u);
}

TEST(KmsResolve, IgnoresNonPrimaryPlanes) {
    auto k = base();
    k.plane_list = {{90, false, 368, 0x2}, {149, true, 368, 0x2}};
    auto r = resolve_kms_path(k, "DP-5");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.value().primary_plane_id, 149u);
}

TEST(KmsResolve, NoPrimaryPlane) {
    auto k = base();
    k.plane_list = {{90, false, 368, 0x2}};
    auto r = resolve_kms_path(k, "DP-5");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, ENOENT);
}
