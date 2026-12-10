#include "randr_xcb.hpp"

#include <xcb/randr.h>
#include <xcb/xcb.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace maya {

namespace {

struct FreeDel {
    void operator()(void *p) const { std::free(p); }
};
template <class T> using Reply = std::unique_ptr<T, FreeDel>;

Error x_error(const char *what, xcb_generic_error_t *e) {
    const bool have = e != nullptr;
    const int code = have ? e->error_code : 0;
    std::free(e);
    return Err(EIO, std::string(what) + " failed" +
                        (have ? " (X error " + std::to_string(code) + ")" : " (connection error)"));
}

const char *set_config_status_name(uint8_t st) {
    switch (st) {
    case XCB_RANDR_SET_CONFIG_SUCCESS:
        return "SUCCESS";
    case XCB_RANDR_SET_CONFIG_INVALID_CONFIG_TIME:
        return "INVALID_CONFIG_TIME";
    case XCB_RANDR_SET_CONFIG_INVALID_TIME:
        return "INVALID_TIME";
    case XCB_RANDR_SET_CONFIG_FAILED:
        return "FAILED";
    default:
        return "UNKNOWN";
    }
}

// A query reply whose status is not SUCCESS carries zeroed fields (a stale
// config timestamp makes the server answer INVALID_CONFIG_TIME); never use it.
Error stale_status(const char *what, uint8_t st) {
    return Err(EAGAIN, std::string("randr config changed during query: ") + what + " status " +
                           set_config_status_name(st));
}

struct OutInfo {
    xcb_randr_output_t id = 0;
    std::string name;
    bool connected = false;
    xcb_randr_crtc_t crtc = 0;
    std::vector<xcb_randr_crtc_t> crtcs;
    std::vector<uint32_t> modes;
    size_t num_preferred = 0;
};

struct Snapshot {
    xcb_timestamp_t config_ts = 0;
    std::vector<OutInfo> outputs;
    std::unordered_map<uint32_t, xcb_randr_mode_info_t> mode_infos;
};

Mode to_mode(const xcb_randr_mode_info_t &mi, bool preferred) {
    double total = static_cast<double>(mi.htotal) * static_cast<double>(mi.vtotal);
    double hz = total > 0 ? static_cast<double>(mi.dot_clock) / total : 0.0;
    return Mode{mi.id, mi.width, mi.height, hz, preferred};
}

class XcbRandr final : public IRandr {
  public:
    XcbRandr(xcb_connection_t *c, uint8_t first_event) : c_(c), first_event_(first_event) {}

    Result<std::vector<OutputInfo>> list_outputs() override { return list_with_retry(true); }
    Result<std::vector<OutputInfo>> list_outputs_current() override {
        return list_with_retry(false);
    }

    Result<std::vector<OutputInfo>> list_with_retry(bool reprobe) {
        auto r = list_outputs_once(reprobe);
        if (!r.ok() && r.error().code == EAGAIN)
            r = list_outputs_once(reprobe); // config changed mid-query: retry once
        return r;
    }

