// THROWAWAY spike S02: KMS plane FB -> libva DRM_PRIME_2 import -> VPP (RGB->NV12) -> HEVC Main low-delay-P encode.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <limits.h>
#include <libgen.h>
#include <va/va.h>
#include <va/va_drm.h>
#include <va/va_drmcommon.h>
#include <va/va_vpp.h>
#include <va/va_enc_hevc.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm_fourcc.h>
#include "kms_util.h"

#define DIE(...) do { fprintf(stderr, "vaenc: " __VA_ARGS__); fputc('\n', stderr); exit(1); } while (0)
#define VACHK(call) do { VAStatus s_ = (call); if (s_ != VA_STATUS_SUCCESS) \
    DIE("%s failed at line %d: %s (%d)", #call, __LINE__, vaErrorStr(s_), s_); } while (0)

static uint64_t now_us(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + ts.tv_nsec / 1000;
}

/* ---------------- bit writer / NAL ---------------- */
typedef struct { uint8_t b[1024]; size_t n; } bw_t; /* n = bits */
static void bw_put(bw_t *w, int nbits, uint32_t v) {
    for (int i = nbits - 1; i >= 0; i--) {
        if (w->n / 8 >= sizeof w->b) DIE("bitwriter overflow");
        if (w->n % 8 == 0) w->b[w->n / 8] = 0;
        if ((v >> i) & 1) w->b[w->n / 8] |= 0x80 >> (w->n % 8);
        w->n++;
    }
}
static void bw_ue(bw_t *w, uint32_t v) {
    uint64_t x = (uint64_t)v + 1; int len = 0;
    while ((x >> len) > 1) len++;
    bw_put(w, len, 0); bw_put(w, len + 1, (uint32_t)x);
}
static void bw_se(bw_t *w, int32_t v) { bw_ue(w, v > 0 ? (uint32_t)(2 * v - 1) : (uint32_t)(-2 * v)); }
static void bw_trailing(bw_t *w) { bw_put(w, 1, 1); while (w->n % 8) bw_put(w, 1, 0); }

/* append start code + 2-byte NAL header + EPB-escaped RBSP; returns new length */
static size_t nal_append(uint8_t *out, size_t len, int type, const bw_t *r) {
    static const uint8_t sc[4] = {0, 0, 0, 1};
    memcpy(out + len, sc, 4); len += 4;
    out[len++] = (uint8_t)(type << 1); out[len++] = 1;
    int zeros = 0;
    for (size_t i = 0; i < r->n / 8; i++) {
        uint8_t c = r->b[i];
        if (zeros >= 2 && c <= 3) { out[len++] = 3; zeros = 0; }
        out[len++] = c; zeros = c == 0 ? zeros + 1 : 0;
    }
    return len;
}

/* ---------------- encoder parameter set ---------------- */
typedef struct {
    int W, H, aw, ah;          /* display and coded (aligned to 8) size */
    int ctb_log2, tb_max_log2; /* CTB size, max TB size */
    int amp, sao, strong_intra, cu_qp_delta;
    int log2_max_poc_lsb;
    int level_idc;
    int depth_inter, depth_intra;
    int init_qp_pps;
} enc_cfg_t;

static void write_ptl(bw_t *w, int level) {
    bw_put(w, 2, 0); bw_put(w, 1, 0); bw_put(w, 5, 1);     /* profile_space, tier, profile_idc=1 */
    bw_put(w, 32, 0x60000000u);                            /* compat flags 1,2 */
    bw_put(w, 1, 1); bw_put(w, 1, 0); bw_put(w, 1, 0); bw_put(w, 1, 1); /* progressive,interlaced,non_packed,frame_only */
    bw_put(w, 32, 0); bw_put(w, 12, 0);                    /* 43 reserved + 1 flag */
    bw_put(w, 8, (uint32_t)level);
}
static size_t build_vps(uint8_t *o, size_t len, const enc_cfg_t *c) {
    bw_t w = {0};
    bw_put(&w, 4, 0); bw_put(&w, 1, 1); bw_put(&w, 1, 1); bw_put(&w, 6, 0); bw_put(&w, 3, 0);
    bw_put(&w, 1, 1); bw_put(&w, 16, 0xffff);
    write_ptl(&w, c->level_idc);
    bw_put(&w, 1, 1); bw_ue(&w, 1); bw_ue(&w, 0); bw_ue(&w, 0);
    bw_put(&w, 6, 0); bw_ue(&w, 0); bw_put(&w, 1, 0); bw_put(&w, 1, 0);
    bw_trailing(&w);
    return nal_append(o, len, 32, &w);
}
static size_t build_sps(uint8_t *o, size_t len, const enc_cfg_t *c) {
    bw_t w = {0};
    bw_put(&w, 4, 0); bw_put(&w, 3, 0); bw_put(&w, 1, 1);
    write_ptl(&w, c->level_idc);
    bw_ue(&w, 0); bw_ue(&w, 1);
    bw_ue(&w, (uint32_t)c->aw); bw_ue(&w, (uint32_t)c->ah);
    int crop = c->aw != c->W || c->ah != c->H;
    bw_put(&w, 1, (uint32_t)crop);
    if (crop) { bw_ue(&w, 0); bw_ue(&w, (uint32_t)(c->aw - c->W) / 2); bw_ue(&w, 0); bw_ue(&w, (uint32_t)(c->ah - c->H) / 2); }
    bw_ue(&w, 0); bw_ue(&w, 0);                              /* bit depths */
    bw_ue(&w, (uint32_t)c->log2_max_poc_lsb - 4);
    bw_put(&w, 1, 1); bw_ue(&w, 1); bw_ue(&w, 0); bw_ue(&w, 0); /* sub_layer_ordering_info */
    bw_ue(&w, 0);                                            /* log2_min_cb_minus3 */
    bw_ue(&w, (uint32_t)(c->ctb_log2 - 3));
    bw_ue(&w, 0);                                            /* log2_min_tb_minus2 */
    bw_ue(&w, (uint32_t)(c->tb_max_log2 - 2));
    bw_ue(&w, (uint32_t)c->depth_inter); bw_ue(&w, (uint32_t)c->depth_intra);
    bw_put(&w, 1, 0);                                        /* scaling_list_enabled */
    bw_put(&w, 1, (uint32_t)c->amp);
    bw_put(&w, 1, (uint32_t)c->sao);
    bw_put(&w, 1, 0);                                        /* pcm */
    bw_ue(&w, 0);                                            /* num_short_term_ref_pic_sets */
    bw_put(&w, 1, 0);                                        /* long_term_ref_pics_present */
    bw_put(&w, 1, 0);                                        /* sps_temporal_mvp */
    bw_put(&w, 1, (uint32_t)c->strong_intra);
    bw_put(&w, 1, 1);                                        /* vui_parameters_present */
    bw_put(&w, 1, 0); bw_put(&w, 1, 0);                      /* aspect_ratio, overscan_info */
    bw_put(&w, 1, 1); bw_put(&w, 3, 5); bw_put(&w, 1, 0);    /* video_signal_type, format=5, full_range=0 */
    bw_put(&w, 1, 1); bw_put(&w, 8, 1); bw_put(&w, 8, 1); bw_put(&w, 8, 1); /* colour desc: 709 */
    bw_put(&w, 1, 0); bw_put(&w, 1, 0); bw_put(&w, 1, 0); bw_put(&w, 1, 0); /* chroma_loc, neutral, field_seq, frame_field_info */
    bw_put(&w, 1, 0); bw_put(&w, 1, 0); bw_put(&w, 1, 0);    /* default_display_window, timing_info, bitstream_restriction */
    bw_put(&w, 1, 0);                                        /* sps_extension_present */
    bw_trailing(&w);
    return nal_append(o, len, 33, &w);
}
static size_t build_pps(uint8_t *o, size_t len, const enc_cfg_t *c) {
    bw_t w = {0};
    bw_ue(&w, 0); bw_ue(&w, 0);
    bw_put(&w, 1, 0); bw_put(&w, 1, 0); bw_put(&w, 3, 0); bw_put(&w, 1, 0); /* dep slices, output_flag, extra bits, sign hiding */
    bw_put(&w, 1, 1);                                        /* cabac_init_present */
    bw_ue(&w, 0); bw_ue(&w, 0);
    bw_se(&w, c->init_qp_pps - 26);
    bw_put(&w, 1, 0); bw_put(&w, 1, 0);                      /* constrained_intra, transform_skip */
    bw_put(&w, 1, (uint32_t)c->cu_qp_delta);
    if (c->cu_qp_delta) bw_ue(&w, 0);
    bw_se(&w, 0); bw_se(&w, 0);
    bw_put(&w, 1, 0); bw_put(&w, 1, 0); bw_put(&w, 1, 0); bw_put(&w, 1, 0); /* slice chroma offs, wp, wbp, transquant bypass */
    bw_put(&w, 1, 0); bw_put(&w, 1, 0);                      /* tiles, entropy sync */
    bw_put(&w, 1, 1);                                        /* loop_filter_across_slices */
    bw_put(&w, 1, 0); bw_put(&w, 1, 0); bw_put(&w, 1, 0);    /* deblock ctrl, scaling list, lists_mod */
    bw_ue(&w, 0);
    bw_put(&w, 1, 0); bw_put(&w, 1, 0);
    bw_trailing(&w);
    return nal_append(o, len, 34, &w);
}

/* ---------------- stats ---------------- */
static int cmpd(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
static void print_stat(const char *name, double *v, int n) {
    if (n <= 0) { printf("  %-9s (no samples)\n", name); return; }
    qsort(v, (size_t)n, sizeof *v, cmpd);
    printf("  %-9s p50=%8.0f p95=%8.0f max=%8.0f us (n=%d)\n", name, v[n / 2], v[(int)floor(0.95 * (n - 1))], v[n - 1], n);
}

/* ---------------- capability dump ---------------- */
typedef struct { uint32_t bit; const char *name; } bitname_t;
static void print_bits(const char *label, uint32_t v, const bitname_t *t) {
    printf("  %s = 0x%08x [", label, v);
    for (; t->name; t++) if (v & t->bit) printf(" %s", t->name);
    printf(" ]\n");
}
static const bitname_t RC_BITS[] = {{VA_RC_NONE,"NONE"},{VA_RC_CBR,"CBR"},{VA_RC_VBR,"VBR"},{VA_RC_VCM,"VCM"},{VA_RC_CQP,"CQP"},
    {VA_RC_VBR_CONSTRAINED,"VBR_CONSTRAINED"},{VA_RC_ICQ,"ICQ"},{VA_RC_MB,"MB"},{VA_RC_CFS,"CFS"},{VA_RC_PARALLEL,"PARALLEL"},
    {VA_RC_QVBR,"QVBR"},{VA_RC_AVBR,"AVBR"},{VA_RC_TCBRC,"TCBRC"},{0,NULL}};
static const bitname_t PH_BITS[] = {{VA_ENC_PACKED_HEADER_SEQUENCE,"SEQUENCE"},{VA_ENC_PACKED_HEADER_PICTURE,"PICTURE"},
    {VA_ENC_PACKED_HEADER_SLICE,"SLICE"},{VA_ENC_PACKED_HEADER_MISC,"MISC"},{VA_ENC_PACKED_HEADER_RAW_DATA,"RAW_DATA"},{0,NULL}};
static const bitname_t SS_BITS[] = {{VA_ENC_SLICE_STRUCTURE_POWER_OF_TWO_ROWS,"POWER_OF_TWO_ROWS"},{VA_ENC_SLICE_STRUCTURE_ARBITRARY_MACROBLOCKS,"ARBITRARY_MB"},
    {VA_ENC_SLICE_STRUCTURE_EQUAL_ROWS,"EQUAL_ROWS"},{VA_ENC_SLICE_STRUCTURE_MAX_SLICE_SIZE,"MAX_SLICE_SIZE"},
    {VA_ENC_SLICE_STRUCTURE_ARBITRARY_ROWS,"ARBITRARY_ROWS"},{VA_ENC_SLICE_STRUCTURE_EQUAL_MULTI_ROWS,"EQUAL_MULTI_ROWS"},{0,NULL}};
static const bitname_t IR_BITS[] = {{VA_ENC_INTRA_REFRESH_ROLLING_COLUMN,"ROLLING_COLUMN"},{VA_ENC_INTRA_REFRESH_ROLLING_ROW,"ROLLING_ROW"},
    {VA_ENC_INTRA_REFRESH_ADAPTIVE,"ADAPTIVE"},{VA_ENC_INTRA_REFRESH_CYCLIC,"CYCLIC"},{VA_ENC_INTRA_REFRESH_P_FRAME,"P_FRAME"},
    {VA_ENC_INTRA_REFRESH_B_FRAME,"B_FRAME"},{VA_ENC_INTRA_REFRESH_MULTI_REF,"MULTI_REF"},{0,NULL}};

static int has_entrypoint(VADisplay d, VAProfile p, VAEntrypoint e) {
    VAEntrypoint eps[32]; int n = 0;
    if (vaQueryConfigEntrypoints(d, p, eps, &n) != VA_STATUS_SUCCESS) return 0;
    for (int i = 0; i < n; i++) if (eps[i] == e) return 1;
    return 0;
}
static VAConfigAttribValEncHEVCFeatures g_feat; static int g_have_feat;
static VAConfigAttribValEncHEVCBlockSizes g_blk; static int g_have_blk;
static uint32_t g_packed_caps, g_rc_caps; static int g_maxframe_ok;

static void dump_caps(VADisplay d) {
    printf("== VA capability dump ==\n");
    int nprof = vaMaxNumProfiles(d); VAProfile *pl = calloc((size_t)nprof, sizeof *pl); int np = 0;
    if (vaQueryConfigProfiles(d, pl, &np) == VA_STATUS_SUCCESS) {
        printf("  profiles (%d):", np); for (int i = 0; i < np; i++) printf(" %d", (int)pl[i]); printf("\n");
    }
    free(pl);
    int hevc = has_entrypoint(d, VAProfileHEVCMain, VAEntrypointEncSlice);
    printf("  HEVCMain/EncSlice: %s\n", hevc ? "yes" : "NO");
    printf("  VideoProc (VAProfileNone/VAEntrypointVideoProc): %s\n", has_entrypoint(d, VAProfileNone, VAEntrypointVideoProc) ? "yes" : "NO");
    printf("  AV1Profile0/EncSlice: %s\n", has_entrypoint(d, VAProfileAV1Profile0, VAEntrypointEncSlice) ? "yes" : "no");
    printf("  H264 High/EncSlice: %s\n", has_entrypoint(d, VAProfileH264High, VAEntrypointEncSlice) ? "yes" : "no");
    if (!hevc) return;
    VAConfigAttrib a[] = {{VAConfigAttribRTFormat,0},{VAConfigAttribRateControl,0},{VAConfigAttribEncPackedHeaders,0},
        {VAConfigAttribEncMaxRefFrames,0},{VAConfigAttribEncSliceStructure,0},{VAConfigAttribEncQualityRange,0},
        {VAConfigAttribMaxFrameSize,0},{VAConfigAttribEncIntraRefresh,0},{VAConfigAttribEncHEVCFeatures,0},{VAConfigAttribEncHEVCBlockSizes,0}};
    int n = (int)(sizeof a / sizeof a[0]);
    VACHK(vaGetConfigAttributes(d, VAProfileHEVCMain, VAEntrypointEncSlice, a, n));
    for (int i = 0; i < n; i++) {
        if (a[i].value == VA_ATTRIB_NOT_SUPPORTED) { printf("  attr %d: NOT SUPPORTED\n", a[i].type); continue; }
        uint32_t v = a[i].value;
        switch (a[i].type) {
        case VAConfigAttribRTFormat: printf("  RTFormat = 0x%08x [%s%s%s%s]\n", v, v & VA_RT_FORMAT_YUV420 ? " YUV420" : "",
            v & VA_RT_FORMAT_YUV420_10 ? " YUV420_10" : "", v & VA_RT_FORMAT_YUV444 ? " YUV444" : "", v & VA_RT_FORMAT_RGB32 ? " RGB32" : ""); break;
        case VAConfigAttribRateControl: g_rc_caps = v; print_bits("RateControl", v, RC_BITS); break;
        case VAConfigAttribEncPackedHeaders: g_packed_caps = v; print_bits("EncPackedHeaders", v, PH_BITS); break;
        case VAConfigAttribEncMaxRefFrames: printf("  EncMaxRefFrames = 0x%08x (L0=%u L1=%u)\n", v, v & 0xffff, v >> 16); break;
        case VAConfigAttribEncSliceStructure: print_bits("EncSliceStructure", v, SS_BITS); break;
        case VAConfigAttribEncQualityRange: printf("  EncQualityRange = %u (levels 1..%u)\n", v, v); break;
        case VAConfigAttribMaxFrameSize: g_maxframe_ok = v & 1; printf("  MaxFrameSize = 0x%x (max_frame_size=%u multiple_pass=%u)\n", v, v & 1, (v >> 1) & 1); break;
        case VAConfigAttribEncIntraRefresh: print_bits("EncIntraRefresh", v, IR_BITS); break;
        case VAConfigAttribEncHEVCFeatures: {
            g_feat.value = v; g_have_feat = 1; VAConfigAttribValEncHEVCFeatures f = g_feat;
            printf("  EncHEVCFeatures = 0x%08x (0=n/a 1=supported 2=required): scaling_lists=%u amp=%u sao=%u pcm=%u temporal_mvp=%u "
                   "strong_intra=%u dep_slices=%u sign_hiding=%u constr_intra=%u transform_skip=%u cu_qp_delta=%u wp=%u transquant_bypass=%u\n", v,
                   f.bits.scaling_lists, f.bits.amp, f.bits.sao, f.bits.pcm, f.bits.temporal_mvp, f.bits.strong_intra_smoothing,
                   f.bits.dependent_slices, f.bits.sign_data_hiding, f.bits.constrained_intra_pred, f.bits.transform_skip,
                   f.bits.cu_qp_delta, f.bits.weighted_prediction, f.bits.transquant_bypass); break; }
        case VAConfigAttribEncHEVCBlockSizes: {
            g_blk.value = v; g_have_blk = 1; VAConfigAttribValEncHEVCBlockSizes b = g_blk;
            printf("  EncHEVCBlockSizes = 0x%08x: log2_max_ctb=%u log2_min_ctb=%u log2_min_cb=%u log2_max_tb=%u log2_min_tb=%u "
                   "depth_inter[%u..%u] depth_intra[%u..%u]\n", v, b.bits.log2_max_coding_tree_block_size_minus3 + 3,
                   b.bits.log2_min_coding_tree_block_size_minus3 + 3, b.bits.log2_min_luma_coding_block_size_minus3 + 3,
                   b.bits.log2_max_luma_transform_block_size_minus2 + 2, b.bits.log2_min_luma_transform_block_size_minus2 + 2,
                   b.bits.min_max_transform_hierarchy_depth_inter, b.bits.max_max_transform_hierarchy_depth_inter,
                   b.bits.min_max_transform_hierarchy_depth_intra, b.bits.max_max_transform_hierarchy_depth_intra); break; }
        default: break;
        }
    }
}

/* ---------------- render node lookup ---------------- */
static int find_render_node(const char *card_path, char *out, size_t n) {
    char tmp[PATH_MAX], real_card[PATH_MAX], cpy[PATH_MAX];
    snprintf(cpy, sizeof cpy, "%s", card_path);
    snprintf(tmp, sizeof tmp, "/sys/class/drm/%s/device", basename(cpy));
    if (!realpath(tmp, real_card)) return -1;
    DIR *d = opendir("/sys/class/drm"); if (!d) return -1;
    struct dirent *e; int rc = -1;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "renderD", 7)) continue;
        char p[PATH_MAX], r[PATH_MAX];
        snprintf(p, sizeof p, "/sys/class/drm/%s/device", e->d_name);
        if (realpath(p, r) && !strcmp(r, real_card)) { snprintf(out, n, "/dev/dri/%s", e->d_name); rc = 0; break; }
    }
    closedir(d); return rc;
}

