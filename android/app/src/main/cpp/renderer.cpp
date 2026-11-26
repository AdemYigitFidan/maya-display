#include "renderer.hpp"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <media/NdkImage.h>
#include <media/NdkImageReader.h>
#include <pthread.h>

#include <algorithm>
#include <cstring>

#include "core/clock.hpp"
#include "log.hpp"
#include "perf_hint.hpp"

namespace maya::client {

namespace {

constexpr size_t kCacheSize = 16;

// Shared vertex shader. Four corners (0,0) (1,0) (0,1) (1,1), y = 0 is the top row.
// u_rect = NDC (x0, y0, x1, y1); u_uv = (u0, v0, u1, v1).
const char *const kVertexBody = R"(
precision highp float;
IN vec2 a_corner;
uniform vec4 u_rect;
uniform vec4 u_uv;
OUT vec2 v_uv;
void main() {
    vec2 p = mix(u_rect.xy, u_rect.zw, a_corner);
    gl_Position = vec4(p, 0.0, 1.0);
    v_uv = mix(u_uv.xy, u_uv.zw, a_corner);
}
)";

const char *const kVs3Head = "#version 300 es\n#define IN in\n#define OUT out\n";
const char *const kVs2Head = "#define IN attribute\n#define OUT varying\n";

const char *const kFsOes3 = R"(#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
precision highp float; // mediump is fp16 on Mali: ~1 texel error across 2944 px
uniform samplerExternalOES u_tex;
in vec2 v_uv;
out vec4 o_color;
void main() { o_color = texture(u_tex, v_uv); }
)";

const char *const kFsOes2 = R"(#extension GL_OES_EGL_image_external : require
#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif
uniform samplerExternalOES u_tex;
varying vec2 v_uv;
void main() { gl_FragColor = texture2D(u_tex, v_uv); }
)";

const char *const kFsCursor3 = R"(#version 300 es
precision mediump float;
uniform sampler2D u_tex;
in vec2 v_uv;
out vec4 o_color;
void main() { o_color = texture(u_tex, v_uv); }
)";

const char *const kFsCursor2 = R"(precision mediump float;
uniform sampler2D u_tex;
varying vec2 v_uv;
void main() { gl_FragColor = texture2D(u_tex, v_uv); }
)";

bool has_ext(const char *list, const char *name) {
    if (list == nullptr)
        return false;
    const size_t n = std::strlen(name);
    for (const char *p = list; (p = std::strstr(p, name)) != nullptr; p += n) {
        const bool start_ok = (p == list) || p[-1] == ' ';
        const bool end_ok = p[n] == ' ' || p[n] == '\0';
        if (start_ok && end_ok)
            return true;
    }
    return false;
}

