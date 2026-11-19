// S02 spike (throwaway): watch the primary plane FB of a connector per vblank.
#define _GNU_SOURCE
#include <math.h>
#include <stdlib.h>
#include <time.h>
#include "kms_util.h"

static const char *fcc(uint32_t f, char *b) {
    for (int i = 0; i < 4; i++) {
        char c = (char)((f >> (8 * i)) & 0xff);
        b[i] = (c >= 32 && c < 127) ? c : '?';
    }
    b[4] = 0;
    return b;
}

static void decode_mod(uint64_t m) {
    if (m == DRM_FORMAT_MOD_LINEAR) { printf("  modifier: LINEAR\n"); return; }
    if (m == DRM_FORMAT_MOD_INVALID) { printf("  modifier: INVALID (none reported)\n"); return; }
    if ((m >> 56) != DRM_FORMAT_MOD_VENDOR_AMD) { printf("  modifier vendor 0x%02x (not AMD)\n", (unsigned)(m >> 56)); return; }
    printf("  AMD: TILE_VERSION=%llu TILE=%llu DCC=%llu DCC_RETILE=%llu DCC_PIPE_ALIGN=%llu "
           "DCC_INDEPENDENT_64B=%llu DCC_INDEPENDENT_128B=%llu DCC_MAX_COMPRESSED_BLOCK=%llu "
           "DCC_CONSTANT_ENCODE=%llu PIPE_XOR_BITS=%llu BANK_XOR_BITS=%llu PACKERS=%llu RB=%llu PIPE=%llu\n",
           (unsigned long long)AMD_FMT_MOD_GET(TILE_VERSION, m), (unsigned long long)AMD_FMT_MOD_GET(TILE, m),
           (unsigned long long)AMD_FMT_MOD_GET(DCC, m), (unsigned long long)AMD_FMT_MOD_GET(DCC_RETILE, m),
           (unsigned long long)AMD_FMT_MOD_GET(DCC_PIPE_ALIGN, m),
           (unsigned long long)AMD_FMT_MOD_GET(DCC_INDEPENDENT_64B, m),
           (unsigned long long)AMD_FMT_MOD_GET(DCC_INDEPENDENT_128B, m),
           (unsigned long long)AMD_FMT_MOD_GET(DCC_MAX_COMPRESSED_BLOCK, m),
           (unsigned long long)AMD_FMT_MOD_GET(DCC_CONSTANT_ENCODE, m),
           (unsigned long long)AMD_FMT_MOD_GET(PIPE_XOR_BITS, m), (unsigned long long)AMD_FMT_MOD_GET(BANK_XOR_BITS, m),
           (unsigned long long)AMD_FMT_MOD_GET(PACKERS, m), (unsigned long long)AMD_FMT_MOD_GET(RB, m),
           (unsigned long long)AMD_FMT_MOD_GET(PIPE, m));
}

static void describe_fb(int fd, uint32_t fb_id) {
    drmModeFB2 *fb = drmModeGetFB2(fd, fb_id);
    if (!fb) { printf("fb %u: GetFB2 failed: %s\n", fb_id, strerror(errno)); return; }
    char cc[5];
    printf("fb %u: %ux%u fourcc=%s flags=0x%x modifier=0x%016llx\n", fb_id, fb->width, fb->height,
           fcc(fb->pixel_format, cc), fb->flags, (unsigned long long)fb->modifier);
    decode_mod(fb->modifier);
    int np = 0, nh = 0;
    for (int i = 0; i < 4; i++) {
        if (fb->pitches[i]) np++;
        if (fb->handles[i]) nh++;
    }
    printf("  planes(pitches)=%d handles=%d", np, nh);
    for (int i = 0; i < np; i++) printf(" [%d: pitch=%u offset=%u]", i, fb->pitches[i], fb->offsets[i]);
    printf("\n");
    if (nh == 0) printf("  no handles (need CAP_SYS_ADMIN)\n");
    uint32_t closed[4]; int nc = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t h = fb->handles[i];
        if (!h) continue;
        int dup = 0;
        for (int j = 0; j < nc; j++) if (closed[j] == h) dup = 1;
        if (dup) continue;
        closed[nc++] = h;
        drmCloseBufferHandle(fd, h);
    }
    drmModeFreeFB2(fb);
}

static void print_src(const struct kms_src *s) {
    printf("plane src=%u,%u %ux%u -> crtc=%d,%d %ux%u\n", s->src_x, s->src_y, s->src_w, s->src_h,
           s->crtc_x, s->crtc_y, s->crtc_w, s->crtc_h);
}