/* ---------------- options ---------------- */
typedef struct {
    const char *conn; int frames; int chk_w, chk_h; int qp; int qpat[64]; int nqpat;
    int packed; int quality; int vbr; uint32_t bitrate, maxframe; int qp_delta_mode; uint32_t gop;
    const char *out, *csv;
} opt_t;
static void usage(void) {
    puts("usage: vaenc <conn> --frames N [--mode-check WxH] [--qp Q | --qp-pattern a,b,c] [--qp-mode init|delta]\n"
         "             [--packed-headers] [--quality L] [--rc cqp|vbr --bitrate BPS --maxframe BYTES]\n"
         "             [--gop N] [--out f.hevc] [--csv f.csv]\n"
         "  Captures the primary plane of <conn> each vblank, imports FB via DRM_PRIME_2, VPP->NV12, HEVC low-delay-P encode.\n"
         "  Needs CAP_SYS_ADMIN (drmModeGetFB2 handles).  --qp-mode init: pic_init_qp=Q, slice_qp_delta=0;\n"
         "  delta: pic_init_qp=26, slice_qp_delta=Q-26.");
}
static char *missing_val(const char *a) { DIE("missing value for %s", a); return NULL; }
static void parse(int argc, char **argv, opt_t *o) {
    memset(o, 0, sizeof *o); o->frames = 1; o->qp = 28; o->gop = 0x7FFFFFFF;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
#define NEXT (i + 1 < argc ? argv[++i] : missing_val(a))
        if (!strcmp(a, "--help") || !strcmp(a, "-h")) { usage(); exit(0); }
        else if (!strcmp(a, "--frames")) o->frames = atoi(NEXT);
        else if (!strcmp(a, "--mode-check")) { if (sscanf(NEXT, "%dx%d", &o->chk_w, &o->chk_h) != 2) DIE("bad --mode-check"); }
        else if (!strcmp(a, "--qp")) o->qp = atoi(NEXT);
        else if (!strcmp(a, "--qp-pattern")) {
            char *s = strdup(NEXT), *sp, *t = strtok_r(s, ",", &sp);
            while (t && o->nqpat < 64) { o->qpat[o->nqpat++] = atoi(t); t = strtok_r(NULL, ",", &sp); }
            free(s);
        }
        else if (!strcmp(a, "--qp-mode")) { const char *m = NEXT; o->qp_delta_mode = !strcmp(m, "delta"); }
        else if (!strcmp(a, "--packed-headers")) o->packed = 1;
        else if (!strcmp(a, "--quality")) o->quality = atoi(NEXT);
        else if (!strcmp(a, "--rc")) { const char *m = NEXT; o->vbr = !strcmp(m, "vbr"); }
        else if (!strcmp(a, "--bitrate")) o->bitrate = (uint32_t)strtoul(NEXT, NULL, 0);
        else if (!strcmp(a, "--maxframe")) o->maxframe = (uint32_t)strtoul(NEXT, NULL, 0);
        else if (!strcmp(a, "--gop")) o->gop = (uint32_t)strtoul(NEXT, NULL, 0);
        else if (!strcmp(a, "--out")) o->out = NEXT;
        else if (!strcmp(a, "--csv")) o->csv = NEXT;
        else if (a[0] != '-' && !o->conn) o->conn = a;
        else DIE("unknown argument %s (try --help)", a);
    }
    if (!o->conn) { usage(); exit(2); }
    if (o->vbr && !o->bitrate) DIE("--rc vbr needs --bitrate");
}