GLuint compile(GLenum type, const char *head, const char *body) {
    GLuint s = glCreateShader(type);
    const char *srcs[2] = {head, body};
    glShaderSource(s, 2, srcs, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = {0};
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        MAYA_LOGE("shader compile failed: %s", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

GLuint link_program(GLuint vs, GLuint fs) {
    if (vs == 0 || fs == 0)
        return 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glBindAttribLocation(p, 0, "a_corner");
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512] = {0};
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        MAYA_LOGE("program link failed: %s", log);
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

} // namespace

// Everything below is touched only by the render thread.
struct Renderer::Impl {
    Renderer &r;
    explicit Impl(Renderer &owner) : r(owner) {}

    struct CacheEntry {
        bool used = false;
        uint64_t id = 0;
        EGLImageKHR image = EGL_NO_IMAGE_KHR;
        GLuint tex = 0;
        bool nearest = false;
        uint64_t last_use = 0;
    };

    EGLDisplay dpy = EGL_NO_DISPLAY;
    EGLConfig config = nullptr;
    EGLContext ctx = EGL_NO_CONTEXT;
    EGLSurface pbuf = EGL_NO_SURFACE; // keeps the context current while no window is attached
    EGLSurface win_surface = EGL_NO_SURFACE;
    ANativeWindow *win = nullptr;

    PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC get_native_client_buffer = nullptr;
    PFNEGLCREATEIMAGEKHRPROC create_image = nullptr;
    PFNEGLDESTROYIMAGEKHRPROC destroy_image = nullptr;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_target_texture = nullptr;
    PFNEGLCREATESYNCKHRPROC create_sync = nullptr;
    PFNEGLDESTROYSYNCKHRPROC destroy_sync = nullptr;
    PFNEGLDUPNATIVEFENCEFDANDROIDPROC dup_fence_fd = nullptr;

    GLuint vbo = 0;
    GLuint prog_video = 0, prog_cursor = 0;
    GLint video_u_rect = -1, video_u_uv = -1, video_u_tex = -1;
    GLint cursor_u_rect = -1, cursor_u_uv = -1, cursor_u_tex = -1;
    GLuint cursor_tex = 0;
    int cursor_tex_w = 0, cursor_tex_h = 0;
    bool cursor_valid = false;
    uint16_t cur_w = 0, cur_h = 0;
    int16_t cur_hot_x = 0, cur_hot_y = 0;
    MayaCursorPos cur_pos{};

    AImageReader *reader = nullptr;
    ANativeWindow *reader_window = nullptr;
    std::array<CacheEntry, kCacheSize> cache{};
    uint64_t use_clock = 0;

    // Last drawn image, kept for cursor-only redraws.
    AImage *held = nullptr;
    CacheEntry *held_entry = nullptr;
    uint64_t held_id = 0;
    AImageCropRect held_crop{};
    int held_buf_w = 0, held_buf_h = 0;
    int held_crop_w = 0, held_crop_h = 0;

    bool ts_warned = false;

    // ---- setup / teardown -------------------------------------------------------------------

    bool init() {
        dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, nullptr, nullptr)) {
            MAYA_LOGE("eglInitialize failed (0x%x)", eglGetError());
            return false;
        }
        const char *egl_ext = eglQueryString(dpy, EGL_EXTENSIONS);
        const bool ext_client = has_ext(egl_ext, "EGL_ANDROID_get_native_client_buffer");
        const bool ext_image = has_ext(egl_ext, "EGL_KHR_image_base");
        const bool ext_fence = has_ext(egl_ext, "EGL_ANDROID_native_fence_sync");
        MAYA_LOGI("EGL ext: get_native_client_buffer=%d image_base=%d native_fence_sync=%d", ext_client,
                  ext_image, ext_fence);
        if (!ext_client || !ext_image) {
            MAYA_LOGE("required EGL extensions missing");
            return false;
        }
        get_native_client_buffer = reinterpret_cast<PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC>(
            eglGetProcAddress("eglGetNativeClientBufferANDROID"));
        create_image = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
        destroy_image = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
        image_target_texture = reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(
            eglGetProcAddress("glEGLImageTargetTexture2DOES"));
        if (!get_native_client_buffer || !create_image || !destroy_image || !image_target_texture) {
            MAYA_LOGE("EGLImage entry points missing");
            return false;
        }
        if (ext_fence) {
            create_sync = reinterpret_cast<PFNEGLCREATESYNCKHRPROC>(eglGetProcAddress("eglCreateSyncKHR"));
            destroy_sync = reinterpret_cast<PFNEGLDESTROYSYNCKHRPROC>(eglGetProcAddress("eglDestroySyncKHR"));
            dup_fence_fd = reinterpret_cast<PFNEGLDUPNATIVEFENCEFDANDROIDPROC>(
                eglGetProcAddress("eglDupNativeFenceFDANDROID"));
            if (!create_sync || !destroy_sync || !dup_fence_fd)
                create_sync = nullptr; // fall back to glFinish
        }

        const EGLint cfg_attrs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE,
                                    EGL_WINDOW_BIT | EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                                    EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
        EGLint n = 0;
        if (!eglChooseConfig(dpy, cfg_attrs, &config, 1, &n) || n < 1) {
            // Retry without the pbuffer bit; the context then runs surfaceless between windows.
            const EGLint cfg2[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                                   EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                                   EGL_NONE};
            if (!eglChooseConfig(dpy, cfg2, &config, 1, &n) || n < 1) {
                MAYA_LOGE("eglChooseConfig failed (0x%x)", eglGetError());
                return false;
            }
        }
        const EGLint ctx_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        ctx = eglCreateContext(dpy, config, EGL_NO_CONTEXT, ctx_attrs);
        if (ctx == EGL_NO_CONTEXT) {
            MAYA_LOGE("eglCreateContext failed (0x%x)", eglGetError());
            return false;
        }
        const EGLint pb_attrs[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
        pbuf = eglCreatePbufferSurface(dpy, config, pb_attrs);
        if (pbuf == EGL_NO_SURFACE)
            MAYA_LOGW("pbuffer unavailable, using surfaceless context (0x%x)", eglGetError());
        if (!eglMakeCurrent(dpy, pbuf, pbuf, ctx)) {
            MAYA_LOGE("eglMakeCurrent failed (0x%x)", eglGetError());
            return false;
        }

        const char *gl_ext = reinterpret_cast<const char *>(glGetString(GL_EXTENSIONS));
        const bool essl3 = has_ext(gl_ext, "GL_OES_EGL_image_external_essl3");
        const bool oes = has_ext(gl_ext, "GL_OES_EGL_image_external");
        MAYA_LOGI("GL ext: image_external_essl3=%d image_external=%d renderer=%s", essl3, oes,
                  reinterpret_cast<const char *>(glGetString(GL_RENDERER)));
        if (!essl3 && !oes) {
            MAYA_LOGE("GL_OES_EGL_image_external missing");
            return false;
        }

        GLuint vs = compile(GL_VERTEX_SHADER, essl3 ? kVs3Head : kVs2Head, kVertexBody);
        GLuint fs_v = essl3 ? compile(GL_FRAGMENT_SHADER, "", kFsOes3) : compile(GL_FRAGMENT_SHADER, "", kFsOes2);
        GLuint fs_c =
            essl3 ? compile(GL_FRAGMENT_SHADER, "", kFsCursor3) : compile(GL_FRAGMENT_SHADER, "", kFsCursor2);
        prog_video = link_program(vs, fs_v);
        // The cursor program may use a different GLSL flavor than the video one; both come from
        // the same flag here so the shared vertex shader is compatible with both.
        prog_cursor = link_program(vs, fs_c);
        if (vs)
            glDeleteShader(vs);
        if (fs_v)
            glDeleteShader(fs_v);
        if (fs_c)
            glDeleteShader(fs_c);
        if (!prog_video || !prog_cursor)
            return false;
        video_u_rect = glGetUniformLocation(prog_video, "u_rect");
        video_u_uv = glGetUniformLocation(prog_video, "u_uv");
        video_u_tex = glGetUniformLocation(prog_video, "u_tex");
        cursor_u_rect = glGetUniformLocation(prog_cursor, "u_rect");
        cursor_u_uv = glGetUniformLocation(prog_cursor, "u_uv");
        cursor_u_tex = glGetUniformLocation(prog_cursor, "u_tex");

        static const GLfloat corners[8] = {0, 0, 1, 0, 0, 1, 1, 1};
        glGenBuffers(1, &vbo);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);

        glGenTextures(1, &cursor_tex);
        glBindTexture(GL_TEXTURE_2D, cursor_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        return glGetError() == GL_NO_ERROR;
    }

    void release_context() {
        if (dpy == EGL_NO_DISPLAY)
            return;
        if (ctx != EGL_NO_CONTEXT) {
            eglMakeCurrent(dpy, pbuf, pbuf, ctx); // GL deletes need a current context
            release_reader();
            drop_surface();
            if (cursor_tex)
                glDeleteTextures(1, &cursor_tex);
            if (vbo)
                glDeleteBuffers(1, &vbo);
            if (prog_video)
                glDeleteProgram(prog_video);
            if (prog_cursor)
                glDeleteProgram(prog_cursor);
            cursor_tex = vbo = prog_video = prog_cursor = 0;
            eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            eglDestroyContext(dpy, ctx);
            ctx = EGL_NO_CONTEXT;
        }
        if (pbuf != EGL_NO_SURFACE)
            eglDestroySurface(dpy, pbuf);
        pbuf = EGL_NO_SURFACE;
        eglTerminate(dpy);
        dpy = EGL_NO_DISPLAY;
    }

    // ---- images / cache ---------------------------------------------------------------------

    // Release an acquired image exactly once. A native fence (when available) tells the producer
    // when the GPU has finished sampling it; otherwise glFinish makes the release immediate-safe.
    void release_image(AImage *img) {
        if (img == nullptr)
            return;
        int fd = -1;
        bool fenced = false;
        if (create_sync != nullptr) {
            EGLSyncKHR sync = create_sync(dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, nullptr);
            if (sync != EGL_NO_SYNC_KHR) {
                glFlush(); // the fence fd only materializes once the commands are flushed
                fd = dup_fence_fd(dpy, sync);
                destroy_sync(dpy, sync);
                fenced = fd != EGL_NO_NATIVE_FENCE_FD_ANDROID;
            }
        }
        if (!fenced) {
            glFinish();
            fd = -1;
        }
        AImage_deleteAsync(img, fd); // takes ownership of fd
    }

    void drop_held() {
        if (held != nullptr) {
            release_image(held);
            held = nullptr;
        }
        held_entry = nullptr;
        held_id = 0;
    }

    void clear_cache() {
        for (CacheEntry &e : cache) {
            if (!e.used)
                continue;
            if (e.tex)
                glDeleteTextures(1, &e.tex);
            if (e.image != EGL_NO_IMAGE_KHR)
                destroy_image(dpy, e.image);
            e = CacheEntry{};
        }
        held_entry = nullptr;
    }

    void release_reader() {
        drop_held();
        clear_cache();
        if (reader != nullptr) {
            AImageReader_delete(reader); // also invalidates reader_window
            reader = nullptr;
            reader_window = nullptr;
        }
    }

    CacheEntry *lookup(AHardwareBuffer *hb) {
        uint64_t id = 0;
        if (AHardwareBuffer_getId(hb, &id) != 0)
            return nullptr;
        ++use_clock;
        CacheEntry *free_slot = nullptr, *lru = nullptr;
        for (CacheEntry &e : cache) {
            if (!e.used) {
                if (!free_slot)
                    free_slot = &e;
                continue;
            }
            if (e.id == id) {
                e.last_use = use_clock;
                return &e;
            }
            if (e.id != held_id && (lru == nullptr || e.last_use < lru->last_use))
                lru = &e;
        }
        CacheEntry *slot = free_slot != nullptr ? free_slot : lru;
        if (slot == nullptr)
            return nullptr;
        if (slot->used) { // evict
            glDeleteTextures(1, &slot->tex);
            destroy_image(dpy, slot->image);
            *slot = CacheEntry{};
        }
        const EGLint attrs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
        EGLImageKHR img = create_image(dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID,
                                       get_native_client_buffer(hb), attrs);
        if (img == EGL_NO_IMAGE_KHR) {
            MAYA_LOGE("eglCreateImageKHR failed (0x%x)", eglGetError());
            return nullptr;
        }
        GLuint tex = 0;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, tex);
        image_target_texture(GL_TEXTURE_EXTERNAL_OES, static_cast<GLeglImageOES>(img));
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        slot->used = true;
        slot->id = id;
        slot->image = img;
        slot->tex = tex;
        slot->nearest = false;
        slot->last_use = use_clock;
        return slot;
    }

    // ---- commands ---------------------------------------------------------------------------

    ANativeWindow *prepare(uint16_t w, uint16_t h) {
        release_reader();
        AImageReader *rd = nullptr;
        media_status_t st = AImageReader_newWithUsage(w, h, AIMAGE_FORMAT_PRIVATE,
                                                      AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE, 4, &rd);
        if (st != AMEDIA_OK || rd == nullptr) {
            MAYA_LOGE("AImageReader_newWithUsage(%u,%u) failed: %d", w, h, static_cast<int>(st));
            return nullptr;
        }
        AImageReader_ImageListener lst{};
        lst.context = &r.event_;
        lst.onImageAvailable = [](void *ctxp, AImageReader *) { static_cast<Event *>(ctxp)->signal(); };
        AImageReader_setImageListener(rd, &lst);
        ANativeWindow *window = nullptr;
        if (AImageReader_getWindow(rd, &window) != AMEDIA_OK || window == nullptr) {
            MAYA_LOGE("AImageReader_getWindow failed");
            AImageReader_delete(rd);
            return nullptr;
        }
        reader = rd;
        reader_window = window;
        MAYA_LOGI("image reader ready %ux%u", w, h);
        return window;
    }

    void drop_surface() {
        if (win_surface != EGL_NO_SURFACE || win != nullptr) {
            eglMakeCurrent(dpy, pbuf, pbuf, ctx);
            if (win_surface != EGL_NO_SURFACE)
                eglDestroySurface(dpy, win_surface);
            win_surface = EGL_NO_SURFACE;
            if (win != nullptr)
                ANativeWindow_release(win);
            win = nullptr;
        }
    }

    void attach_surface(ANativeWindow *w) {
        drop_surface();
        if (w == nullptr)
            return;
        win = w;
        win_surface = eglCreateWindowSurface(dpy, config, w, nullptr);
        if (win_surface == EGL_NO_SURFACE) {
            MAYA_LOGE("eglCreateWindowSurface failed (0x%x)", eglGetError());
            ANativeWindow_release(win);
            win = nullptr;
            return;
        }
        if (!eglMakeCurrent(dpy, win_surface, win_surface, ctx)) {
            MAYA_LOGE("eglMakeCurrent(window) failed (0x%x)", eglGetError());
            eglMakeCurrent(dpy, pbuf, pbuf, ctx);
            eglDestroySurface(dpy, win_surface);
            win_surface = EGL_NO_SURFACE;
            ANativeWindow_release(win);
            win = nullptr;
            return;
        }
        eglSwapInterval(dpy, 0);
        // Hint only (G9): the display mode is chosen by Kotlin, this just reports the source rate.
        ANativeWindow_setFrameRate(win, 60.0f, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_FIXED_SOURCE);
    }

    // ---- drawing ----------------------------------------------------------------------------

    void sync_cursor() {
        std::lock_guard<std::mutex> lk(r.cursor_mu_);
        if (r.cursor_shape_dirty_) {
            r.cursor_shape_dirty_ = false;
            cur_w = r.cursor_w_;
            cur_h = r.cursor_h_;
            cur_hot_x = r.cursor_hot_x_;
            cur_hot_y = r.cursor_hot_y_;
            glBindTexture(GL_TEXTURE_2D, cursor_tex);
            if (cursor_tex_w != cur_w || cursor_tex_h != cur_h) {
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, cur_w, cur_h, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                             r.cursor_rgba_.data());
                cursor_tex_w = cur_w;
                cursor_tex_h = cur_h;
            } else {
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, cur_w, cur_h, GL_RGBA, GL_UNSIGNED_BYTE,
                                r.cursor_rgba_.data());
            }
            cursor_valid = true;
        }
        cur_pos = r.cursor_pos_;
        r.cursor_dirty_ = false;
    }

    // Full redraw of the current held image (or black when there is none).
    void draw() {
        EGLint sw = 0, sh = 0;
        eglQuerySurface(dpy, win_surface, EGL_WIDTH, &sw);
        eglQuerySurface(dpy, win_surface, EGL_HEIGHT, &sh);
        if (sw <= 0 || sh <= 0)
            return;
        sync_cursor();
        glViewport(0, 0, sw, sh);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        Rect fit{};
        if (held != nullptr && held_entry != nullptr) {
            fit = aspect_fit(held_crop_w, held_crop_h, sw, sh);
            glViewport(fit.x, sh - fit.y - fit.h, fit.w, fit.h); // GL origin is bottom-left
            const bool want_nearest = is_one_to_one(held_crop_w, held_crop_h, fit);
            glUseProgram(prog_video);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_EXTERNAL_OES, held_entry->tex);
            if (held_entry->nearest != want_nearest) {
                const GLint f = want_nearest ? GL_NEAREST : GL_LINEAR;
                glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, f);
                glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, f);
                held_entry->nearest = want_nearest;
            }
            glUniform1i(video_u_tex, 0);
            glUniform4f(video_u_rect, -1.0f, 1.0f, 1.0f, -1.0f);
            const Uv held_uv = crop_to_uv(held_crop.left, held_crop.top, held_crop.right, held_crop.bottom,
                                          held_buf_w, held_buf_h, !want_nearest);
            glUniform4f(video_u_uv, held_uv.u0, held_uv.v0, held_uv.u1, held_uv.v1);
            glDisable(GL_BLEND);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

            const uint32_t lw = r.logical_w_.load(std::memory_order_relaxed);
            const uint32_t lh = r.logical_h_.load(std::memory_order_relaxed);
            if (cursor_valid && cur_pos.visible != 0 && lw != 0 && lh != 0) {
                Rect c = cursor_rect(cur_pos, cur_w, cur_h, cur_hot_x, cur_hot_y, static_cast<int>(lw),
                                     static_cast<int>(lh), fit);
                if (c.w > 0 && c.h > 0) {
                    glViewport(0, 0, sw, sh);
                    glUseProgram(prog_cursor);
                    glBindTexture(GL_TEXTURE_2D, cursor_tex);
                    glUniform1i(cursor_u_tex, 0);
                    const float x0 = 2.0f * static_cast<float>(c.x) / static_cast<float>(sw) - 1.0f;
                    const float x1 = 2.0f * static_cast<float>(c.x + c.w) / static_cast<float>(sw) - 1.0f;
                    const float y0 = 1.0f - 2.0f * static_cast<float>(c.y) / static_cast<float>(sh);
                    const float y1 = 1.0f - 2.0f * static_cast<float>(c.y + c.h) / static_cast<float>(sh);
                    glUniform4f(cursor_u_rect, x0, y0, x1, y1);
                    glUniform4f(cursor_u_uv, 0.0f, 0.0f, 1.0f, 1.0f);
                    glEnable(GL_BLEND);
                    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
                    glDisable(GL_BLEND);
                }
            }
        }
        if (!eglSwapBuffers(dpy, win_surface))
            MAYA_LOGW("eglSwapBuffers failed (0x%x)", eglGetError());
    }

    // Handles a newly acquired image. Returns true if it was drawn.
    void present_new(AImage *img) {
        AHardwareBuffer *hb = nullptr;
        AImageCropRect crop{};
        AHardwareBuffer_Desc desc{};
        if (AImage_getHardwareBuffer(img, &hb) != AMEDIA_OK || hb == nullptr) {
            AImage_deleteAsync(img, -1);
            return;
        }
        AHardwareBuffer_describe(hb, &desc);
        if (AImage_getCropRect(img, &crop) != AMEDIA_OK || crop.right <= crop.left || crop.bottom <= crop.top)
            crop = AImageCropRect{0, 0, static_cast<int32_t>(desc.width), static_cast<int32_t>(desc.height)};
        CacheEntry *e = win_surface != EGL_NO_SURFACE ? lookup(hb) : nullptr;
        if (e == nullptr) {
            AImage_deleteAsync(img, -1);
            return;
        }
        int64_t ts_ns = 0;
        AImage_getTimestamp(img, &ts_ns);

        AImage *old = held;
        held = img;
        held_entry = e;
        AHardwareBuffer_getId(hb, &held_id);
        held_crop_w = crop.right - crop.left;
        held_crop_h = crop.bottom - crop.top;
        held_crop = crop;
        held_buf_w = static_cast<int>(desc.width);
        held_buf_h = static_cast<int>(desc.height);
        draw();
        const uint64_t t_swap = now_us();
        record_stats(static_cast<uint32_t>(static_cast<uint64_t>(ts_ns) / 1000ull), t_swap);
        release_image(old);
    }

    void record_stats(uint32_t seq, uint64_t t_swap) {
        const FrameTrace &tr = r.stats_.trace[seq & 63];
        r.stats_.rendered.fetch_add(1, std::memory_order_relaxed);
        // The slot must belong to this sequence (it is reused every 64 frames); also validates the
        // timestamp -> seq mapping on device (task 11).
        const bool match = trace_matches(tr, seq);
        const uint64_t t_recv = tr.t_recv.load(std::memory_order_relaxed);
        const uint64_t t_dec = tr.t_decoded.load(std::memory_order_relaxed);
        if (!match || t_recv == 0 || t_dec < t_recv || t_swap < t_dec || t_swap - t_dec > 1000000ull) {
            if (!ts_warned) {
                ts_warned = true;
                MAYA_LOGW("frame timestamp/trace mismatch (seq=%u); latency sample skipped", seq);
            }
            return;
        }
        // decode_us is recorded by the decoder thread (single writer), not here.
        r.stats_.render_us.add(static_cast<uint32_t>(t_swap - t_dec));
        r.stats_.recv_swap_us.add(static_cast<uint32_t>(t_swap - t_recv));
        MayaFrameSample s{};
        s.seq = seq;
        s.t_recv_us = t_recv;
        s.t_decoded_us = t_dec;
        s.t_swap_us = t_swap;
        r.stats_.samples.push(s);
    }
};

