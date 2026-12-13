#include "stream_pipeline.hpp"

#include <algorithm>
#include <cerrno>
#include <string>
#include <utility>

#include "hevc_encoder.hpp"
#include "hevc_headers.hpp"
#include "log.hpp"
#include "va_dmabuf_converter.hpp"

namespace maya {

std::function<void()> make_error_hook(IdrRetryGate &gate, std::function<uint64_t()> clock,
                                      std::function<void()> request_idr) {
    return [&gate, clock = std::move(clock), request_idr = std::move(request_idr)]() {
        if (gate.allow(clock()))
            request_idr();
    };
}

EncodePipeline::OnEncoded wrap_on_encoded(IdrRetryGate &gate, EncodePipeline::OnEncoded inner) {
    return [&gate, inner = std::move(inner)](const EncodedFrame &f, uint64_t t) {
        gate.on_success();
        if (inner)
            inner(f, t);
    };
}

namespace {

Result<Rect> output_rect(StreamEnv &env, uint32_t w, uint32_t h) {
    auto randr = make_xcb_randr(env.req_conn);
    auto outs = randr->list_outputs_current();
    if (!outs.ok())
        return outs.error();
    const std::string name = env.out.randr_name();
    for (const auto &o : outs.value())
        if (o.name == name && o.connected && o.crtc_active)
            return Rect{static_cast<uint32_t>(std::max<int32_t>(o.x, 0)),
                        static_cast<uint32_t>(std::max<int32_t>(o.y, 0)), w, h};
    return Err(ENOENT, "output " + name + " not found active in RandR");
}

} // namespace

Result<std::unique_ptr<StreamPipeline>> StreamPipeline::build(StreamEnv &env, const Mode &mode,
                                                              LinkClass link, StreamHooks hooks) {
    const uint32_t w = mode.width, h = mode.height;
    // Re-resolve every time: the CRTC/plane can differ after each enable().
    auto path = env.drm.resolve_current(env.cfg.connector);
    if (!path.ok())
        return path.error();
    auto rect = output_rect(env, w, h);
    if (!rect.ok())
        return rect.error();

    MAYA_LOG(LogLevel::Info, "stream",
             "resolved KMS path: connector_id=%u crtc_id=%u crtc_index=%u plane_id=%u; output rect "
             "%u,%u %ux%u",
             path.value().connector_id, path.value().crtc_id, path.value().crtc_index,
             path.value().primary_plane_id, rect.value().x, rect.value().y, rect.value().w,
             rect.value().h);

    std::unique_ptr<StreamPipeline> sp(new StreamPipeline());
    sp->w_ = w;
    sp->h_ = h;
    sp->rc_ = make_rc_config(w, h, link);
    sp->rect_ = rect.value();
    const Size cs = coded_size(w, h);

    auto cap = KmsPlaneCapture::create(env.drm, path.value());
    if (!cap.ok())
        return cap.error();
    sp->capture_ = std::make_unique<KmsPlaneCapture>(std::move(cap).value());
    sp->capture_->invalidate();

    auto cv = VaDmabufConverter::create(env.va, {w, h, cs.w, cs.h, true});
    if (!cv.ok())
        return cv.error();
    sp->conv_ = std::move(cv).value();

    sp->enc_ = make_hevc_encoder(env.va);
    if (auto c = sp->enc_->configure(make_encoder_config(w, h)); !c.ok())
        return c.error();

    StreamPipeline *self = sp.get();
    sp->pipeline_ = std::make_unique<EncodePipeline>(
        *sp->conv_, *sp->enc_, sp->rc_, w, h,
        wrap_on_encoded(
            sp->gate_, [self, user = std::move(hooks.on_encoded)](const EncodedFrame &f, uint64_t) {
                if (user)
                    user(f, self->pipeline_->last_record());
            }));
    sp->pipeline_->set_on_error(make_error_hook(
        sp->gate_, [] { return now_us(); }, [self] { self->loop_->request_idr(); }));
    EncodePipeline *pipe = sp->pipeline_.get();
    sp->capture_->cache().set_on_evict([pipe](uint32_t id) { pipe->on_evict(id); });

    FrameLoopCallbacks cbs;
    cbs.on_frame = [pipe](const CapturedFrame &f, FrameKind kind, bool force_idr) {
        (void)pipe->on_frame(f, kind, force_idr); // errors: counted + on_error hook inside
    };
    ClockBoostGovernor *gov = &env.gov;
    cbs.on_state_change = [gov, user = std::move(hooks.on_state)](PacerState s) {
        gov->on_state_change(s);
        if (user)
            user(s);
    };
    cbs.on_randr_event = std::move(hooks.on_randr);

    FrameLoopOptions fo;
    fo.output_rect = rect.value();
    fo.on_exit = std::move(hooks.on_loop_exit);
    VirtualOutput *out = &env.out;
    fo.randr_filter = [out](const xcb_generic_event_t &ev) { return out->event_relevant(ev); };
    auto lr =
        FrameLoop::create(env.drm, *sp->capture_, env.ev_conn, path.value(), fo, std::move(cbs));
    if (!lr.ok())
        return lr.error();
    sp->loop_ = std::move(lr).value();
    return sp;
}

Result<void> StreamPipeline::start() {
    auto r = loop_->start();
    if (r.ok())
        started_ = true;
    return r;
}

void StreamPipeline::stop() {
    if (started_ && loop_) {
        (void)loop_->stop();
        started_ = false;
    }
}

StreamPipeline::~StreamPipeline() {
    stop();
    loop_.reset(); // joins nothing more: the capture thread is already gone
    if (capture_)
        capture_->cache().set_on_evict({}); // the pipeline is about to die
    pipeline_.reset();
    conv_.reset();
    enc_.reset();
    capture_.reset();
}

} // namespace maya