/* ---------------- imported FB cache ---------------- */
typedef struct { uint32_t fb_id; VASurfaceID surf; int fd; } imp_t;
#define NIMP 16
static imp_t g_imp[NIMP]; static int g_nimp, g_evict;

static VASurfaceID import_fb(VADisplay va, int drm, uint32_t fb_id) {
    drmModeFB2 *fb = drmModeGetFB2(drm, fb_id);
    if (!fb) DIE("drmModeGetFB2(%u) failed: %s (need CAP_SYS_ADMIN)", fb_id, strerror(errno));
    if (!fb->handles[0]) { drmModeFreeFB2(fb); DIE("no FB handles (need CAP_SYS_ADMIN)"); }
    VADRMPRIMESurfaceDescriptor d; memset(&d, 0, sizeof d);
    int fds[4] = {-1, -1, -1, -1}; uint32_t hs[4] = {0}; int nobj = 0;
    /* VADRMPRIMESurfaceDescriptor.fourcc is a VA fourcc; layers[].drm_format is the DRM fourcc. */
    uint32_t va_fcc = 0;
    switch (fb->pixel_format) {
    case DRM_FORMAT_XRGB8888: va_fcc = VA_FOURCC_BGRX; break;
    case DRM_FORMAT_ARGB8888: va_fcc = VA_FOURCC_BGRA; break;
    case DRM_FORMAT_XBGR8888: va_fcc = VA_FOURCC_RGBX; break;
    case DRM_FORMAT_ABGR8888: va_fcc = VA_FOURCC_RGBA; break;
    default: DIE("unsupported DRM format 0x%08x", fb->pixel_format);
    }
    d.fourcc = va_fcc; d.width = fb->width; d.height = fb->height;
    d.num_layers = 1; d.layers[0].drm_format = fb->pixel_format;
    for (int p = 0; p < 4 && fb->pitches[p]; p++) {
        int oi = -1;
        for (int k = 0; k < nobj; k++) if (hs[k] == fb->handles[p]) oi = k;
        if (oi < 0) {
            int pfd = -1;
            if (drmPrimeHandleToFD(drm, fb->handles[p], DRM_CLOEXEC | DRM_RDWR, &pfd)) DIE("drmPrimeHandleToFD(handle %u) failed: %s", fb->handles[p], strerror(errno));
            oi = nobj++; hs[oi] = fb->handles[p]; fds[oi] = pfd;
            off_t sz = lseek(pfd, 0, SEEK_END);
            d.objects[oi].fd = pfd; d.objects[oi].size = sz > 0 ? (uint32_t)sz : fb->pitches[p] * fb->height;
            d.objects[oi].drm_format_modifier = fb->modifier;
        }
        d.layers[0].object_index[p] = (uint32_t)oi; d.layers[0].offset[p] = fb->offsets[p]; d.layers[0].pitch[p] = fb->pitches[p];
        d.layers[0].num_planes++;
    }
    d.num_objects = (uint32_t)nobj;
    for (int k = 0; k < nobj; k++) drmCloseBufferHandle(drm, hs[k]);
    char fcc[5] = {(char)(d.fourcc & 0xff), (char)(d.fourcc >> 8 & 0xff), (char)(d.fourcc >> 16 & 0xff), (char)(d.fourcc >> 24 & 0xff), 0};
    printf("  [import] fb=%u %ux%u fourcc=%s modifier=0x%016llx flags=0x%x objects=%u planes=%u\n", fb_id, d.width, d.height, fcc,
           (unsigned long long)fb->modifier, fb->flags, d.num_objects, d.layers[0].num_planes);
    for (uint32_t k = 0; k < d.num_objects; k++) printf("           obj[%u] fd=%d size=%u modifier=0x%016llx\n", k, d.objects[k].fd, d.objects[k].size, (unsigned long long)d.objects[k].drm_format_modifier);
    for (uint32_t p = 0; p < d.layers[0].num_planes; p++) printf("           plane[%u] obj=%u offset=%u pitch=%u\n", p, d.layers[0].object_index[p], d.layers[0].offset[p], d.layers[0].pitch[p]);
    VASurfaceAttrib at[3]; memset(at, 0, sizeof at);
    at[2].type = VASurfaceAttribPixelFormat; at[2].flags = VA_SURFACE_ATTRIB_SETTABLE;
    at[2].value.type = VAGenericValueTypeInteger; at[2].value.value.i = (int)va_fcc;
    at[0].type = VASurfaceAttribMemoryType; at[0].flags = VA_SURFACE_ATTRIB_SETTABLE;
    at[0].value.type = VAGenericValueTypeInteger; at[0].value.value.i = VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2;
    at[1].type = VASurfaceAttribExternalBufferDescriptor; at[1].flags = VA_SURFACE_ATTRIB_SETTABLE;
    at[1].value.type = VAGenericValueTypePointer; at[1].value.value.p = &d;
    VASurfaceID s = VA_INVALID_SURFACE;
    VAStatus st = vaCreateSurfaces(va, VA_RT_FORMAT_RGB32, fb->width, fb->height, &s, 1, at, 3);
    printf("  [import] vaCreateSurfaces(RGB32, DRM_PRIME_2) -> %s (%d)\n", vaErrorStr(st), st);
    if (st != VA_STATUS_SUCCESS) DIE("vaCreateSurfaces failed: %s - DRM_PRIME_2 import of this modifier rejected (consider EGL fallback)", vaErrorStr(st));
    drmModeFreeFB2(fb);
    imp_t *slot;
    if (g_nimp < NIMP) slot = &g_imp[g_nimp++];
    else { slot = &g_imp[g_evict]; g_evict = (g_evict + 1) % NIMP; vaDestroySurfaces(va, &slot->surf, 1); close(slot->fd); }
    slot->fb_id = fb_id; slot->surf = s; slot->fd = fds[0];
    for (int k = 1; k < nobj; k++) close(fds[k]);
    return s;
}