Renderer::Renderer(Stats &stats) : stats_(stats) {}

Renderer::~Renderer() { stop(); }

bool Renderer::start() {
    std::unique_lock<std::mutex> lk(mu_);
    if (thread_.joinable())
        return running_;
    stop_.store(false);
    init_done_ = false;
    running_ = false;
    thread_ = std::thread([this] { thread_main(); });
    cv_.wait(lk, [this] { return init_done_; });
    if (!running_) {
        lk.unlock();
        thread_.join();
        return false;
    }
    return true;
}

void Renderer::stop() {
    if (!thread_.joinable())
        return;
    stop_.store(true);
    event_.signal();
    thread_.join();
}

void Renderer::thread_main() {
    pthread_setname_np(pthread_self(), "maya-render");
    Impl impl(*this);
    const bool ok = impl.init();
    {
        std::lock_guard<std::mutex> lk(mu_);
        running_ = ok;
        init_done_ = true;
    }
    cv_.notify_all();

    bool surface_dirty = false;
    const auto hint = ok ? PerfHint::create_for_current_thread() : nullptr;
    while (ok && !stop_.load(std::memory_order_acquire)) {
        event_.wait_for_ms(250);
        if (stop_.load(std::memory_order_acquire))
            break;

        // 1. Command.
        CmdKind kind = CmdKind::None;
        uint16_t w = 0, h = 0;
        ANativeWindow *win = nullptr;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (pending_) {
                kind = cmd_kind_;
                w = cmd_w_;
                h = cmd_h_;
                win = cmd_win_;
                cmd_win_ = nullptr;
            }
        }
        if (kind != CmdKind::None) {
            ANativeWindow *result = nullptr;
            if (kind == CmdKind::Prepare) {
                result = impl.prepare(w, h);
            } else {
                impl.attach_surface(win);
                surface_dirty = true;
            }
            {
                std::lock_guard<std::mutex> lk(mu_);
                cmd_result_ = result;
                pending_ = false;
            }
            cv_.notify_all();
        }

        // 2. New image, if any. Without a surface the image is returned immediately so the codec
        // output queue keeps flowing.
        AImage *img = nullptr;
        if (impl.reader != nullptr && AImageReader_acquireLatestImage(impl.reader, &img) != AMEDIA_OK)
            img = nullptr;
        bool drew = false;
        if (img != nullptr) {
            if (impl.win_surface != EGL_NO_SURFACE) {
                const uint64_t t0 = now_us();
                impl.present_new(img);
                perf_report(hint, static_cast<int64_t>(now_us() - t0) * 1000);
                drew = true;
            } else {
                AImage_deleteAsync(img, -1);
            }
        }

        // 3. Cursor-only / surface-only redraw (the back buffer is undefined after a swap, so
        // this is always a full draw).
        if (!drew && impl.win_surface != EGL_NO_SURFACE) {
            bool cursor_dirty;
            {
                std::lock_guard<std::mutex> lk(cursor_mu_);
                cursor_dirty = cursor_dirty_;
            }
            if (cursor_dirty || surface_dirty)
                impl.draw();
        }
        surface_dirty = false;
    }

    // Shutdown: fail any waiting command, then release everything on this thread.
    {
        std::lock_guard<std::mutex> lk(mu_);
        running_ = false;
        init_done_ = true;
        if (pending_ && cmd_win_ != nullptr) {
            ANativeWindow_release(cmd_win_);
            cmd_win_ = nullptr;
        }
        pending_ = false;
        cmd_result_ = nullptr;
    }
    cv_.notify_all();
    impl.release_context();
}

