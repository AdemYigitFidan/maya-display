#include "mutter_display_config.hpp"

#include <gio/gio.h>

#include <algorithm>
#include <cerrno>
#include <cmath>

namespace maya {

namespace {

const DcMonitor *find_monitor(const DcState &s, const std::string &c) {
    for (const auto &m : s.monitors)
        if (m.connector == c)
            return &m;
    return nullptr;
}

const DcMode *current_mode_of(const DcMonitor &m) {
    for (const auto &md : m.modes)
        if (md.current)
            return &md;
    return nullptr;
}

// Logical monitors are described by the current mode of their first connector.
Result<std::vector<DcApplyLogical>> keep_logical(const DcState &s, const std::string &skip,
                                                 const std::string &override_conn = "",
                                                 const std::string &override_mode = "") {
    std::vector<DcApplyLogical> out;
    for (const auto &lm : s.logical) {
        DcApplyLogical a;
        a.x = lm.x;
        a.y = lm.y;
        a.scale = lm.scale;
        a.transform = lm.transform;
        a.primary = lm.primary;
        for (const auto &c : lm.connectors) {
            if (c == skip)
                continue;
            const DcMonitor *mon = find_monitor(s, c);
            const DcMode *cur = mon ? current_mode_of(*mon) : nullptr;
            if (!cur)
                return Err(ENODEV, "Mutter monitor " + c + " has no current mode");
            a.monitors.emplace_back(c, c == override_conn ? override_mode : cur->id);
        }
        if (!a.monitors.empty())
            out.push_back(std::move(a));
    }
    return Ok(std::move(out));
}

// Logical-space width of a logical monitor (mode size / scale, swapped for 90/270 degrees).
int32_t logical_width(const DcState &s, const DcLogical &lm) {
    for (const auto &c : lm.connectors) {
        const DcMonitor *mon = find_monitor(s, c);
        const DcMode *cur = mon ? current_mode_of(*mon) : nullptr;
        if (!cur)
            continue;
        const bool rotated = (lm.transform & 1u) != 0;
        const double w = rotated ? cur->height : cur->width;
        return static_cast<int32_t>(std::lround(w / (lm.scale > 0 ? lm.scale : 1.0)));
    }
    return 0;
}

} // namespace

bool state_has_monitor(const DcState &s, const std::string &connector) {
    return find_monitor(s, connector) != nullptr;
}

bool state_has_logical(const DcState &s, const std::string &connector) {
    for (const auto &lm : s.logical)
        if (std::find(lm.connectors.begin(), lm.connectors.end(), connector) != lm.connectors.end())
            return true;
    return false;
}

Result<std::vector<DcApplyLogical>> build_enable_config(const DcState &s,
                                                        const std::string &connector,
                                                        uint32_t wanted_w, uint32_t wanted_h) {
    const DcMonitor *mon = find_monitor(s, connector);
    if (!mon || mon->modes.empty())
        return Err(ENODEV, "Mutter does not list monitor " + connector);
    auto keep = keep_logical(s, connector);
    if (!keep.ok())
        return keep.error();
    std::vector<DcApplyLogical> cfg = std::move(keep).value();
    if (cfg.empty())
        return Err(ENODEV, "Mutter has no enabled monitor to place " + connector + " next to");

    const DcMode *pick = nullptr;
    if (wanted_w && wanted_h)
        for (const auto &md : mon->modes)
            if (md.width == wanted_w && md.height == wanted_h) {
                pick = &md;
                break;
            }
    if (!pick)
        for (const auto &md : mon->modes)
            if (md.preferred) {
                pick = &md;
                break;
            }
    if (!pick)
        pick = &mon->modes.front();

    int32_t right = 0;
    for (const auto &lm : s.logical)
        right = std::max(right, lm.x + logical_width(s, lm));
    DcApplyLogical add;
    add.x = right;
    add.y = 0;
    add.scale = s.logical.empty() ? 1.0 : s.logical.front().scale; // X11: one global scale
    add.transform = 0;
    add.primary = false;
    add.monitors.emplace_back(connector, pick->id);
    cfg.push_back(std::move(add));
    return Ok(std::move(cfg));
}

Result<std::vector<DcApplyLogical>>
build_set_mode_config(const DcState &s, const std::string &connector, uint32_t w, uint32_t h) {
    const DcMonitor *mon = find_monitor(s, connector);
    if (!mon)
        return Err(ENODEV, "Mutter does not list monitor " + connector);
    if (!state_has_logical(s, connector))
        return Err(ENODEV, "monitor " + connector + " is not enabled in Mutter");
    for (const auto &md : mon->modes)
        if (md.width == w && md.height == h)
            return keep_logical(s, "", connector, md.id);
    return Err(ENOENT, "mode " + std::to_string(w) + "x" + std::to_string(h) +
                           " is not offered by " + connector);
}

Result<std::vector<DcApplyLogical>> build_disable_config(const DcState &s,
                                                         const std::string &connector) {
    auto keep = keep_logical(s, connector);
    if (!keep.ok())
        return keep.error();
    if (keep.value().empty())
        return Err(EINVAL, "disabling " + connector + " would leave no monitor enabled");
    return keep;
}

namespace {

struct GErr {
    GError *e = nullptr;
    ~GErr() { g_clear_error(&e); }
    // ENOTCONN: transport/service failure; EIO: Mutter answered with an error (remote error).
    int code() const { return e && g_dbus_error_is_remote_error(e) ? EIO : ENOTCONN; }
    std::string msg() const { return e && e->message ? e->message : "unknown GIO error"; }
};

using VariantPtr = std::unique_ptr<GVariant, decltype(&g_variant_unref)>;

bool dict_bool(GVariant *dict, const char *key) {
    // a{sv}: g_variant_lookup_value() already unwraps the variant.
    bool v = false;
    GVariant *val = g_variant_lookup_value(dict, key, G_VARIANT_TYPE_BOOLEAN);
    if (val) {
        v = g_variant_get_boolean(val) != FALSE;
        g_variant_unref(val);
    }
    return v;
}

std::string child_str(GVariant *v, gsize i) {
    GVariant *c = g_variant_get_child_value(v, i);
    std::string out = g_variant_get_string(c, nullptr);
    g_variant_unref(c);
    return out;
}

Result<DcState> parse_state(GVariant *tuple) {
    // (ua((ssss)a(siiddada{sv})a{sv})a(iiduba(ssss)a{sv})a{sv})
    if (!g_variant_is_of_type(tuple, G_VARIANT_TYPE("(ua((ssss)a(siiddada{sv})a{sv})"
                                                    "a(iiduba(ssss)a{sv})a{sv})")))
        return Err(EPROTO, std::string("unexpected GetCurrentState signature: ") +
                               g_variant_get_type_string(tuple));
    DcState st;
    GVariant *serial = g_variant_get_child_value(tuple, 0);
    st.serial = g_variant_get_uint32(serial);
    g_variant_unref(serial);

    GVariant *monitors = g_variant_get_child_value(tuple, 1);
    for (gsize i = 0, n = g_variant_n_children(monitors); i < n; ++i) {
        GVariant *mon = g_variant_get_child_value(monitors, i);
        DcMonitor m;
        GVariant *spec = g_variant_get_child_value(mon, 0);
        m.connector = child_str(spec, 0);
        g_variant_unref(spec);
        GVariant *modes = g_variant_get_child_value(mon, 1);
        for (gsize j = 0, nm = g_variant_n_children(modes); j < nm; ++j) {
            GVariant *md = g_variant_get_child_value(modes, j);
            DcMode d;
            d.id = child_str(md, 0);
            GVariant *w = g_variant_get_child_value(md, 1);
            GVariant *h = g_variant_get_child_value(md, 2);
            GVariant *r = g_variant_get_child_value(md, 3);
            GVariant *props = g_variant_get_child_value(md, 6);
            d.width = static_cast<uint32_t>(std::max<gint32>(g_variant_get_int32(w), 0));
            d.height = static_cast<uint32_t>(std::max<gint32>(g_variant_get_int32(h), 0));
            d.refresh = g_variant_get_double(r);
            d.current = dict_bool(props, "is-current");
            d.preferred = dict_bool(props, "is-preferred");
            for (GVariant *x : {w, h, r, props, md})
                g_variant_unref(x);
            m.modes.push_back(std::move(d));
        }
        g_variant_unref(modes);
        g_variant_unref(mon);
        st.monitors.push_back(std::move(m));
    }
    g_variant_unref(monitors);

    GVariant *logical = g_variant_get_child_value(tuple, 2);
    for (gsize i = 0, n = g_variant_n_children(logical); i < n; ++i) {
        GVariant *lmv = g_variant_get_child_value(logical, i);
        DcLogical lm;
        GVariant *x = g_variant_get_child_value(lmv, 0);
        GVariant *y = g_variant_get_child_value(lmv, 1);
        GVariant *sc = g_variant_get_child_value(lmv, 2);
        GVariant *tr = g_variant_get_child_value(lmv, 3);
        GVariant *pr = g_variant_get_child_value(lmv, 4);
        lm.x = g_variant_get_int32(x);
        lm.y = g_variant_get_int32(y);
        lm.scale = g_variant_get_double(sc);
        lm.transform = g_variant_get_uint32(tr);
        lm.primary = g_variant_get_boolean(pr) != FALSE;
        for (GVariant *v : {x, y, sc, tr, pr})
            g_variant_unref(v);
        GVariant *mons = g_variant_get_child_value(lmv, 5);
        for (gsize k = 0, nk = g_variant_n_children(mons); k < nk; ++k) {
            GVariant *spec = g_variant_get_child_value(mons, k);
            lm.connectors.push_back(child_str(spec, 0));
            g_variant_unref(spec);
        }
        g_variant_unref(mons);
        g_variant_unref(lmv);
        st.logical.push_back(std::move(lm));
    }
    g_variant_unref(logical);
    return Ok(std::move(st));
}

constexpr const char *kBusName = "org.gnome.Mutter.DisplayConfig";
constexpr const char *kObjPath = "/org/gnome/Mutter/DisplayConfig";
constexpr const char *kIface = "org.gnome.Mutter.DisplayConfig";
constexpr int kCallTimeoutMs = 5000;

class MutterDisplayConfig : public IDisplayConfig {
  public:
    explicit MutterDisplayConfig(GDBusConnection *c) : conn_(c) {}
    ~MutterDisplayConfig() override {
        if (conn_) {
            GErr e;
            g_dbus_connection_close_sync(conn_, nullptr, &e.e);
            g_object_unref(conn_);
        }
    }

