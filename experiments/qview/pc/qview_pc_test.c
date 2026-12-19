/* PC reference/benchmark for the NX300 QView CPU 3D LUT core.
 * Build (any C99 compiler; zig 0.13 also works):
 *   gcc -O2 -std=c99 pc/qview_pc_test.c -o pc/qview_pc_test
 *   arm-linux-gnueabi-gcc -O2 -std=c99 -static pc/qview_pc_test.c -o pc/qview_pc_test.arm
 * Run:
 *   pc/qview_pc_test testdata/table.d4lut [strength] [out_prefix]
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <sys/mman.h>
#define QV_LEGACY_REFERENCE 1
#include "../qview_lut_core.h"

static uint64_t mono_ms(void) {
    return (uint64_t)clock() * 1000ULL / (uint64_t)CLOCKS_PER_SEC;
}

static qv_u32 fake_clock_value;
static qv_u32 fake_clock(void) { fake_clock_value += 7; return fake_clock_value; }

static void make_identity(qv_u16 *raw) {
    for (qv_u32 i = 0; i < QV_TABLE_WORDS; ++i) raw[i] = 0;
    for (qv_u32 c = 0; c < 3; ++c)
        for (qv_u32 i = 0; i < QV_TABLE_NODES; ++i) {
            qv_u32 coord = c == 0 ? i / 81U : (c == 1 ? (i / 9U) % 9U : i % 9U);
            raw[c * QV_TABLE_CHANNEL_WORDS + i] = (qv_u16)(coord * 1023U / 8U);
        }
}

/* Synthetic NV12: color bars on top, grey ramp in the middle, gradient below. */
static void make_frame(qv_u8 *nv12, unsigned w, unsigned h) {
    qv_u8 *y = nv12, *uv = nv12 + w * h;
    memset(nv12, 0, (size_t)w * h * 3 / 2);
    for (unsigned r = 0; r < h; ++r) {
        for (unsigned x = 0; x < w; ++x) {
            if (r < h / 3) {
                unsigned bar = x * 6 / w;
                static const unsigned char yv[6] = {180, 150, 100, 200, 120, 80};
                static const unsigned char ub[6] = {128, 100, 170, 90, 60, 200};
                static const unsigned char vb[6] = {128, 190, 90, 160, 220, 70};
                y[r * w + x] = yv[bar];
                uv[(r / 2) * w + (x & ~1U)] = ub[bar];
                uv[(r / 2) * w + (x & ~1U) + 1] = vb[bar];
            } else if (r < 2 * h / 3) {
                y[r * w + x] = (qv_u8)(x * 255 / (w - 1));
                uv[(r / 2) * w + (x & ~1U)] = 128;
                uv[(r / 2) * w + (x & ~1U) + 1] = 128;
            } else {
                unsigned hd = h / 3 ? h / 3 : 1U;
                y[r * w + x] = (qv_u8)(40 + (r - 2 * h / 3) * 180 / hd);
                uv[(r / 2) * w + (x & ~1U)] = (qv_u8)(80 + x * 100 / w);
                uv[(r / 2) * w + (x & ~1U) + 1] = (qv_u8)(180 - x * 100 / w);
            }
        }
    }
}

/* P1 crop-window layout: buffer is gw x (gh+4), UV plane starts at gw*(gh+4);
 * 16:9 (oy=42) and 1:1 (ox=120) are windows inside it. Only visible pixels
 * may change; margins and padding must stay byte-identical. */