    Result<std::vector<OutputInfo>> list_outputs_once(bool reprobe) {
        auto snap = probe(reprobe);
        if (!snap.ok())
            return snap.error();
        const Snapshot &s = snap.value();

        // Pipeline CRTC info requests.
        std::vector<xcb_randr_get_crtc_info_cookie_t> cookies(s.outputs.size());
        for (size_t i = 0; i < s.outputs.size(); ++i)
            if (s.outputs[i].crtc)
                cookies[i] = xcb_randr_get_crtc_info(c_, s.outputs[i].crtc, s.config_ts);

        std::vector<OutputInfo> res;
        res.reserve(s.outputs.size());
        Error first_err{0, {}};
        for (size_t i = 0; i < s.outputs.size(); ++i) {
            const OutInfo &o = s.outputs[i];
            OutputInfo oi{o.name, o.connected, false, 0, 0, std::nullopt, {}};
            if (o.crtc) {
                // Always consume the reply so no memory is left pending after an error.
                xcb_generic_error_t *e = nullptr;
                Reply<xcb_randr_get_crtc_info_reply_t> ci(
                    xcb_randr_get_crtc_info_reply(c_, cookies[i], &e));
                if (!ci) {
                    if (first_err.code == 0)
                        first_err = x_error("RandR GetCrtcInfo", e);
                    else
                        std::free(e);
                    continue;
                }
                if (ci->status != XCB_RANDR_SET_CONFIG_SUCCESS) {
                    if (first_err.code == 0)
                        first_err = stale_status("GetCrtcInfo", ci->status);
                    continue;
                }
                oi.x = ci->x;
                oi.y = ci->y;
                if (ci->mode != XCB_NONE) {
                    oi.crtc_active = true;
                    auto it = s.mode_infos.find(ci->mode);
                    if (it != s.mode_infos.end()) {
                        bool pref = false;
                        for (size_t k = 0; k < o.num_preferred && k < o.modes.size(); ++k)
                            pref = pref || o.modes[k] == ci->mode;
                        oi.current_mode = to_mode(it->second, pref);
                    }
                }
            }
            for (size_t k = 0; k < o.modes.size(); ++k) {
                auto it = s.mode_infos.find(o.modes[k]);
                if (it != s.mode_infos.end())
                    oi.modes.push_back(to_mode(it->second, k < o.num_preferred));
            }
            res.push_back(std::move(oi));
        }
        if (first_err.code != 0)
            return first_err;
        return Ok(std::move(res));
    }

    Result<void> enable_output(std::string_view name, uint32_t mode_id, int32_t x,
                               int32_t y) override {
        auto snap = probe(/*reprobe=*/false);
        if (!snap.ok())
            return snap.error();
        const Snapshot &s = snap.value();
        const OutInfo *o = find(s, name);
        if (!o)
            return Err(ENODEV, "RandR output " + std::string(name) + " not found");
        auto mit = s.mode_infos.find(mode_id);
        if (mit == s.mode_infos.end())
            return Err(EINVAL, "unknown RandR mode id " + std::to_string(mode_id));
        if (x < 0 || y < 0 || x > INT16_MAX || y > INT16_MAX)
            return Err(EINVAL, "position out of range");

        // CRTC: the one already driving this output, else a free one it can use.
        xcb_randr_crtc_t crtc = o->crtc;
        if (!crtc) {
            for (xcb_randr_crtc_t cand : o->crtcs) {
                xcb_generic_error_t *e = nullptr;
                Reply<xcb_randr_get_crtc_info_reply_t> ci(xcb_randr_get_crtc_info_reply(
                    c_, xcb_randr_get_crtc_info(c_, cand, s.config_ts), &e));
                if (!ci) {
                    return x_error("RandR GetCrtcInfo", e);
                }
                if (ci->status != XCB_RANDR_SET_CONFIG_SUCCESS)
                    return stale_status("GetCrtcInfo", ci->status);
                if (ci->num_outputs == 0) {
                    crtc = cand;
                    break;
                }
            }
        }
        if (!crtc)
            return Err(EBUSY, "no free CRTC for output " + std::string(name));

        if (auto g = grow_screen(static_cast<uint32_t>(x) + mit->second.width,
                                 static_cast<uint32_t>(y) + mit->second.height);
            !g.ok())
            return g;

        xcb_randr_output_t out = o->id;
        xcb_generic_error_t *e = nullptr;
        Reply<xcb_randr_set_crtc_config_reply_t> r(xcb_randr_set_crtc_config_reply(
            c_,
            xcb_randr_set_crtc_config(c_, crtc, XCB_CURRENT_TIME, s.config_ts,
                                      static_cast<int16_t>(x), static_cast<int16_t>(y), mode_id,
                                      XCB_RANDR_ROTATION_ROTATE_0, 1, &out),
            &e));
        if (!r)
            return x_error("RandR SetCrtcConfig", e);
        if (r->status != XCB_RANDR_SET_CONFIG_SUCCESS)
            return Err(EIO, std::string("RandR SetCrtcConfig status ") +
                                set_config_status_name(r->status));
        return Ok();
    }