    Result<DcState> get_current_state() override {
        GErr e;
        VariantPtr r(g_dbus_connection_call_sync(
                         conn_, kBusName, kObjPath, kIface, "GetCurrentState", nullptr, nullptr,
                         G_DBUS_CALL_FLAGS_NONE, kCallTimeoutMs, nullptr, &e.e),
                     &g_variant_unref);
        if (!r)
            return Err(e.code(), "Mutter GetCurrentState: " + e.msg());
        return parse_state(r.get());
    }

    Result<void> apply(uint32_t serial, const std::vector<DcApplyLogical> &logical) override {
        GVariantBuilder lms;
        g_variant_builder_init(&lms, G_VARIANT_TYPE("a(iiduba(ssa{sv}))"));
        for (const auto &lm : logical) {
            GVariantBuilder mons;
            g_variant_builder_init(&mons, G_VARIANT_TYPE("a(ssa{sv})"));
            for (const auto &m : lm.monitors)
                g_variant_builder_add(&mons, "(ssa{sv})", m.first.c_str(), m.second.c_str(),
                                      nullptr);
            g_variant_builder_add(&lms, "(iiduba(ssa{sv}))", lm.x, lm.y, lm.scale, lm.transform,
                                  static_cast<gboolean>(lm.primary), &mons);
        }
        GVariantBuilder props;
        g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
        GVariant *params = g_variant_new("(uua(iiduba(ssa{sv}))a{sv})", serial,
                                         1u /* temporary, never persistent */, &lms, &props);
        GErr e;
        VariantPtr r(g_dbus_connection_call_sync(
                         conn_, kBusName, kObjPath, kIface, "ApplyMonitorsConfig", params, nullptr,
                         G_DBUS_CALL_FLAGS_NONE, kCallTimeoutMs, nullptr, &e.e),
                     &g_variant_unref);
        if (!r)
            return Err(e.code(), "Mutter ApplyMonitorsConfig: " + e.msg());
        return Ok();
    }

  private:
    GDBusConnection *conn_;
};

} // namespace

Result<std::unique_ptr<IDisplayConfig>> make_mutter_display_config() {
    GErr e;
    gchar *addr = g_dbus_address_get_for_bus_sync(G_BUS_TYPE_SESSION, nullptr, &e.e);
    if (!addr)
        return Err(ENOTCONN, "no D-Bus session bus: " + e.msg());
    GDBusConnection *c = g_dbus_connection_new_for_address_sync(
        addr,
        static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                          G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
        nullptr, nullptr, &e.e);
    g_free(addr);
    if (!c)
        return Err(ENOTCONN, "cannot connect to the session bus: " + e.msg());
    g_dbus_connection_set_exit_on_close(c, FALSE);
    std::unique_ptr<IDisplayConfig> dc = std::make_unique<MutterDisplayConfig>(c);
    // Availability probe: org.gnome.Mutter.DisplayConfig must answer (read-only).
    auto st = dc->get_current_state();
    if (!st.ok())
        return Err(ENOTSUP, "org.gnome.Mutter.DisplayConfig unavailable: " + st.error().message);
    return Ok(std::move(dc));
}

} // namespace maya