/* ---------------- misc buffers ---------------- */
static VABufferID misc_buf(VADisplay va, VAContextID ctx, VAEncMiscParameterType type, const void *payload, size_t sz) {
    VABufferID id; VAEncMiscParameterBuffer *m;
    VACHK(vaCreateBuffer(va, ctx, VAEncMiscParameterBufferType, (unsigned)(sizeof *m + sz), 1, NULL, &id));
    VACHK(vaMapBuffer(va, id, (void **)&m)); m->type = type; memcpy(m->data, payload, sz); VACHK(vaUnmapBuffer(va, id));
    return id;
}
static VABufferID plain_buf(VADisplay va, VAContextID ctx, VABufferType t, size_t sz, const void *data) {
    VABufferID id; VACHK(vaCreateBuffer(va, ctx, t, (unsigned)sz, 1, (void *)data, &id)); return id;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    opt_t o; parse(argc, argv, &o);
    char card[512];
    int drm = kms_open_amd(card, sizeof card);
    if (drm < 0) DIE("kms_open_amd failed");
    char rnode[300];
    if (find_render_node(card, rnode, sizeof rnode)) DIE("no render node for %s", card);
    printf("card=%s render=%s\n", card, rnode);
    int rfd = open(rnode, O_RDWR | O_CLOEXEC);
    if (rfd < 0) DIE("open %s: %s", rnode, strerror(errno));
    VADisplay va = vaGetDisplayDRM(rfd); if (!va) DIE("vaGetDisplayDRM failed");
    int maj, min; VACHK(vaInitialize(va, &maj, &min));
    printf("VA-API %d.%d driver: %s\n", maj, min, vaQueryVendorString(va));
    dump_caps(va);
    if (!has_entrypoint(va, VAProfileHEVCMain, VAEntrypointEncSlice)) DIE("HEVC encode unsupported");
    if (o.vbr && !(g_rc_caps & VA_RC_VBR)) DIE("driver lacks VBR");
    if (!o.vbr && !(g_rc_caps & VA_RC_CQP)) DIE("driver lacks CQP");
    int use_packed = o.packed && (g_packed_caps & VA_ENC_PACKED_HEADER_SEQUENCE);
    if (o.packed && !use_packed) printf("NOTE: --packed-headers requested but driver lacks SEQUENCE bit; not submitting\n");
    int packed_pic = use_packed && (g_packed_caps & VA_ENC_PACKED_HEADER_PICTURE);

    uint32_t crtc_id, plane_id; int crtc_idx;
    if (kms_find(drm, o.conn, &crtc_id, &crtc_idx, &plane_id)) DIE("kms_find(%s) failed", o.conn);
    printf("conn=%s crtc=%u idx=%d plane=%u\n", o.conn, crtc_id, crtc_idx, plane_id);

    FILE *fout = o.out ? fopen(o.out, "wb") : NULL; if (o.out && !fout) DIE("open %s", o.out);
    FILE *fcsv = o.csv ? fopen(o.csv, "w") : NULL; if (o.csv && !fcsv) DIE("open %s", o.csv);
    if (fcsv) fprintf(fcsv, "idx,fb_id,new_fb,qp,bytes,t_import,t_vpp,t_enc,t_total\n");

    int nf = o.frames > 0 ? o.frames : 1;
    double *st_imp = calloc((size_t)nf, sizeof(double)), *st_vpp = calloc((size_t)nf, sizeof(double)),
           *st_enc = calloc((size_t)nf, sizeof(double)), *st_tot = calloc((size_t)nf, sizeof(double)), *st_bytes = calloc((size_t)nf, sizeof(double));
    int nimp_samples = 0, nst = 0; double idr_bytes = 0;

    enc_cfg_t cfg = {0}; int inited = 0;
    VAConfigID enc_cfg = 0, vpp_cfg = 0; VAContextID enc_ctx = 0, vpp_ctx = 0;
    VASurfaceID nv12[3], recon[2]; VABufferID coded = 0; int ctus = 0;
    VASurfaceID ref_surf = VA_INVALID_SURFACE; int ref_poc = 0;

    for (int idx = 0; idx < nf; idx++) {
        uint64_t tv; if (kms_wait_vblank(drm, crtc_idx, &tv) < 0) DIE("kms_wait_vblank failed");
        uint32_t fb_id = 0; struct kms_src src; memset(&src, 0, sizeof src);
        if (kms_plane_fb(drm, plane_id, &fb_id, &src) < 0) DIE("kms_plane_fb failed");
        if (!fb_id) DIE("plane %u has no FB", plane_id);
        uint64_t t0 = now_us();
        int W = (int)src.src_w, H = (int)src.src_h;
        if (!inited) {
            printf("first frame: fb=%u src=%d,%d %dx%d crtc=%d,%d %ux%u\n", fb_id, src.src_x, src.src_y, W, H, src.crtc_x, src.crtc_y, src.crtc_w, src.crtc_h);
            if (o.chk_w && (o.chk_w != W || o.chk_h != H)) DIE("mode-check: expected %dx%d, plane src is %dx%d", o.chk_w, o.chk_h, W, H);
        } else if (W != cfg.W || H != cfg.H) DIE("frame %d: src size changed %dx%d -> %dx%d", idx, cfg.W, cfg.H, W, H);

        /* import (first such call fails cleanly without CAP_SYS_ADMIN) */
        VASurfaceID in_surf = VA_INVALID_SURFACE; int new_fb = 0;
        for (int k = 0; k < g_nimp; k++) if (g_imp[k].fb_id == fb_id) in_surf = g_imp[k].surf;
        uint64_t t_imp = 0;
        if (in_surf == VA_INVALID_SURFACE) { uint64_t a = now_us(); in_surf = import_fb(va, drm, fb_id); t_imp = now_us() - a; new_fb = 1; }

        if (!inited) {
            cfg.W = W; cfg.H = H; cfg.aw = (W + 7) & ~7; cfg.ah = (H + 7) & ~7;
            cfg.ctb_log2 = 6; cfg.tb_max_log2 = 5; cfg.depth_inter = 2; cfg.depth_intra = 2;
            if (g_have_blk) {
                cfg.depth_inter = (int)g_blk.bits.max_max_transform_hierarchy_depth_inter; cfg.depth_intra = (int)g_blk.bits.max_max_transform_hierarchy_depth_intra;
                if (g_blk.bits.log2_max_coding_tree_block_size_minus3) cfg.ctb_log2 = (int)g_blk.bits.log2_max_coding_tree_block_size_minus3 + 3;
                if (g_blk.bits.log2_max_luma_transform_block_size_minus2) cfg.tb_max_log2 = (int)g_blk.bits.log2_max_luma_transform_block_size_minus2 + 2;
                if (cfg.tb_max_log2 > cfg.ctb_log2) cfg.tb_max_log2 = cfg.ctb_log2;
            }
            cfg.amp = g_have_feat && g_feat.bits.amp == VA_FEATURE_REQUIRED;
            cfg.sao = g_have_feat && g_feat.bits.sao == VA_FEATURE_REQUIRED;
            cfg.strong_intra = !g_have_feat || g_feat.bits.strong_intra_smoothing != VA_FEATURE_NOT_SUPPORTED;
            cfg.cu_qp_delta = o.vbr || (g_have_feat && g_feat.bits.cu_qp_delta == VA_FEATURE_REQUIRED);
            cfg.log2_max_poc_lsb = 8; cfg.level_idc = 153;
            ctus = ((cfg.aw + (1 << cfg.ctb_log2) - 1) >> cfg.ctb_log2) * ((cfg.ah + (1 << cfg.ctb_log2) - 1) >> cfg.ctb_log2);
            printf("encoder: display %dx%d coded %dx%d ctb=%d tb_max=%d ctus=%d amp=%d sao=%d strong_intra=%d cu_qp_delta=%d level=%d rc=%s qp_mode=%s packed=%d\n",
                   cfg.W, cfg.H, cfg.aw, cfg.ah, 1 << cfg.ctb_log2, 1 << cfg.tb_max_log2, ctus, cfg.amp, cfg.sao, cfg.strong_intra, cfg.cu_qp_delta,
                   cfg.level_idc, o.vbr ? "vbr" : "cqp", o.qp_delta_mode ? "delta" : "init", use_packed);

            VAConfigAttrib ea[3]; int nea = 0;
            ea[nea].type = VAConfigAttribRTFormat; ea[nea++].value = VA_RT_FORMAT_YUV420;
            ea[nea].type = VAConfigAttribRateControl; ea[nea++].value = o.vbr ? VA_RC_VBR : VA_RC_CQP;
            if (use_packed) { ea[nea].type = VAConfigAttribEncPackedHeaders; ea[nea++].value = VA_ENC_PACKED_HEADER_SEQUENCE | (packed_pic ? VA_ENC_PACKED_HEADER_PICTURE : 0); }
            VACHK(vaCreateConfig(va, VAProfileHEVCMain, VAEntrypointEncSlice, ea, nea, &enc_cfg));
            VACHK(vaCreateConfig(va, VAProfileNone, VAEntrypointVideoProc, NULL, 0, &vpp_cfg));
            VACHK(vaCreateSurfaces(va, VA_RT_FORMAT_YUV420, (unsigned)cfg.aw, (unsigned)cfg.ah, nv12, 3, NULL, 0));
            VACHK(vaCreateSurfaces(va, VA_RT_FORMAT_YUV420, (unsigned)cfg.aw, (unsigned)cfg.ah, recon, 2, NULL, 0));
            VASurfaceID rts[5] = {nv12[0], nv12[1], nv12[2], recon[0], recon[1]};
            VACHK(vaCreateContext(va, enc_cfg, cfg.aw, cfg.ah, VA_PROGRESSIVE, rts, 5, &enc_ctx));
            VACHK(vaCreateContext(va, vpp_cfg, cfg.aw, cfg.ah, VA_PROGRESSIVE, nv12, 3, &vpp_ctx));
            VACHK(vaCreateBuffer(va, enc_ctx, VAEncCodedBufferType, (unsigned)(cfg.aw * cfg.ah * 2), 1, NULL, &coded));
            inited = 1;
        }

        int qp = o.nqpat ? o.qpat[idx % o.nqpat] : o.qp;
        int idr = idx == 0;
        VASurfaceID out = nv12[idx % 3], cur = recon[idx % 2];

        /* VPP */
        uint64_t a = now_us();
        VARectangle sr = {(int16_t)src.src_x, (int16_t)src.src_y, (uint16_t)W, (uint16_t)H}, orr = {0, 0, (uint16_t)W, (uint16_t)H};
        VAProcPipelineParameterBuffer pp; memset(&pp, 0, sizeof pp);
        pp.surface = in_surf; pp.surface_region = &sr; pp.surface_color_standard = VAProcColorStandardBT709;
        pp.output_region = &orr; pp.output_background_color = 0xff000000; pp.output_color_standard = VAProcColorStandardBT709;
        pp.input_color_properties.color_range = VA_SOURCE_RANGE_FULL; pp.output_color_properties.color_range = VA_SOURCE_RANGE_REDUCED;
        VABufferID ppb = plain_buf(va, vpp_ctx, VAProcPipelineParameterBufferType, sizeof pp, &pp);
        VACHK(vaBeginPicture(va, vpp_ctx, out)); VACHK(vaRenderPicture(va, vpp_ctx, &ppb, 1)); VACHK(vaEndPicture(va, vpp_ctx));
        VACHK(vaSyncSurface(va, out)); vaDestroyBuffer(va, ppb);
        uint64_t t_vpp = now_us() - a;

        /* encode */
        a = now_us();
        VABufferID bufs[16]; int nb = 0; VABufferID pk[4]; int npk = 0;
        int init_qp = o.qp_delta_mode ? 26 : qp, sdelta = o.qp_delta_mode ? qp - 26 : 0;
        if (idr) {
            VAEncSequenceParameterBufferHEVC sp; memset(&sp, 0, sizeof sp);
            sp.general_profile_idc = 1; sp.general_level_idc = (uint8_t)cfg.level_idc; sp.general_tier_flag = 0;
            sp.intra_period = o.gop; sp.intra_idr_period = o.gop; sp.ip_period = 1;
            sp.bits_per_second = o.vbr ? o.bitrate : 0;
            sp.pic_width_in_luma_samples = (uint16_t)cfg.aw; sp.pic_height_in_luma_samples = (uint16_t)cfg.ah;
            sp.seq_fields.bits.chroma_format_idc = 1;
            sp.seq_fields.bits.strong_intra_smoothing_enabled_flag = (uint32_t)cfg.strong_intra;
            sp.seq_fields.bits.amp_enabled_flag = (uint32_t)cfg.amp;
            sp.seq_fields.bits.sample_adaptive_offset_enabled_flag = (uint32_t)cfg.sao;
            sp.seq_fields.bits.low_delay_seq = 1;
            sp.log2_min_luma_coding_block_size_minus3 = 0;
            sp.log2_diff_max_min_luma_coding_block_size = (uint8_t)(cfg.ctb_log2 - 3);
            sp.log2_min_transform_block_size_minus2 = 0;
            sp.log2_diff_max_min_transform_block_size = (uint8_t)(cfg.tb_max_log2 - 2);
            sp.max_transform_hierarchy_depth_inter = (uint8_t)cfg.depth_inter; sp.max_transform_hierarchy_depth_intra = (uint8_t)cfg.depth_intra;
            sp.vui_parameters_present_flag = 1;
            bufs[nb++] = plain_buf(va, enc_ctx, VAEncSequenceParameterBufferType, sizeof sp, &sp);
            if (use_packed) {
                static uint8_t hb[2048]; size_t l = build_vps(hb, 0, &cfg); l = build_sps(hb, l, &cfg);
                cfg.init_qp_pps = init_qp;
                if (!packed_pic) l = build_pps(hb, l, &cfg);
                VAEncPackedHeaderParameterBuffer ph; memset(&ph, 0, sizeof ph);
                ph.type = VAEncPackedHeaderSequence; ph.bit_length = (uint32_t)(l * 8); ph.has_emulation_bytes = 1;
                pk[npk++] = plain_buf(va, enc_ctx, VAEncPackedHeaderParameterBufferType, sizeof ph, &ph);
                pk[npk++] = plain_buf(va, enc_ctx, VAEncPackedHeaderDataBufferType, l, hb);
                if (packed_pic) {
                    static uint8_t pb[256]; size_t pl = build_pps(pb, 0, &cfg);
                    ph.type = VAEncPackedHeaderPicture; ph.bit_length = (uint32_t)(pl * 8);
                    pk[npk++] = plain_buf(va, enc_ctx, VAEncPackedHeaderParameterBufferType, sizeof ph, &ph);
                    pk[npk++] = plain_buf(va, enc_ctx, VAEncPackedHeaderDataBufferType, pl, pb);
                }
            }
        }
        if (o.vbr) {
            VAEncMiscParameterRateControl rc; memset(&rc, 0, sizeof rc);
            rc.bits_per_second = o.bitrate; rc.target_percentage = 100; rc.window_size = 1000; rc.initial_qp = (uint32_t)qp; rc.min_qp = 0;
            bufs[nb++] = misc_buf(va, enc_ctx, VAEncMiscParameterTypeRateControl, &rc, sizeof rc);
            if (o.maxframe && g_maxframe_ok) {
                VAEncMiscParameterBufferMaxFrameSize mf; memset(&mf, 0, sizeof mf); mf.max_frame_size = o.maxframe * 8; /* bits */
                bufs[nb++] = misc_buf(va, enc_ctx, VAEncMiscParameterTypeMaxFrameSize, &mf, sizeof mf);
            }
        }
        if (o.quality) {
            VAEncMiscParameterBufferQualityLevel ql; memset(&ql, 0, sizeof ql); ql.quality_level = (uint32_t)o.quality;
            bufs[nb++] = misc_buf(va, enc_ctx, VAEncMiscParameterTypeQualityLevel, &ql, sizeof ql);
        }
        VAEncPictureParameterBufferHEVC pic; memset(&pic, 0, sizeof pic);
        pic.decoded_curr_pic.picture_id = cur; pic.decoded_curr_pic.pic_order_cnt = idr ? 0 : idx; pic.decoded_curr_pic.flags = 0;
        for (int k = 0; k < 15; k++) { pic.reference_frames[k].picture_id = VA_INVALID_SURFACE; pic.reference_frames[k].flags = VA_PICTURE_HEVC_INVALID; }
        if (!idr) { pic.reference_frames[0].picture_id = ref_surf; pic.reference_frames[0].pic_order_cnt = ref_poc; pic.reference_frames[0].flags = VA_PICTURE_HEVC_RPS_ST_CURR_BEFORE; }
        pic.coded_buf = coded; pic.collocated_ref_pic_index = 0xff; pic.pic_init_qp = (uint8_t)init_qp;
        pic.nal_unit_type = idr ? 19 : 1; /* IDR_W_RADL / TRAIL_R */
        pic.pic_fields.bits.idr_pic_flag = (uint32_t)idr; pic.pic_fields.bits.coding_type = idr ? 1 : 2; pic.pic_fields.bits.reference_pic_flag = 1;
        pic.pic_fields.bits.cu_qp_delta_enabled_flag = (uint32_t)cfg.cu_qp_delta;
        pic.pic_fields.bits.pps_loop_filter_across_slices_enabled_flag = 1;
        bufs[nb++] = plain_buf(va, enc_ctx, VAEncPictureParameterBufferType, sizeof pic, &pic);
        for (int k = 0; k < npk; k++) bufs[nb++] = pk[k];  /* packed VPS/SPS(/PPS) after picture params, like FFmpeg */
        VAEncSliceParameterBufferHEVC sl; memset(&sl, 0, sizeof sl);
        sl.slice_segment_address = 0; sl.num_ctu_in_slice = (uint32_t)ctus; sl.slice_type = idr ? 2 : 1;
        for (int k = 0; k < 15; k++) { sl.ref_pic_list0[k].picture_id = VA_INVALID_SURFACE; sl.ref_pic_list0[k].flags = VA_PICTURE_HEVC_INVALID;
                                       sl.ref_pic_list1[k].picture_id = VA_INVALID_SURFACE; sl.ref_pic_list1[k].flags = VA_PICTURE_HEVC_INVALID; }
        if (!idr) sl.ref_pic_list0[0] = pic.reference_frames[0];
        sl.max_num_merge_cand = 5; sl.slice_qp_delta = (int8_t)sdelta;
        sl.slice_fields.bits.last_slice_of_pic_flag = 1; sl.slice_fields.bits.slice_loop_filter_across_slices_enabled_flag = 1;
        sl.slice_fields.bits.collocated_from_l0_flag = 1;
        sl.slice_fields.bits.slice_sao_luma_flag = (uint32_t)cfg.sao; sl.slice_fields.bits.slice_sao_chroma_flag = (uint32_t)cfg.sao;
        bufs[nb++] = plain_buf(va, enc_ctx, VAEncSliceParameterBufferType, sizeof sl, &sl);

        VACHK(vaBeginPicture(va, enc_ctx, out)); VACHK(vaRenderPicture(va, enc_ctx, bufs, nb)); VACHK(vaEndPicture(va, enc_ctx));
        VACodedBufferSegment *seg; VACHK(vaMapBuffer(va, coded, (void **)&seg));
        uint64_t bytes = 0;
        for (; seg; seg = seg->next) { bytes += seg->size; if (fout) fwrite(seg->buf, 1, seg->size, fout); }
        VACHK(vaUnmapBuffer(va, coded));
        uint64_t t_enc = now_us() - a;
        for (int k = 0; k < nb; k++) vaDestroyBuffer(va, bufs[k]);
        ref_surf = cur; ref_poc = idr ? 0 : idx;
        uint64_t t_tot = now_us() - t0;

        if (fcsv) fprintf(fcsv, "%d,%u,%d,%d,%llu,%llu,%llu,%llu,%llu\n", idx, fb_id, new_fb, qp, (unsigned long long)bytes, (unsigned long long)t_imp,
                          (unsigned long long)t_vpp, (unsigned long long)t_enc, (unsigned long long)t_tot);
        printf("frame %d fb=%u new=%d qp=%d (init=%d delta=%d) bytes=%llu imp=%llu vpp=%llu enc=%llu tot=%llu us\n", idx, fb_id, new_fb, qp, init_qp, sdelta,
               (unsigned long long)bytes, (unsigned long long)t_imp, (unsigned long long)t_vpp, (unsigned long long)t_enc, (unsigned long long)t_tot);
        if (idr) idr_bytes = (double)bytes;
        else { st_vpp[nst] = (double)t_vpp; st_enc[nst] = (double)t_enc; st_tot[nst] = (double)t_tot; st_bytes[nst] = (double)bytes; nst++;
               if (new_fb) st_imp[nimp_samples++] = (double)t_imp; }
    }
    if (fout) fclose(fout);
    if (fcsv) fclose(fcsv);
    printf("== summary (%d frames, first excluded) ==\n", nst);
    print_stat("t_import", st_imp, nimp_samples); print_stat("t_vpp", st_vpp, nst); print_stat("t_encode", st_enc, nst); print_stat("t_total", st_tot, nst);
    if (nst) { double mn = 1e18, mx = 0, sum = 0; for (int i = 0; i < nst; i++) { if (st_bytes[i] < mn) mn = st_bytes[i]; if (st_bytes[i] > mx) mx = st_bytes[i]; sum += st_bytes[i]; }
        printf("  P-frame bytes min=%.0f mean=%.0f max=%.0f\n", mn, sum / nst, mx); }
    printf("  IDR bytes=%.0f\n", idr_bytes);
    return 0;
}