static int crop_layout_test(const struct qv_table *lut, unsigned gw, unsigned gh,
                            unsigned w, unsigned h, unsigned ox, unsigned oy, const char *name) {
    unsigned y_off = oy * gw + ox;
    unsigned uv_plane = gw * (gh + 4U);
    unsigned uv_off = uv_plane + (oy >> 1) * gw + ox;
    size_t total = (size_t)gw * (gh + 4U) * 3U / 2U + 4096U;
    qv_u8 *buf = (qv_u8 *)malloc(total);
    qv_u8 *before = (qv_u8 *)malloc(total);
    qv_u8 *ref = (qv_u8 *)malloc(total);
    qv_u8 *mask = (qv_u8 *)calloc(total, 1);
    static qv_u8 compact[1024 * 1024];
    if (!buf || !before || !ref || !mask) {
        free(buf); free(before); free(ref); free(mask);
        printf("  crop %-10s alloc failed\n", name);
        return 0;
    }
    memset(buf, 0x5A, total);
    make_frame(compact, w, h);
    size_t cbytes = (size_t)w * h * 3U / 2U;
    for (unsigned r = 0; r < h; ++r)
        memcpy(buf + y_off + (size_t)r * gw, compact + (size_t)r * w, w);
    for (unsigned r = 0; r < h / 2; ++r)
        memcpy(buf + uv_off + (size_t)r * gw, compact + (size_t)w * h + (size_t)r * w, w);
    for (unsigned r = 0; r < h; ++r)
        memset(mask + y_off + (size_t)r * gw, 1, w);
    for (unsigned r = 0; r < h / 2; ++r)
        memset(mask + uv_off + (size_t)r * gw, 1, w);
    memcpy(before, buf, total);
    int why = 0;
    int rc = qv_process_image_inplace(lut, buf, w, h, gw, y_off, uv_off, gw, 0, 0, 0, NULL, &why);
    int margins_ok = 1, equal = 1;
    for (size_t i = 0; i < total; ++i)
        if (!mask[i] && buf[i] != before[i]) { margins_ok = 0; break; }
    memcpy(ref, compact, cbytes);
    int why2 = 0;
    int rc2 = qv_process_image_inplace(lut, ref, w, h, w, 0, w * h, w, 0, 0, 0, NULL, &why2);
    if (rc != QV_OK || rc2 != QV_OK) equal = 0;
    for (unsigned r = 0; r < h && equal; ++r)
        if (memcmp(buf + y_off + (size_t)r * gw, ref + (size_t)r * w, w) != 0) equal = 0;
    for (unsigned r = 0; r < h / 2 && equal; ++r)
        if (memcmp(buf + uv_off + (size_t)r * gw, ref + (size_t)w * h + (size_t)r * w, w) != 0) equal = 0;
    printf("  crop %-10s gw=%u gh=%u w=%u h=%u ox=%u oy=%u uvoff=%u rc=%d why=%d margins_ok=%d equal=%d\n",
           name, gw, gh, w, h, ox, oy, uv_off, rc, why, margins_ok, equal);
    free(buf); free(before); free(ref); free(mask);
    return rc == QV_OK && equal && margins_ok;
}

/* Guard-page boundary test: right after the last visible UV byte and before
 * the backing mapping there are PROT_NONE pages, so any write outside the
 * visible window faults. Also checks margins and optional NV21 order, plus a
 * timeout-injected run to ensure the soft brake never writes out of bounds. */