    Result<void> disable_output(std::string_view name) override {
        auto snap = probe(/*reprobe=*/false);
        if (!snap.ok())
            return snap.error();
        const Snapshot &s = snap.value();
        const OutInfo *o = find(s, name);
        if (!o)
            return Err(ENODEV, "RandR output " + std::string(name) + " not found");
        if (!o->crtc)
            return Ok();
        xcb_generic_error_t *e = nullptr;
        Reply<xcb_randr_set_crtc_config_reply_t> r(xcb_randr_set_crtc_config_reply(
            c_,
            xcb_randr_set_crtc_config(c_, o->crtc, XCB_CURRENT_TIME, s.config_ts, 0, 0, XCB_NONE,
                                      XCB_RANDR_ROTATION_ROTATE_0, 0, nullptr),
            &e));
        if (!r)
            return x_error("RandR SetCrtcConfig(off)", e);
        if (r->status != XCB_RANDR_SET_CONFIG_SUCCESS)
            return Err(EIO, std::string("RandR SetCrtcConfig(off) status ") +
                                set_config_status_name(r->status));
        return Ok();
    }

    Result<void> set_enum_property(std::string_view name, std::string_view prop,
                                   std::string_view value) override {
        auto snap = probe(/*reprobe=*/false);
        if (!snap.ok())
            return snap.error();
        const OutInfo *o = find(snap.value(), name);
        if (!o)
            return Err(ENODEV, "RandR output " + std::string(name) + " not found");

        auto pa = intern(prop);
        if (!pa.ok())
            return pa.error();
        auto va = intern(value);
        if (!va.ok())
            return va.error();
        const xcb_atom_t patom = pa.value(), vatom = va.value();

        // The property must exist, be a non-range enum and list the requested atom.
        {
            xcb_generic_error_t *e = nullptr;
            Reply<xcb_randr_query_output_property_reply_t> q(xcb_randr_query_output_property_reply(
                c_, xcb_randr_query_output_property(c_, o->id, patom), &e));
            if (!q) {
                if (e && e->error_code == 15 /* BadName: property does not exist */) {
                    std::free(e);
                    return Err(ENOTSUP, "output has no " + std::string(prop) + " property");
                }
                return x_error("RandR QueryOutputProperty", e);
            }
            if (q->range)
                return Err(ENOTSUP, std::string(prop) + " is a range property, not an enum");
            const int32_t *vals = xcb_randr_query_output_property_valid_values(q.get());
            int n = xcb_randr_query_output_property_valid_values_length(q.get());
            bool found = false;
            for (int i = 0; i < n; ++i)
                found = found || static_cast<xcb_atom_t>(vals[i]) == vatom;
            if (!found)
                return Err(ENOTSUP, "'" + std::string(value) + "' is not a supported value of " +
                                        std::string(prop));
        }
        // The current value tells us the property's value type (must be ATOM / format 32).
        {
            xcb_generic_error_t *e = nullptr;
            Reply<xcb_randr_get_output_property_reply_t> g(xcb_randr_get_output_property_reply(
                c_, xcb_randr_get_output_property(c_, o->id, patom, XCB_ATOM_NONE, 0, 1, 0, 0),
                &e));
            if (!g)
                return x_error("RandR GetOutputProperty", e);
            if (g->type != XCB_ATOM_ATOM || g->format != 32)
                return Err(ENOTSUP, std::string(prop) + " is not an ATOM-typed property (type " +
                                        std::to_string(g->type) + ", format " +
                                        std::to_string(g->format) + ")");
        }
        xcb_void_cookie_t ck = xcb_randr_change_output_property_checked(
            c_, o->id, patom, XCB_ATOM_ATOM, 32, XCB_PROP_MODE_REPLACE, 1, &vatom);
        Reply<xcb_generic_error_t> err(xcb_request_check(c_, ck));
        if (err)
            return Err(EIO, "RandR ChangeOutputProperty failed (X error " +
                                std::to_string(err->error_code) + ")");
        return Ok();
    }