static int cmpd(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: %s <conn> <seconds> [--csv out.csv]\n", argv[0]); return 1; }
    const char *conn = argv[1];
    double secs = atof(argv[2]);
    const char *csvp = NULL;
    for (int i = 3; i < argc; i++) if (!strcmp(argv[i], "--csv") && i + 1 < argc) csvp = argv[++i];

    char path[300];
    int fd = kms_open_amd(path, sizeof path);
    if (fd < 0) { fprintf(stderr, "open AMD card: %s\n", strerror(-fd)); return 1; }
    uint32_t crtc_id, plane_id;
    int crtc_index;
    int r = kms_find(fd, conn, &crtc_id, &crtc_index, &plane_id);
    if (r) { fprintf(stderr, "kms_find %s: %s\n", conn, strerror(-r)); return 2; }
    printf("card=%s conn=%s crtc_id=%u crtc_index=%d plane_id=%u\n", path, conn, crtc_id, crtc_index, plane_id);

    drmModeCrtc *crtc = drmModeGetCrtc(fd, crtc_id);
    if (crtc) {
        printf("crtc x=%u y=%u mode=%s %ux%u@%u\n", crtc->x, crtc->y, crtc->mode_valid ? crtc->mode.name : "(invalid)",
               crtc->mode.hdisplay, crtc->mode.vdisplay, crtc->mode.vrefresh);
        drmModeFreeCrtc(crtc);
    }
    FILE *csv = NULL;
    if (csvp) {
        csv = fopen(csvp, "w");
        if (!csv) { perror(csvp); return 1; }
        fprintf(csv, "idx,t_us,fb_id,changed\n");
    }

    size_t cap = 1024, nv = 0;
    uint64_t *ts = malloc(cap * sizeof *ts);
    uint32_t *ids = malloc(cap * sizeof *ids);
    unsigned char *chg = malloc(cap);
    uint32_t uniq[4096]; int nu = 0;
    uint32_t prev_fb = 0;
    struct kms_src prev_src; memset(&prev_src, 0, sizeof prev_src);
    int have_src = 0;
    uint64_t t0 = 0, t = 0;
    while (1) {
        r = kms_wait_vblank(fd, crtc_index, &t);
        if (r) { fprintf(stderr, "wait_vblank: %s\n", strerror(-r)); break; }
        if (!t0) t0 = t;
        if ((double)(t - t0) / 1e6 > secs) break;
        uint32_t fb; struct kms_src src;
        r = kms_plane_fb(fd, plane_id, &fb, &src);
        if (r) { fprintf(stderr, "plane_fb: %s\n", strerror(-r)); break; }
        if (!have_src || memcmp(&src, &prev_src, sizeof src)) {
            printf("[t=%.3fs] ", (double)(t - t0) / 1e6);
            print_src(&src);
            prev_src = src; have_src = 1;
        }
        int changed = nv > 0 && fb != prev_fb;
        if (nv == 0 || changed) {
            int seen = 0;
            for (int i = 0; i < nu; i++) if (uniq[i] == fb) seen = 1;
            if (!seen) {
                if (nu < 4096) uniq[nu++] = fb;
                printf("[t=%.3fs] new ", (double)(t - t0) / 1e6);
                describe_fb(fd, fb);
            }
        }
        if (nv == cap) {
            cap *= 2;
            ts = realloc(ts, cap * sizeof *ts); ids = realloc(ids, cap * sizeof *ids); chg = realloc(chg, cap);
            if (!ts || !ids || !chg) { fprintf(stderr, "oom\n"); return 1; }
        }
        ts[nv] = t; ids[nv] = fb; chg[nv] = (unsigned char)changed; nv++;
        if (csv) fprintf(csv, "%zu,%llu,%u,%d\n", nv - 1, (unsigned long long)t, fb, changed);
        prev_fb = fb;
    }
    if (csv) fclose(csv);

    // summary
    size_t nchg = 0, ni = 0;
    double *iv = malloc((nv + 1) * sizeof *iv);
    uint64_t last = 0;
    int have_last = 0;
    for (size_t i = 0; i < nv; i++) {
        if (!chg[i]) continue;
        nchg++;
        if (have_last) iv[ni++] = (double)(ts[i] - last) / 1000.0;
        last = ts[i]; have_last = 1;
    }
    double mean_v = nv > 1 ? (double)(ts[nv - 1] - ts[0]) / 1000.0 / (double)(nv - 1) : 0;
    printf("\n== summary ==\nvblanks=%zu changes=%zu unique_fb_ids=%d:", nv, nchg, nu);
    for (int i = 0; i < nu; i++) printf(" %u", uniq[i]);
    printf("\nmean_vblank_interval_ms=%.4f\n", mean_v);
    if (ni) {
        qsort(iv, ni, sizeof *iv, cmpd);
        size_t out = 0;
        for (size_t i = 0; i < ni; i++) if (fabs(iv[i] - 16.7) > 1.0) out++;
        printf("change intervals=%zu p50_ms=%.3f p95_ms=%.3f outside_16.7+-1ms=%.3f\n", ni, iv[ni / 2],
               iv[(size_t)((double)(ni - 1) * 0.95)], (double)out / (double)ni);
        printf("histogram (1 ms buckets, non-empty):\n");
        size_t i = 0;
        while (i < ni) {
            long b = (long)floor(iv[i]);
            size_t c = 0;
            while (i < ni && (long)floor(iv[i]) == b) { c++; i++; }
            printf("  [%ld,%ld) ms: %zu\n", b, b + 1, c);
        }
    } else printf("fewer than 2 changes: no interval stats\n");
    close(fd);
    return 0;
}
