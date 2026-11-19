// S02 spike (throwaway): KMS helpers. Header-only, C11. All functions return 0/fd or -errno.
#ifndef KMS_UTIL_H
#define KMS_UTIL_H
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm_fourcc.h>

struct kms_src {
    uint32_t src_x, src_y, src_w, src_h; // 16.16 converted to integer pixels
    int32_t crtc_x, crtc_y;
    uint32_t crtc_w, crtc_h;
};

// Opens the first AMD (vendor 0x1002) DRM card. Returns fd or -errno.
static inline int kms_open_amd(char *path_out, size_t n) {
    DIR *d = opendir("/sys/class/drm");
    if (!d) return -errno;
    struct dirent *e;
    int ret = -ENODEV;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "card", 4) != 0 || e->d_name[4] < '0' || e->d_name[4] > '9') continue;
        if (strchr(e->d_name, '-')) continue;
        char vp[300];
        snprintf(vp, sizeof vp, "/sys/class/drm/%s/device/vendor", e->d_name);
        FILE *f = fopen(vp, "r");
        if (!f) continue;
        unsigned v = 0;
        int ok = fscanf(f, "%x", &v) == 1;
        fclose(f);
        if (!ok || v != 0x1002) continue;
        char p[300];
        snprintf(p, sizeof p, "/dev/dri/%s", e->d_name);
        int fd = open(p, O_RDWR | O_CLOEXEC);
        if (fd < 0) { ret = -errno; continue; }
        drmSetClientCap(fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1);
        // SRC_*/CRTC_* plane props are only exposed to atomic-capable clients (read-only use here).
        drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1);
        if (path_out && n) snprintf(path_out, n, "%s", p);
        ret = fd;
        break;
    }
    closedir(d);
    return ret;
}

// Reads a property value by name from a DRM object. Returns 0 or -ENOENT/-errno.
static inline int kms_obj_prop(int fd, uint32_t obj_id, uint32_t obj_type, const char *name, uint64_t *val) {
    drmModeObjectProperties *pr = drmModeObjectGetProperties(fd, obj_id, obj_type);
    if (!pr) return -errno ? -errno : -ENOENT;
    int ret = -ENOENT;
    for (uint32_t i = 0; i < pr->count_props && ret != 0; i++) {
        drmModePropertyRes *p = drmModeGetProperty(fd, pr->props[i]);
        if (!p) continue;
        if (strcmp(p->name, name) == 0) { *val = pr->prop_values[i]; ret = 0; }
        drmModeFreeProperty(p);
    }
    drmModeFreeObjectProperties(pr);
    return ret;
}

// Finds CRTC and primary plane for connector name like "DP-5". Requires connector enabled.
static inline int kms_find(int fd, const char *conn_name, uint32_t *crtc_id, int *crtc_index, uint32_t *plane_id) {
    drmModeRes *res = drmModeGetResources(fd);
    if (!res) return -errno ? -errno : -EIO;
    int ret = -ENOENT;
    uint32_t cid = 0;
    int found = 0;
    for (int i = 0; i < res->count_connectors && !found; i++) {
        drmModeConnector *c = drmModeGetConnector(fd, res->connectors[i]);
        if (!c) continue;
        char name[64];
        snprintf(name, sizeof name, "%s-%u", drmModeGetConnectorTypeName(c->connector_type), c->connector_type_id);
        if (strcmp(name, conn_name) == 0) {
            found = 1;
            ret = -ENODEV; // connector exists but no CRTC
            if (c->encoder_id) {
                drmModeEncoder *enc = drmModeGetEncoder(fd, c->encoder_id);
                if (enc) { cid = enc->crtc_id; drmModeFreeEncoder(enc); }
            }
        }
        drmModeFreeConnector(c);
    }
    int idx = -1;
    if (cid) {
        for (int i = 0; i < res->count_crtcs; i++)
            if (res->crtcs[i] == cid) { idx = i; break; }
        if (idx < 0) cid = 0;
    }
    drmModeFreeResources(res);
    if (!cid) return ret;

    drmModePlaneRes *pres = drmModeGetPlaneResources(fd);
    if (!pres) return -errno ? -errno : -EIO;
    uint32_t pick = 0, fallback = 0;
    for (uint32_t i = 0; i < pres->count_planes && !pick; i++) {
        uint32_t pid = pres->planes[i];
        uint64_t type = 0;
        if (kms_obj_prop(fd, pid, DRM_MODE_OBJECT_PLANE, "type", &type) != 0) continue;
        if (type != DRM_PLANE_TYPE_PRIMARY) continue;
        drmModePlane *pl = drmModeGetPlane(fd, pid);
        if (!pl) continue;
        if (pl->crtc_id == cid) pick = pid;
        else if (!fallback && (pl->possible_crtcs & (1u << idx))) fallback = pid;
        drmModeFreePlane(pl);
    }
    drmModeFreePlaneResources(pres);
    if (!pick) pick = fallback;
    if (!pick) return -ENOENT;
    *crtc_id = cid; *crtc_index = idx; *plane_id = pick;
    return 0;
}

// Reads current fb_id and geometry of a plane.
static inline int kms_plane_fb(int fd, uint32_t plane_id, uint32_t *fb_id, struct kms_src *src) {
    drmModePlane *pl = drmModeGetPlane(fd, plane_id);
    if (!pl) return -errno ? -errno : -ENOENT;
    *fb_id = pl->fb_id;
    drmModeFreePlane(pl);
    if (!src) return 0;
    uint64_t v;
    int r;
    #define KMS_P(nm, expr) do { r = kms_obj_prop(fd, plane_id, DRM_MODE_OBJECT_PLANE, nm, &v); if (r) return r; expr; } while (0)
    KMS_P("SRC_X", src->src_x = (uint32_t)(v >> 16));
    KMS_P("SRC_Y", src->src_y = (uint32_t)(v >> 16));
    KMS_P("SRC_W", src->src_w = (uint32_t)(v >> 16));
    KMS_P("SRC_H", src->src_h = (uint32_t)(v >> 16));
    KMS_P("CRTC_X", src->crtc_x = (int32_t)(int64_t)v);
    KMS_P("CRTC_Y", src->crtc_y = (int32_t)(int64_t)v);
    KMS_P("CRTC_W", src->crtc_w = (uint32_t)v);
    KMS_P("CRTC_H", src->crtc_h = (uint32_t)v);
    #undef KMS_P
    return 0;
}

// Waits for the next vblank on a CRTC; returns kernel timestamp in microseconds.
static inline int kms_wait_vblank(int fd, int crtc_index, uint64_t *t_us) {
    unsigned flags = DRM_VBLANK_RELATIVE;
    if (crtc_index == 1) flags |= DRM_VBLANK_SECONDARY;
    else if (crtc_index > 1) flags |= ((unsigned)crtc_index << DRM_VBLANK_HIGH_CRTC_SHIFT) & DRM_VBLANK_HIGH_CRTC_MASK;
    drmVBlank vbl;
    memset(&vbl, 0, sizeof vbl);
    vbl.request.type = (drmVBlankSeqType)flags;
    vbl.request.sequence = 1;
    if (drmWaitVBlank(fd, &vbl) != 0) return -errno ? -errno : -EIO;
    if (t_us) *t_us = (uint64_t)vbl.reply.tval_sec * 1000000ull + (uint64_t)vbl.reply.tval_usec;
    return 0;
}
#endif