    std::optional<std::string> output_changed(const xcb_generic_event_t &ev) override {
        if (first_event_ == 0)
            return std::nullopt;
        uint8_t type = ev.response_type & 0x7f;
        if (type == first_event_ + XCB_RANDR_SCREEN_CHANGE_NOTIFY)
            return std::string("*");
        if (type != first_event_ + XCB_RANDR_NOTIFY)
            return std::nullopt;
        auto *n = reinterpret_cast<const xcb_randr_notify_event_t *>(&ev);
        xcb_randr_output_t id;
        if (n->subCode == XCB_RANDR_NOTIFY_OUTPUT_CHANGE)
            id = n->u.oc.output;
        else if (n->subCode == XCB_RANDR_NOTIFY_OUTPUT_PROPERTY)
            id = n->u.op.output;
        else
            return std::nullopt;
        std::lock_guard<std::mutex> lk(names_mu_);
        auto it = names_.find(id);
        if (it == names_.end())
            return std::string("*"); // unknown id: let the caller re-query
        return it->second;
    }

  private:
    static const OutInfo *find(const Snapshot &s, std::string_view name) {
        for (const auto &o : s.outputs)
            if (o.name == name)
                return &o;
        return nullptr;
    }

    Result<xcb_atom_t> intern(std::string_view s) {
        xcb_generic_error_t *e = nullptr;
        Reply<xcb_intern_atom_reply_t> r(xcb_intern_atom_reply(
            c_, xcb_intern_atom(c_, 0, static_cast<uint16_t>(s.size()), s.data()), &e));
        if (!r)
            return x_error("InternAtom", e);
        return Ok(static_cast<xcb_atom_t>(r->atom));
    }

    // Raises the X screen size so a CRTC placed up to (w,h) fits (xrandr does the same).
    Result<void> grow_screen(uint32_t w, uint32_t h) {
        xcb_screen_t *scr = xcb_setup_roots_iterator(xcb_get_setup(c_)).data;
        xcb_window_t root = scr->root;
        xcb_generic_error_t *e = nullptr;
        Reply<xcb_get_geometry_reply_t> geo(
            xcb_get_geometry_reply(c_, xcb_get_geometry(c_, root), &e));
        if (!geo)
            return x_error("GetGeometry", e);
        uint32_t nw = std::max<uint32_t>(geo->width, w), nh = std::max<uint32_t>(geo->height, h);
        if (nw == geo->width && nh == geo->height)
            return Ok();
        Reply<xcb_randr_get_screen_size_range_reply_t> rg(xcb_randr_get_screen_size_range_reply(
            c_, xcb_randr_get_screen_size_range(c_, root), &e));
        if (!rg)
            return x_error("RandR GetScreenSizeRange", e);
        if (nw > rg->max_width || nh > rg->max_height)
            return Err(ERANGE, "required screen size " + std::to_string(nw) + "x" +
                                   std::to_string(nh) + " exceeds the X maximum");
        // 96 DPI physical size, like xrandr's default.
        auto mm = [](uint32_t px) { return static_cast<uint32_t>(px * 254u / 960u); };
        xcb_void_cookie_t ck = xcb_randr_set_screen_size_checked(
            c_, root, static_cast<uint16_t>(nw), static_cast<uint16_t>(nh), mm(nw), mm(nh));
        Reply<xcb_generic_error_t> err(xcb_request_check(c_, ck));
        if (err)
            return Err(EIO, "RandR SetScreenSize failed (X error " +
                                std::to_string(err->error_code) + ")");
        return Ok();
    }

