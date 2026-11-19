// S01 spike (throwaway): measure vblank intervals of one DRM connector.
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

static int find_amd_card(char *path, size_t len) {
    DIR *d = opendir("/sys/class/drm");
    if (!d) return -1;
    struct dirent *e;
    int fd = -1;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "card", 4) != 0 || e->d_name[4] < '0' || e->d_name[4] > '9')
            continue;
        if (strchr(e->d_name, '-')) continue;
        char vp[300];
        snprintf(vp, sizeof vp, "/sys/class/drm/%s/device/vendor", e->d_name);
        FILE *f = fopen(vp, "r");
        if (!f) continue;
        unsigned v = 0;
        int ok = fscanf(f, "%x", &v) == 1;
        fclose(f);
        if (!ok || v != 0x1002) continue;
        snprintf(path, len, "/dev/dri/%s", e->d_name);
        fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0 && errno == EACCES) fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) break;
        fprintf(stderr, "open %s: %s\n", path, strerror(errno));
    }
    closedir(d);
    return fd;
}

int main(int argc, char **argv) {
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "usage: %s <connector_name> [count=600]\n", argv[0]);
        return 1;
    }
    const char *want = argv[1];
    int count = argc == 3 ? atoi(argv[2]) : 600;
    if (count < 2) { fprintf(stderr, "count must be >= 2\n"); return 1; }

    char path[300] = "";
    int fd = find_amd_card(path, sizeof path);
    if (fd < 0) { fprintf(stderr, "no usable AMD DRM card found\n"); return 1; }

    drmModeRes *res = drmModeGetResources(fd);
    if (!res) { fprintf(stderr, "drmModeGetResources: %s\n", strerror(errno)); return 1; }

    int found = 0;
    uint32_t crtc_id = 0;
    int crtc_index = -1;
    for (int i = 0; i < res->count_connectors && !found; i++) {
        drmModeConnector *c = drmModeGetConnector(fd, res->connectors[i]);
        if (!c) continue;
        char name[64];
        snprintf(name, sizeof name, "%s-%u",
                 drmModeGetConnectorTypeName(c->connector_type), c->connector_type_id);
        if (strcmp(name, want) == 0) {
            found = 1;
            if (c->encoder_id) {
                drmModeEncoder *enc = drmModeGetEncoder(fd, c->encoder_id);
                if (enc) {
                    crtc_id = enc->crtc_id;
                    drmModeFreeEncoder(enc);
                }
            }
        }
        drmModeFreeConnector(c);
    }
    if (!found) { fprintf(stderr, "connector %s not found on %s\n", want, path); return 2; }
    if (!crtc_id) { fprintf(stderr, "connector %s has no encoder/crtc (disabled)\n", want); return 2; }
    for (int i = 0; i < res->count_crtcs; i++)
        if (res->crtcs[i] == crtc_id) { crtc_index = i; break; }
    if (crtc_index < 0) { fprintf(stderr, "crtc %u not in resources\n", crtc_id); return 2; }
    drmModeFreeResources(res);

    unsigned flags = DRM_VBLANK_RELATIVE;
    if (crtc_index == 1) flags |= DRM_VBLANK_SECONDARY;
    else if (crtc_index > 1)
        flags |= ((unsigned)crtc_index << DRM_VBLANK_HIGH_CRTC_SHIFT) & DRM_VBLANK_HIGH_CRTC_MASK;

    double *t = malloc(sizeof(double) * count);
    if (!t) return 1;
    unsigned prev_seq = 0;
    long missed = 0;
    for (int i = 0; i < count; i++) {
        drmVBlank vbl;
        memset(&vbl, 0, sizeof vbl);
        vbl.request.type = (drmVBlankSeqType)flags;
        vbl.request.sequence = 1;
        if (drmWaitVBlank(fd, &vbl) != 0) {
            fprintf(stderr, "drmWaitVBlank: %s\n", strerror(errno));
            return 1;
        }
        t[i] = vbl.reply.tval_sec * 1000.0 + vbl.reply.tval_usec / 1000.0;
        if (i > 0 && vbl.reply.sequence != prev_seq + 1)
            missed += (long)(vbl.reply.sequence - prev_seq - 1);
        prev_seq = vbl.reply.sequence;
    }

    int n = count - 1;
    double sum = 0, mn = 1e18, mx = 0;
    for (int i = 0; i < n; i++) {
        double d = t[i + 1] - t[i];
        sum += d;
        if (d < mn) mn = d;
        if (d > mx) mx = d;
    }
    double mean = sum / n, var = 0;
    for (int i = 0; i < n; i++) {
        double d = t[i + 1] - t[i] - mean;
        var += d * d;
    }
    double sd = sqrt(var / n);

    printf("card: %s\nconnector: %s\ncrtc_id: %u\ncrtc_index: %d\n", path, want, crtc_id, crtc_index);
    printf("samples: %d\nmean_ms: %.4f\nstd_ms: %.4f\nmin_ms: %.4f\nmax_ms: %.4f\n", n, mean, sd, mn, mx);
    printf("missed: %ld\nrefresh_hz: %.3f\n", missed, 1000.0 / mean);
    free(t);
    close(fd);
    return 0;
}