static int guard_layout_test(const struct qv_table *lut, unsigned gw, unsigned gh,
                             unsigned w, unsigned h, unsigned ox, unsigned oy,
                             unsigned uv_order, const char *name) {
    unsigned y_off = oy * gw + ox;
    unsigned uv_plane = gw * (gh + 4U);
    unsigned uv_off = uv_plane + (oy >> 1) * gw + ox;
    size_t span = (size_t)uv_off + (size_t)(h / 2 - 1U) * gw + w;
    size_t data_bytes = (span + 4095U) & ~(size_t)4095U;
    size_t total_map = 4096U + data_bytes + 4096U;
    qv_u8 *map = (qv_u8 *)mmap(NULL, total_map, PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (map == MAP_FAILED) { printf("  guard %-10s mmap failed\n", name); return 0; }
    if (mprotect(map, 4096U, PROT_NONE) != 0 ||
        mprotect(map + 4096U + data_bytes, 4096U, PROT_NONE) != 0) {
        munmap(map, total_map); printf("  guard %-10s mprotect failed\n", name); return 0;
    }
    qv_u8 *data_start = map + 4096U;
    qv_u8 *base = data_start + data_bytes - span; /* base+span == guard page */
    memset(base, 0x5A, span);
    static qv_u8 compact[1024 * 1024];
    qv_u8 *before = (qv_u8 *)malloc(span), *mask = (qv_u8 *)calloc(span, 1);
    if (!before || !mask) { free(before); free(mask); munmap(map, total_map);
                            printf("  guard %-10s alloc failed\n", name); return 0; }
    make_frame(compact, w, h);
    for (unsigned r = 0; r < h; ++r) {
        memcpy(base + y_off + (size_t)r * gw, compact + (size_t)r * w, w);
        memset(mask + y_off + (size_t)r * gw, 1, w);
    }
    for (unsigned r = 0; r < h / 2; ++r) {
        qv_u8 *dst = base + uv_off + (size_t)r * gw;
        const qv_u8 *src = compact + (size_t)w * h + (size_t)r * w;
        for (unsigned x = 0; x < w; x += 2) {
            if (uv_order) { dst[x] = src[x + 1]; dst[x + 1] = src[x]; }
            else { dst[x] = src[x]; dst[x + 1] = src[x + 1]; }
        }
        memset(mask + uv_off + (size_t)r * gw, 1, w);
    }
    memcpy(before, base, span);
    int margins_ok = 1, equal = 1;
    int why = 0;
    int rc = qv_process_image_inplace(lut, base, w, h, gw, y_off, uv_off, gw,
                                      uv_order, 0, 0, NULL, &why);
    for (size_t i = 0; i < span; ++i)
        if (!mask[i] && base[i] != before[i]) { margins_ok = 0; break; }
    static qv_u8 cref[1024 * 1024];
    make_frame(cref, w, h);
    if (uv_order) {
        for (unsigned r = 0; r < h / 2; ++r)
            for (unsigned x = 0; x < w; x += 2) {
                qv_u8 *q = cref + (size_t)w * h + (size_t)r * w + x;
                qv_u8 tmp = q[0]; q[0] = q[1]; q[1] = tmp;
            }
    }
    int why2 = 0;
    int rc2 = qv_process_image_inplace(lut, cref, w, h, w, 0, w * h, w,
                                       uv_order, 0, 0, NULL, &why2);
    if (rc != QV_OK || rc2 != QV_OK) equal = 0;
    for (unsigned r = 0; r < h && equal; ++r)
        if (memcmp(base + y_off + (size_t)r * gw, cref + (size_t)r * w, w) != 0) equal = 0;
    for (unsigned r = 0; r < h / 2 && equal; ++r) {
        const qv_u8 *a = base + uv_off + (size_t)r * gw;
        const qv_u8 *b = cref + (size_t)w * h + (size_t)r * w;
        for (unsigned x = 0; x < w && equal; ++x)
            if (a[x] != b[x]) equal = 0;
    }
    /* Timeout run from the original visible data: margins must stay untouched
     * and the guard pages must not fault. */
    memcpy(base, before, span);
    fake_clock_value = 0;
    int why3 = 0;
    int rc3 = qv_process_image_inplace(lut, base, w, h, gw, y_off, uv_off, gw,
                                       uv_order, 0, 10, fake_clock, &why3);
    int timeout_margins_ok = 1;
    for (size_t i = 0; i < span; ++i)
        if (!mask[i] && base[i] != before[i]) { timeout_margins_ok = 0; break; }
    printf("  guard %-10s gw=%u gh=%u w=%u h=%u ox=%u oy=%u uvo=%u rc=%d why=%d margins_ok=%d equal=%d timeout_rc=%d timeout_margins_ok=%d\n",
           name, gw, gh, w, h, ox, oy, uv_order, rc, why, margins_ok, equal,
           rc3, timeout_margins_ok);
    int ok = rc == QV_OK && equal && margins_ok && timeout_margins_ok;
    free(before); free(mask);
    munmap(map, total_map);
    return ok;
}

/* Extreme table tests: all-zero and all-1023 nodes with extreme frame values.
 * Ensures axis index 0/8, fraction 0/256, output 0/255 clip and cell bounds. */
static int edge_table_test(void) {
    static qv_u16 raw[QV_TABLE_WORDS];
    static struct qv_table t;
    int all_ok = 1;
    for (int mode = 0; mode < 2; ++mode) {
        memset(raw, 0, sizeof raw);
        for (unsigned c = 0; c < 3; ++c)
            for (unsigned i = 0; i < QV_TABLE_NODES; ++i)
                raw[c * QV_TABLE_CHANNEL_WORDS + i] = (qv_u16)(mode ? 1023U : 0U);
        qv_blend_table(raw, 100U, &t);
        unsigned w = 8, h = 8;
        static qv_u8 a[8 * 8 * 3 / 2], b[8 * 8 * 3 / 2];
        for (unsigned r = 0; r < h; ++r)
            for (unsigned x = 0; x < w; ++x) {
                a[r * w + x] = (qv_u8)(((x + r) & 1) ? 255 : 0);
                if ((x & 1) == 0) {
                    a[w * h + (r / 2) * w + x] = (qv_u8)((x & 2) ? 255 : 0);
                    a[w * h + (r / 2) * w + x + 1] = (qv_u8)((r & 2) ? 255 : 0);
                }
            }
        memcpy(b, a, sizeof a);
        int why = 0;
        int rc = qv_process_image_inplace(&t, a, w, h, w, 0, w * h, w, 0, 0, 0, NULL, &why);
        if (rc != QV_OK || memcmp(a, b, sizeof a) == 0) all_ok = 0;
        qv_u8 expect_y = mode ? 255 : 0;
        for (unsigned i = 0; i < w * h; ++i) if (a[i] != expect_y) all_ok = 0;
        for (unsigned i = w * h; i < sizeof a; ++i) if (a[i] != 128) all_ok = 0;
    }
    printf("edge_table_ok=%d\n", all_ok);
    return all_ok;
}

/* Legacy 10-bit trilinear reference (pre-P2 scalar algorithm). */
static void legacy_blend(const qv_u16 *raw, qv_u32 strength, qv_u16 out[3][QV_TABLE_NODES]) {
    for (qv_u32 c = 0; c < 3; ++c) {
        for (qv_u32 i = 0; i < QV_TABLE_NODES; ++i) {
            qv_u32 coord = c == 0 ? i / 81U : (c == 1 ? (i / 9U) % 9U : i % 9U);
            qv_u32 base = coord * 1023U / 8U;
            qv_u32 value = raw[c * QV_TABLE_CHANNEL_WORDS + i];
            qv_u32 mixed = (base * (100U - strength) + value * strength + 50U) / 100U;
            out[c][i] = (qv_u16)(mixed > 1023U ? 1023U : mixed);
        }
    }
}
static void legacy_pixel(const qv_u16 out[3][QV_TABLE_NODES], qv_u32 y, qv_u32 u, qv_u32 v,
                         qv_u8 *yo, qv_u32 *uo, qv_u32 *vo) {
    int r, g, b, nr, ng, nb;
    qv_u32 ny, nu, nv;
    qv_yuv2rgb(y, u, v, &r, &g, &b);
    qv_lut_sample_legacy(out, r, g, b, &nr, &ng, &nb);
    qv_rgb2yuv(nr, ng, nb, &ny, &nu, &nv);
    *yo = (qv_u8)ny; *uo = nu; *vo = nv;
}
static void compare_legacy(const qv_u16 *raw, qv_u32 strength, const qv_u8 *new_nv12,
                           unsigned w, unsigned h) {
    static qv_u16 nodes[3][QV_TABLE_NODES];
    static qv_u8 ref[1024 * 1024];
    legacy_blend(raw, strength, nodes);
    const qv_u8 *y = new_nv12, *uv = new_nv12 + (size_t)w * h;
    qv_u8 *ry = ref, *ruv = ref + (size_t)w * h;
    for (unsigned r = 0; r < h; r += 2) {
        for (unsigned x = 0; x < w; x += 2) {
            qv_u32 u = uv[(size_t)(r / 2) * w + x];
            qv_u32 v = uv[(size_t)(r / 2) * w + x + 1];
            qv_u32 u00, v00, u01, v01, u10, v10, u11, v11;
            legacy_pixel(nodes, y[(size_t)r * w + x], u, v, &ry[(size_t)r * w + x], &u00, &v00);
            legacy_pixel(nodes, y[(size_t)r * w + x + 1], u, v, &ry[(size_t)r * w + x + 1], &u01, &v01);
            legacy_pixel(nodes, y[(size_t)(r + 1) * w + x], u, v, &ry[(size_t)(r + 1) * w + x], &u10, &v10);
            legacy_pixel(nodes, y[(size_t)(r + 1) * w + x + 1], u, v, &ry[(size_t)(r + 1) * w + x + 1], &u11, &v11);
            ruv[(size_t)(r / 2) * w + x] = (qv_u8)((u00 + u01 + u10 + u11 + 2U) >> 2);
            ruv[(size_t)(r / 2) * w + x + 1] = (qv_u8)((v00 + v01 + v10 + v11 + 2U) >> 2);
        }
    }
    size_t n = (size_t)w * h * 3U / 2U;
    long long sum = 0; int max_diff = 0, changed = 0;
    for (size_t i = 0; i < n; ++i) {
        int d = (int)new_nv12[i] - (int)ref[i];
        if (d < 0) d = -d;
        sum += d;
        if (d > max_diff) max_diff = d;
        if (d) ++changed;
    }
    printf("  legacy_compare %ux%u bytes=%zu changed=%d max_diff=%d mean_diff=%.4f\n",
           w, h, n, changed, max_diff, (double)sum / (double)n);
}

static void rgb_preview(const qv_u8 *nv12, unsigned w, unsigned h, qv_u8 *rgb) {
    const qv_u8 *y = nv12, *uv = nv12 + w * h;
    for (unsigned r = 0; r < h; ++r)
        for (unsigned x = 0; x < w; ++x) {
            int rr, gg, bb;
            unsigned ui = (r / 2) * w + (x & ~1U);
            qv_yuv2rgb(y[r * w + x], uv[ui], uv[ui + 1], &rr, &gg, &bb);
            rgb[(r * w + x) * 3 + 0] = (qv_u8)rr;
            rgb[(r * w + x) * 3 + 1] = (qv_u8)gg;
            rgb[(r * w + x) * 3 + 2] = (qv_u8)bb;
        }
}

static void write_ppm(const char *path, const qv_u8 *rgb, unsigned w, unsigned h) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%u %u\n255\n", w, h);
    fwrite(rgb, 1, (size_t)w * h * 3, f);
    fclose(f);
}