    // reprobe=true: GetScreenResources (forces a hardware re-probe); false: _Current (cheap).
    Result<Snapshot> probe(bool reprobe) {
        xcb_screen_t *scr = xcb_setup_roots_iterator(xcb_get_setup(c_)).data;
        xcb_window_t root = scr->root;
        Snapshot s;
        std::vector<xcb_randr_output_t> ids;
        xcb_generic_error_t *e = nullptr;
        if (reprobe) {
            Reply<xcb_randr_get_screen_resources_reply_t> r(xcb_randr_get_screen_resources_reply(
                c_, xcb_randr_get_screen_resources(c_, root), &e));
            if (!r)
                return x_error("RandR GetScreenResources", e);
            s.config_ts = r->config_timestamp;
            const auto *o = xcb_randr_get_screen_resources_outputs(r.get());
            ids.assign(o, o + xcb_randr_get_screen_resources_outputs_length(r.get()));
            const auto *m = xcb_randr_get_screen_resources_modes(r.get());
            for (int i = 0; i < xcb_randr_get_screen_resources_modes_length(r.get()); ++i)
                s.mode_infos[m[i].id] = m[i];
        } else {
            Reply<xcb_randr_get_screen_resources_current_reply_t> r(
                xcb_randr_get_screen_resources_current_reply(
                    c_, xcb_randr_get_screen_resources_current(c_, root), &e));
            if (!r)
                return x_error("RandR GetScreenResourcesCurrent", e);
            s.config_ts = r->config_timestamp;
            const auto *o = xcb_randr_get_screen_resources_current_outputs(r.get());
            ids.assign(o, o + xcb_randr_get_screen_resources_current_outputs_length(r.get()));
            const auto *m = xcb_randr_get_screen_resources_current_modes(r.get());
            for (int i = 0; i < xcb_randr_get_screen_resources_current_modes_length(r.get()); ++i)
                s.mode_infos[m[i].id] = m[i];
        }

        std::vector<xcb_randr_get_output_info_cookie_t> cookies;
        cookies.reserve(ids.size());
        for (auto id : ids)
            cookies.push_back(xcb_randr_get_output_info(c_, id, s.config_ts));
        Error first_err{0, {}};
        for (size_t i = 0; i < ids.size(); ++i) {
            xcb_generic_error_t *oe = nullptr;
            Reply<xcb_randr_get_output_info_reply_t> r(
                xcb_randr_get_output_info_reply(c_, cookies[i], &oe));
            if (!r) {
                if (first_err.code == 0)
                    first_err = x_error("RandR GetOutputInfo", oe);
                else
                    std::free(oe);
                continue;
            }
            if (r->status != XCB_RANDR_SET_CONFIG_SUCCESS) {
                if (first_err.code == 0)
                    first_err = stale_status("GetOutputInfo", r->status);
                continue;
            }
            OutInfo o;
            o.id = ids[i];
            o.name.assign(reinterpret_cast<const char *>(xcb_randr_get_output_info_name(r.get())),
                          static_cast<size_t>(xcb_randr_get_output_info_name_length(r.get())));
            o.connected = r->connection == XCB_RANDR_CONNECTION_CONNECTED;
            o.crtc = r->crtc;
            const auto *cr = xcb_randr_get_output_info_crtcs(r.get());
            o.crtcs.assign(cr, cr + xcb_randr_get_output_info_crtcs_length(r.get()));
            const auto *mo = xcb_randr_get_output_info_modes(r.get());
            o.modes.assign(mo, mo + xcb_randr_get_output_info_modes_length(r.get()));
            o.num_preferred = r->num_preferred;
            s.outputs.push_back(std::move(o));
        }
        if (first_err.code != 0)
            return first_err;
        {
            std::lock_guard<std::mutex> lk(names_mu_);
            for (const auto &o : s.outputs)
                names_[o.id] = o.name;
        }
        return Ok(std::move(s));
    }

    xcb_connection_t *c_;
    uint8_t first_event_;
    std::mutex names_mu_;
    std::unordered_map<xcb_randr_output_t, std::string> names_;
};

} // namespace

std::unique_ptr<IRandr> make_xcb_randr(xcb_connection_t *conn) {
    const xcb_query_extension_reply_t *ext = xcb_get_extension_data(conn, &xcb_randr_id);
    uint8_t first = (ext && ext->present) ? ext->first_event : 0;
    return std::make_unique<XcbRandr>(conn, first);
}

} // namespace maya