bool Renderer::run_cmd(CmdKind kind, uint16_t w, uint16_t h, ANativeWindow *win, ANativeWindow **out) {
    std::lock_guard<std::mutex> caller(caller_mu_);
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!running_) {
            if (win != nullptr)
                ANativeWindow_release(win);
            return false;
        }
        cmd_kind_ = kind;
        cmd_w_ = w;
        cmd_h_ = h;
        cmd_win_ = win;
        cmd_result_ = nullptr;
        pending_ = true;
    }
    event_.signal();
    std::unique_lock<std::mutex> lk(mu_);
    cv_.wait(lk, [this] { return !pending_; });
    if (out != nullptr)
        *out = cmd_result_;
    return true;
}

ANativeWindow *Renderer::prepare_reader(uint16_t w, uint16_t h) {
    ANativeWindow *out = nullptr;
    run_cmd(CmdKind::Prepare, w, h, nullptr, &out);
    return out;
}

void Renderer::set_surface(ANativeWindow *win) { run_cmd(CmdKind::Surface, 0, 0, win, nullptr); }

void Renderer::set_logical(uint16_t w, uint16_t h) {
    logical_w_.store(w, std::memory_order_relaxed);
    logical_h_.store(h, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(cursor_mu_);
        cursor_dirty_ = true;
    }
    event_.signal();
}

void Renderer::on_cursor_shape(const MayaCursorShape &shape, std::span<const uint8_t> argb) {
    if (shape.w == 0 || shape.h == 0 || shape.w > kCursorMax || shape.h > kCursorMax)
        return;
    const size_t bytes = static_cast<size_t>(shape.w) * shape.h * 4;
    if (argb.size() < bytes)
        return;
    {
        std::lock_guard<std::mutex> lk(cursor_mu_);
        argb_to_rgba(argb.first(bytes), std::span<uint8_t>(cursor_rgba_.data(), bytes));
        cursor_w_ = shape.w;
        cursor_h_ = shape.h;
        cursor_hot_x_ = shape.hot_x;
        cursor_hot_y_ = shape.hot_y;
        cursor_shape_dirty_ = true;
        cursor_dirty_ = true;
    }
    event_.signal();
}

void Renderer::on_cursor_pos(const MayaCursorPos &pos) {
    {
        std::lock_guard<std::mutex> lk(cursor_mu_);
        cursor_pos_ = pos;
        cursor_dirty_ = true;
    }
    event_.signal();
}

} // namespace maya::client