static void stats(const char *name, const qv_u8 *before, const qv_u8 *after, unsigned w, unsigned h) {
    long long diff_sum = 0; int diff_max = 0, changed = 0;
    size_t n = (size_t)w * h * 3 / 2;
    for (size_t i = 0; i < n; ++i) {
        int d = (int)after[i] - (int)before[i];
        if (d < 0) d = -d;
        diff_sum += d;
        if (d > diff_max) diff_max = d;
        if (d) ++changed;
    }
    const qv_u8 *ub = before + (size_t)w * h, *ua = after + (size_t)w * h;
    double chroma_b = 0, chroma_a = 0;
    for (size_t i = 0; i < (size_t)w * h / 2; ++i) {
        chroma_b += abs((int)ub[i] - 128);
        chroma_a += abs((int)ua[i] - 128);
    }
    chroma_b /= (double)((size_t)w * h / 2);
    chroma_a /= (double)((size_t)w * h / 2);
    printf("  %-26s bytes=%zu changed=%d max_diff=%d mean_diff=%.4f chroma_before=%.3f chroma_after=%.3f\n",
           name, n, changed, diff_max, (double)diff_sum / (double)n, chroma_b, chroma_a);
}

int main(int argc, char **argv) {
    const char *table_path = argc > 1 ? argv[1] : "testdata/table.d4lut";
    qv_u32 strength = argc > 2 ? (qv_u32)atoi(argv[2]) : 100U;
    const char *ppm_prefix = argc > 3 ? argv[3] : NULL;

    FILE *f = fopen(table_path, "rb");
    if (!f) { fprintf(stderr, "cannot open table %s\n", table_path); return 2; }
    qv_u16 raw[QV_TABLE_WORDS];
    size_t got = fread(raw, 1, QV_TABLE_BYTES, f);
    fclose(f);
    printf("table=%s read=%zu valid=%d strength=%u\n", table_path, got,
           got == QV_TABLE_BYTES && qv_table_valid(raw), strength);
    if (got != QV_TABLE_BYTES || !qv_table_valid(raw)) return 2;

    struct qv_table lut;
    qv_blend_table(raw, strength, &lut);

    const unsigned dims[4][2] = {{720, 480}, {800, 450}, {480, 480}, {640, 480}};
    static qv_u8 before[1024 * 1024];
    static qv_u8 after[1024 * 1024];
    static qv_u8 inplace[1024 * 1024];
    static qv_u8 scratch[1024 * 1024];
    static qv_u8 rgb[1024 * 1024 * 3];

    /* 1) identity table / strength 0 round-trip */
    {
        qv_u16 ident[QV_TABLE_WORDS];
        struct qv_table ilut;
        make_identity(ident);
        qv_blend_table(ident, 100, &ilut);
        unsigned w = 720, h = 480;
        make_frame(before, w, h);
        memcpy(after, before, (size_t)w * h * 3 / 2);
        int why = 0;
        int rc = qv_process_image(&ilut, after, w, h, w, 0, w * h, w, 0, 0, scratch, sizeof scratch, 0, NULL, &why);
        printf("identity roundtrip rc=%d why=%d\n", rc, why);
        stats("identity 720x480", before, after, w, h);
        qv_blend_table(raw, 0, &ilut);
        memcpy(after, before, (size_t)w * h * 3 / 2);
        rc = qv_process_image(&ilut, after, w, h, w, 0, w * h, w, 0, 0, scratch, sizeof scratch, 0, NULL, &why);
        printf("strength=0 blend rc=%d why=%d\n", rc, why);
        stats("strength0 720x480", before, after, w, h);
    }

    /* 2) real table per resolution: scratch vs in-place must be byte-identical */
    int all_equal = 1;
    for (int i = 0; i < 4; ++i) {
        unsigned w = dims[i][0], h = dims[i][1];
        make_frame(before, w, h);
        size_t bytes = (size_t)w * h * 3 / 2;
        memcpy(after, before, bytes);
        memcpy(inplace, before, bytes);
        int why = 0;
        int rc = qv_process_image(&lut, after, w, h, w, 0, w * h, w, 0, 0, scratch, sizeof scratch, 0, NULL, &why);
        char name[64];
        snprintf(name, sizeof name, "scratch %ux%u rc=%d", w, h, rc);
        stats(name, before, after, w, h);

        int why2 = 0;
        int rc2 = qv_process_image_inplace(&lut, inplace, w, h, w, 0, w * h, w, 0, 0, 0, NULL, &why2);
        int equal = rc2 == rc && why2 == why && memcmp(after, inplace, bytes) == 0;
        if (!equal) all_equal = 0;
        printf("  inplace %ux%u rc=%d why=%d equal=%d\n", w, h, rc2, why2, equal);
        if (equal)
            stats("  inplace output", before, inplace, w, h);

        /* NV21 equivalence: swap UV of input, use uv_order=1 -> same output */
        static qv_u8 before21[1024 * 1024], inplace21[1024 * 1024];
        memcpy(before21, before, bytes);
        qv_u8 *uvb = before21 + (size_t)w * h;
        for (unsigned y = 0; y < h / 2; ++y)
            for (unsigned x = 0; x < w; x += 2) {
                qv_u8 t = uvb[y * w + x]; uvb[y * w + x] = uvb[y * w + x + 1]; uvb[y * w + x + 1] = t;
            }
        memcpy(inplace21, before21, bytes);
        why2 = 0;
        rc2 = qv_process_image_inplace(&lut, inplace21, w, h, w, 0, w * h, w, 1, 0, 0, NULL, &why2);
        printf("  nv21 equivalent rc=%d diff=%d\n", rc2, memcmp(after, inplace21, bytes));

        /* timeout injection: clock jumps 7 ms per call; max_ms=10 gives up early */
        static qv_u8 timeout_buf[1024 * 1024];
        memcpy(timeout_buf, before, bytes);
        fake_clock_value = 1000;
        why = 0;
        rc = qv_process_image(&lut, timeout_buf, w, h, w, 0, w * h, w, 0, 0, scratch, sizeof scratch, 10, fake_clock, &why);
        int untouched = memcmp(timeout_buf, before, bytes) == 0;
        printf("  scratch timeout rc=%d why=%d untouched=%d\n", rc, why, untouched);

        memcpy(timeout_buf, before, bytes);
        fake_clock_value = 1000;
        why = 0;
        rc = qv_process_image_inplace(&lut, timeout_buf, w, h, w, 0, w * h, w, 0, 0, 10, fake_clock, &why);
        int partial = memcmp(timeout_buf, before, bytes) != 0 && memcmp(timeout_buf, after, bytes) != 0;
        printf("  inplace timeout rc=%d why=%d partial=%d\n", rc, why, partial);

        if (i == 0) compare_legacy(raw, strength, inplace, w, h);

        if (ppm_prefix && i == 0) {
            char p[512];
            rgb_preview(before, w, h, rgb);
            snprintf(p, sizeof p, "%s_before.ppm", ppm_prefix);
            write_ppm(p, rgb, w, h);
            rgb_preview(inplace, w, h, rgb);
            snprintf(p, sizeof p, "%s_after.ppm", ppm_prefix);
            write_ppm(p, rgb, w, h);
        }
    }
    printf("all_inplace_equal=%d\n", all_equal);

    /* 3) strided/offset layout equivalence: y_stride = w+64, uv_offset = stride*h */
    {
        unsigned w = 720, h = 480, stride = w + 64;
        size_t total = (size_t)stride * h * 3 / 2;
        static qv_u8 s_in[1024 * 1024], s_scr[1024 * 1024], s_inp[1024 * 1024];
        memset(s_in, 0xA5, total);
        make_frame(s_in, w, h); /* writes compact Y then compact UV */
        /* rebuild as strided frame */
        qv_u8 *frame = (qv_u8 *)malloc(total);
        if (frame) {
            memset(frame, 0x5A, total);
            for (unsigned r = 0; r < h; ++r) memcpy(frame + r * stride, s_in + r * w, w);
            for (unsigned r = 0; r < h / 2; ++r)
                memcpy(frame + stride * h + r * stride, s_in + w * h + r * w, w);
            memcpy(s_scr, frame, total);
            memcpy(s_inp, frame, total);
            int why = 0;
            int r1 = qv_process_image(&lut, s_scr, w, h, stride, 0, stride * h, stride, 0, 0, scratch, sizeof scratch, 0, NULL, &why);
            int why2 = 0;
            int r2 = qv_process_image_inplace(&lut, s_inp, w, h, stride, 0, stride * h, stride, 0, 0, 0, NULL, &why2);
            printf("strided layout rc=%d/%d equal=%d\n", r1, r2, memcmp(s_scr, s_inp, total) == 0);
            free(frame);
        }
    }

    /* 3b) P1 crop-window layouts: 3:2, 16:9 (oy=42), 1:1 (ox=120) */
    int crop_ok = 1;
    crop_ok &= crop_layout_test(&lut, 720, 480, 720, 480, 0, 0, "3:2");
    crop_ok &= crop_layout_test(&lut, 800, 530, 800, 450, 0, 42, "16:9");
    crop_ok &= crop_layout_test(&lut, 720, 480, 480, 480, 120, 0, "1:1");
    printf("crop_layout_ok=%d\n", crop_ok);

    /* 3c) guard-page boundary tests (writes past visible window fault) */
    int guard_ok = 1;
    guard_ok &= guard_layout_test(&lut, 720, 480, 720, 480, 0, 0, 0, "3:2");
    guard_ok &= guard_layout_test(&lut, 800, 530, 800, 450, 0, 42, 0, "16:9");
    guard_ok &= guard_layout_test(&lut, 800, 530, 800, 450, 0, 42, 1, "16:9-nv21");
    guard_ok &= guard_layout_test(&lut, 720, 480, 480, 480, 120, 0, 0, "1:1");
    guard_ok &= guard_layout_test(&lut, 8, 2, 2, 2, 2, 0, 0, "tiny-2x2");
    guard_ok &= guard_layout_test(&lut, 8, 6, 4, 2, 4, 4, 0, "tiny-row-oy");
    guard_ok &= guard_layout_test(&lut, 8, 6, 4, 2, 4, 4, 1, "tiny-oy-nv21");
    printf("guard_layout_ok=%d\n", guard_ok);
    int edge_ok = edge_table_test();
    crop_ok &= guard_ok && edge_ok;

    /* 4) benchmark */
    for (int i = 0; i < 4; ++i) {
        unsigned w = dims[i][0], h = dims[i][1];
        make_frame(before, w, h);
        size_t bytes = (size_t)w * h * 3 / 2;
        const int iters = 20;
        uint64_t t0 = mono_ms();
        int why = 0;
        for (int k = 0; k < iters; ++k) {
            memcpy(inplace, before, bytes);
            qv_process_image_inplace(&lut, inplace, w, h, w, 0, w * h, w, 0, 0, 0, NULL, &why);
        }
        uint64_t t1 = mono_ms();
        double ms = (double)(t1 - t0) / iters;
        printf("bench inplace %ux%u: %.2f ms/frame on host\n", w, h, ms);
    }
    printf("done\n");
    return (all_equal && crop_ok) ? 0 : 1;
}
