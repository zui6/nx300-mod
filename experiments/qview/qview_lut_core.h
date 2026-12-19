/* NX300 QView CPU 3D LUT core (shared by PC reference test and ARM RAM blob).
 *
 * Freestanding C99, no libc, no floating point, no allocation, no globals.
 * Table format: 3 channel planes x 730 little-endian u16 = 4,380 bytes.
 *   plane c (0=R,1=G,2=B), index = (r*9 + g)*9 + b (blue fastest), values 0..1023,
 *   element 729 of each plane is padding and must be zero.
 * Strength blend matches mod/metol/smartfilter_lut_bridge.c:
 *   identity = coord * 1023 / 8; mixed = (identity*(100-s) + value*s + 50) / 100.
 *
 * P2 performance form: qv_blend_table() expands the blended 9^3 nodes into 512
 * cell records (8^3 cells) per channel: cell[channel][cell][corner] (channel
 * major), each cell holds its 8 u16 corners contiguously (16-byte aligned):
 *   [000,001,010,011,100,101,110,111]
 * This lets the ARM NEON path load all 8 corners of a channel with a single
 * 128-bit VLD1 and perform the 7 trilinear lerps with 8-lane 16-bit Q15
 * multiplies (VQRDMULH.S16).  The portable scalar path uses the same cell
 * data and identical Q15 rounding, so ARM NEON and the host reference are
 * byte-identical.
 *
 * Two processing entry points share the same per-pixel math:
 *   qv_process_image():         copies into a caller scratch buffer and only
 *                               copies back on full success (atomic, needs
 *                               w*h*3/2 bytes of scratch).
 *   qv_process_image_inplace(): transforms the QView buffer directly in place.
 *                               Only the visible w x h window is touched: Y
 *                               starts at base+y_offset and UV at
 *                               base+uv_offset (both include any ox/oy crop),
 *                               rows advance by y_stride/uv_stride, so stride
 *                               padding and crop margins stay untouched.
 *                               Each 2x2 block is read into registers before it
 *                               is written (no scratch buffer needed).
 */
#ifndef QVIEW_LUT_CORE_H
#define QVIEW_LUT_CORE_H

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

typedef unsigned char qv_u8;
typedef unsigned short qv_u16;
typedef unsigned int qv_u32;

#define QV_TABLE_CHANNEL_WORDS 730U
#define QV_TABLE_WORDS 2190U
#define QV_TABLE_NODES 729U
#define QV_TABLE_BYTES 4380U
#define QV_TABLE_MAX_VALUE 1023U
#define QV_CELLS 512U

/* Return codes of qv_process_image()/qv_process_image_inplace(). */
#define QV_OK 1
#define QV_SKIPPED 0
enum qv_skip_reason {
    QV_WHY_NONE = 0,
    QV_WHY_NULL = 1,
    QV_WHY_BOUNDS = 2,
    QV_WHY_SCRATCH = 3,
    QV_WHY_TIMEOUT = 4,
    QV_WHY_UNSUPPORTED = 5
};

typedef qv_u32 (*qv_clock_fn)(void); /* monotonic milliseconds, may be 0 */

/* 512 cells x 3 channels x 8 corners of 10-bit blended values (24,576 B,
 * same size as the v2 table).  Channel-major layout t->cell[ch][cell][corner]
 * keeps each channel plane at a fixed 16-byte-stride address (base + cell*16),
 * which the ARM NEON kernel turns into one add per pixel per channel with no
 * pointer spill.  Keeping 10-bit values avoids per-pixel u8->u16 widening;
 * the 8-bit table variant was measured slower in qemu (93.7 ms vs 90.95 ms)
 * despite halving blob data to 40 KiB. */
struct qv_table {
    qv_u16 cell[3][QV_CELLS][8] __attribute__((aligned(16)));
};

static int qv_clamp255(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }

/* Validates raw 2,190 u16 words: every value <= 1023 and each plane's word
 * 729 must be zero. */
static int qv_table_valid(const qv_u16 *raw) {
    for (qv_u32 i = 0; i < QV_TABLE_WORDS; ++i) {
        if (raw[i] > QV_TABLE_MAX_VALUE) return 0;
        if ((i % QV_TABLE_CHANNEL_WORDS) == (QV_TABLE_CHANNEL_WORDS - 1U) && raw[i] != 0) return 0;
    }
    return 1;
}

static qv_u16 qv_mix_node(const qv_u16 *raw, qv_u32 ch, qv_u32 r, qv_u32 g, qv_u32 b,
                          qv_u32 strength) {
    qv_u32 idx = (r * 9U + g) * 9U + b;
    qv_u32 coord = ch == 0 ? r : (ch == 1 ? g : b);
    qv_u32 base = coord * 1023U / 8U;
    qv_u32 value = raw[ch * QV_TABLE_CHANNEL_WORDS + idx];
    qv_u32 mixed = (base * (100U - strength) + value * strength + 50U) / 100U;
    return (qv_u16)(mixed > 1023U ? 1023U : mixed);
}

/* strength 0..100; builds the 512-cell Q15 interpolation table. */
static void qv_blend_table(const qv_u16 *raw, qv_u32 strength, struct qv_table *dst) {
    for (qv_u32 ch = 0; ch < 3; ++ch) {
        for (qv_u32 r0 = 0; r0 < 8; ++r0) {
            for (qv_u32 g0 = 0; g0 < 8; ++g0) {
                for (qv_u32 b0 = 0; b0 < 8; ++b0) {
                    qv_u32 cell = (r0 * 8U + g0) * 8U + b0;
                    qv_u16 *d = dst->cell[ch][cell];
                    d[0] = qv_mix_node(raw, ch, r0, g0, b0, strength);
                    d[1] = qv_mix_node(raw, ch, r0, g0, b0 + 1U, strength);
                    d[2] = qv_mix_node(raw, ch, r0, g0 + 1U, b0, strength);
                    d[3] = qv_mix_node(raw, ch, r0, g0 + 1U, b0 + 1U, strength);
                    d[4] = qv_mix_node(raw, ch, r0 + 1U, g0, b0, strength);
                    d[5] = qv_mix_node(raw, ch, r0 + 1U, g0, b0 + 1U, strength);
                    d[6] = qv_mix_node(raw, ch, r0 + 1U, g0 + 1U, b0, strength);
                    d[7] = qv_mix_node(raw, ch, r0 + 1U, g0 + 1U, b0 + 1U, strength);
                }
            }
        }
    }
}

/* Full-range BT.601 integer approximation used by the project's NV12 preview
 * decoders (nx300m-mod/mod/metol/nxui_live_frame.h:60-68, Nv12Decoder.kt). */
static void qv_yuv2rgb(qv_u32 y, qv_u32 u, qv_u32 v, int *r, int *g, int *b) {
    int cb = (int)u - 128, cr = (int)v - 128;
    int yy = (int)y;
    *r = qv_clamp255(yy + ((359 * cr) >> 8));
    *g = qv_clamp255(yy - ((88 * cb + 183 * cr) >> 8));
    *b = qv_clamp255(yy + ((454 * cb) >> 8));
}

/* Per-chroma offsets of qv_yuv2rgb; all 4 pixels of a 2x2 block share them. */
static void qv_yuv_offsets(qv_u32 u, qv_u32 v, int *dr, int *dg, int *db) {
    int cb = (int)u - 128, cr = (int)v - 128;
    *dr = (359 * cr) >> 8;
    *dg = -((88 * cb + 183 * cr) >> 8);
    *db = (454 * cb) >> 8;
}

/* Inverse full-range BT.601, fixed point /256 with rounding and clamp. */
static void qv_rgb2yuv(int r, int g, int b, qv_u32 *y, qv_u32 *u, qv_u32 *v) {
    int yy = (77 * r + 150 * g + 29 * b + 128) >> 8;
    int uu = 128 + ((128 * b - 43 * r - 85 * g + 128) >> 8);
    int vv = 128 + ((128 * r - 107 * g - 21 * b + 128) >> 8);
    *y = (qv_u32)qv_clamp255(yy);
    *u = (qv_u32)qv_clamp255(uu);
    *v = (qv_u32)qv_clamp255(vv);
}

#define QV_LERP(a, b, f) ((int)(a) + ((((int)(b) - (int)(a)) * (int)(f)) >> 8))

#ifdef QV_LEGACY_REFERENCE
/* 9^3 trilinear sample of one pre-blended table at 8-bit r,g,b.  Kept as the
 * legacy reference used by pc/qview_pc_test.c accuracy comparisons (not built
 * into the RAM blob). */
static void qv_lut_sample_legacy(const qv_u16 out[3][QV_TABLE_NODES], int r, int g, int b,
                                 int *or_, int *og, int *ob) {
    qv_u32 pr = ((qv_u32)r * 2056U + 128U) >> 8;
    qv_u32 pg = ((qv_u32)g * 2056U + 128U) >> 8;
    qv_u32 pb = ((qv_u32)b * 2056U + 128U) >> 8;
    qv_u32 r0 = pr >> 8, g0 = pg >> 8, b0 = pb >> 8;
    qv_u32 fr = pr & 255U, fg = pg & 255U, fb = pb & 255U;
    if (r0 >= 8U) { r0 = 7U; fr = 256U; }
    if (g0 >= 8U) { g0 = 7U; fg = 256U; }
    if (b0 >= 8U) { b0 = 7U; fb = 256U; }
    qv_u32 base = (r0 * 9U + g0) * 9U + b0;
    int outv[3];
    for (int c = 0; c < 3; ++c) {
        const qv_u16 *p = out[c] + base;
        int v000 = p[0], v001 = p[1];
        int v010 = p[9], v011 = p[10];
        int v100 = p[81], v101 = p[82];
        int v110 = p[90], v111 = p[91];
        int v00 = QV_LERP(v000, v001, fb);
        int v01 = QV_LERP(v010, v011, fb);
        int v10 = QV_LERP(v100, v101, fb);
        int v11 = QV_LERP(v110, v111, fb);
        int v0 = QV_LERP(v00, v01, fg);
        int v1 = QV_LERP(v10, v11, fg);
        int v10bit = QV_LERP(v0, v1, fr);
        if (v10bit < 0) v10bit = 0;
        if (v10bit > 1023) v10bit = 1023;
        outv[c] = (v10bit + 2) >> 2; /* 0..1023 -> 0..255 */
    }
    *or_ = outv[0]; *og = outv[1]; *ob = outv[2];
}
#endif /* QV_LEGACY_REFERENCE */

/* ---- cell-table trilinear (Q15) ---------------------------------------- */
/* Q8 fraction 0..256 -> Q15 multiplier; 32767 gives exact b for |diff|<=1023
 * (round(diff*32767/32768) == diff), matching the old f=256 lerp. */
static int qv_q15_frac(qv_u32 frac) {
    qv_u32 f = frac << 7;
    if (f > 32767U) f = 32767U;
    return (int)f;
}
/* Matches ARM NEON VQRDMULH.S16: floor((diff*f + 2^14) / 2^15). */
static int qv_lerp_q15(int a, int b, int f) {
    return a + (((b - a) * f + 16384) >> 15);
}

static int qv_cell_channel_scalar(const qv_u16 *p, int fb, int fg, int fr) {
    int v00 = qv_lerp_q15(p[0], p[1], fb);
    int v01 = qv_lerp_q15(p[2], p[3], fb);
    int v10 = qv_lerp_q15(p[4], p[5], fb);
    int v11 = qv_lerp_q15(p[6], p[7], fb);
    int v0 = qv_lerp_q15(v00, v01, fg);
    int v1 = qv_lerp_q15(v10, v11, fg);
    int v = qv_lerp_q15(v0, v1, fr);
    if (v < 0) v = 0;
    if (v > 1023) v = 1023;
    int out = (v + 2) >> 2;
    return out > 255 ? 255 : out;
}

static qv_u32 qv_axis_index(qv_u32 v, qv_u32 *frac) {
    qv_u32 pr = ((v * 2056U + 128U) >> 8);
    qv_u32 i = pr >> 8;
    qv_u32 f = pr & 255U;
    if (i >= 8U) { i = 7U; f = 256U; }
    *frac = f;
    return i;
}

static void qv_cell_sample(const struct qv_table *t, qv_u32 cell,
                           qv_u32 fr, qv_u32 fg, qv_u32 fb,
                           int *or_, int *og, int *ob) {
    int fbf = qv_q15_frac(fb), fgf = qv_q15_frac(fg), frf = qv_q15_frac(fr);
    /* Scalar reference is always used here (scratch/PC/non-NEON paths); it
     * uses the same Q15 order/rounding as the 4-pixel NEON kernel. */
    *or_ = qv_cell_channel_scalar(t->cell[0][cell], fbf, fgf, frf);
    *og = qv_cell_channel_scalar(t->cell[1][cell], fbf, fgf, frf);
    *ob = qv_cell_channel_scalar(t->cell[2][cell], fbf, fgf, frf);
}

/* Processes one pixel y,u,v -> y',u',v', sharing chroma offsets across a block. */
static void qv_pixel_y_cell(const struct qv_table *t, qv_u32 y,
                            int dr, int dg, int db,
                            qv_u8 *yo, qv_u32 *uo, qv_u32 *vo) {
    int r = qv_clamp255((int)y + dr);
    int g = qv_clamp255((int)y + dg);
    int b = qv_clamp255((int)y + db);
    qv_u32 fr, fg, fb;
    qv_u32 r0 = qv_axis_index((qv_u32)r, &fr);
    qv_u32 g0 = qv_axis_index((qv_u32)g, &fg);
    qv_u32 b0 = qv_axis_index((qv_u32)b, &fb);
    qv_u32 cell = (r0 * 8U + g0) * 8U + b0;
    int nr, ng, nb;
    qv_cell_sample(t, cell, fr, fg, fb, &nr, &ng, &nb);
    qv_u32 ny;
    qv_rgb2yuv(nr, ng, nb, &ny, uo, vo);
    *yo = (qv_u8)ny;
}

/* Shared parameter validation for both entry points. */
static int qv_params_ok(const struct qv_table *t, qv_u8 *base,
                        qv_u32 w, qv_u32 h, qv_u32 y_stride, qv_u32 y_offset,
                        qv_u32 uv_offset, qv_u32 uv_stride, qv_u32 uv_order,
                        qv_u32 matrix, int *why) {
    if (why) *why = QV_WHY_NONE;
    if (!t || !base) { if (why) *why = QV_WHY_NULL; return 0; }
    if (matrix != 0U || uv_order > 1U) { if (why) *why = QV_WHY_UNSUPPORTED; return 0; }
    if ((w & 1U) || (h & 1U) || w < 2U || h < 2U || w > 1024U || h > 1024U ||
        (qv_u32)w * h > 1000000U) {
        if (why) *why = QV_WHY_BOUNDS; return 0;
    }
    if (y_stride < w || uv_stride < w || y_stride > 4096U || uv_stride > 4096U) {
        if (why) *why = QV_WHY_BOUNDS; return 0;
    }
    if (y_offset > 0x00FFFFFFU || uv_offset > 0x00FFFFFFU) {
        if (why) *why = QV_WHY_BOUNDS; return 0;
    }
    /* The visible Y window (last byte, exclusive) must end before the first
     * visible UV row; both offsets already include any crop (ox, oy). */
    qv_u32 y_end = y_offset + (h - 1U) * y_stride + w;
    if (y_end < y_offset || uv_offset < y_end) {
        if (why) *why = QV_WHY_BOUNDS; return 0;
    }
    return 1;
}

/* Atomic variant: the frame is copied into a compact scratch buffer (Y: w*h,
 * UV: w*h/2), transformed there, and copied back only after the whole frame
 * finished inside the time budget. Abort/failure therefore leaves the original
 * QView buffer untouched.
 *
 * base:      image buffer start (Y visible window at base + y_offset)
 * w,h:       visible size in pixels (both even)
 * y_stride:  bytes between Y rows
 * y_offset:  byte offset of the first visible Y pixel from base
 * uv_offset: byte offset of the first visible UV row from base
 * uv_stride: bytes between UV rows
 * uv_order:  0 = NV12 (U,V), 1 = NV21 (V,U)
 * scratch:   caller scratch buffer, scratch_cap >= w*h*3/2
 * matrix:    only 0 (full-range BT.601) is currently accepted
 */
static int qv_process_image(const struct qv_table *t, qv_u8 *base,
                            qv_u32 w, qv_u32 h, qv_u32 y_stride, qv_u32 y_offset,
                            qv_u32 uv_offset, qv_u32 uv_stride, qv_u32 uv_order,
                            qv_u32 matrix, qv_u8 *scratch, qv_u32 scratch_cap,
                            qv_u32 max_ms, qv_clock_fn clock, int *why) {
    if (!qv_params_ok(t, base, w, h, y_stride, y_offset, uv_offset, uv_stride,
                      uv_order, matrix, why)) return QV_SKIPPED;
    if (!scratch) { if (why) *why = QV_WHY_NULL; return QV_SKIPPED; }
    qv_u32 pixels = w * h;
    qv_u32 need = pixels + pixels / 2U;
    if (need > scratch_cap) { if (why) *why = QV_WHY_SCRATCH; return QV_SKIPPED; }
    qv_u32 uv_w = w; /* one UV row holds w bytes: w/2 (U,V) pairs */

    qv_clock_fn clk = clock;
    qv_u32 start = clk ? clk() : 0U;
    qv_u8 *sy = scratch;
    qv_u8 *suv = scratch + pixels;

    /* Copy visible Y rows and UV rows into compact scratch. */
    for (qv_u32 row = 0; row < h; ++row) {
        const qv_u8 *src = base + y_offset + row * y_stride;
        qv_u8 *dst = sy + row * w;
        for (qv_u32 x = 0; x < w; ++x) dst[x] = src[x];
    }
    for (qv_u32 row = 0; row < (h >> 1); ++row) {
        const qv_u8 *src = base + uv_offset + row * uv_stride;
        qv_u8 *dst = suv + row * uv_w;
        for (qv_u32 x = 0; x < uv_w; ++x) dst[x] = src[x];
    }

    qv_u32 u_idx = uv_order ? 1U : 0U;
    qv_u32 v_idx = uv_order ? 0U : 1U;
    /* Transform 2x2 blocks in scratch. */
    for (qv_u32 by = 0; by < h; by += 2U) {
        if (max_ms && clk && by && (clk() - start) > max_ms) {
            if (why) *why = QV_WHY_TIMEOUT;
            return QV_SKIPPED;
        }
        qv_u8 *y0 = sy + by * w;
        qv_u8 *y1 = y0 + w;
        qv_u8 *uv = suv + (by >> 1) * uv_w;
        for (qv_u32 bx = 0; bx < w; bx += 2U) {
            qv_u32 u = uv[bx + u_idx];
            qv_u32 v = uv[bx + v_idx];
            int dr, dg, db;
            qv_yuv_offsets(u, v, &dr, &dg, &db);
            qv_u32 u00, v00, u01, v01, u10, v10, u11, v11;
            qv_pixel_y_cell(t, y0[bx], dr, dg, db, &y0[bx], &u00, &v00);
            qv_pixel_y_cell(t, y0[bx + 1U], dr, dg, db, &y0[bx + 1U], &u01, &v01);
            qv_pixel_y_cell(t, y1[bx], dr, dg, db, &y1[bx], &u10, &v10);
            qv_pixel_y_cell(t, y1[bx + 1U], dr, dg, db, &y1[bx + 1U], &u11, &v11);
            qv_u32 uavg = (u00 + u01 + u10 + u11 + 2U) >> 2;
            qv_u32 vavg = (v00 + v01 + v10 + v11 + 2U) >> 2;
            uv[bx + u_idx] = (qv_u8)uavg;
            uv[bx + v_idx] = (qv_u8)vavg;
        }
    }

    /* Commit: copy compact scratch back only after full success. */
    for (qv_u32 row = 0; row < h; ++row) {
        qv_u8 *dst = base + y_offset + row * y_stride;
        const qv_u8 *src = sy + row * w;
        for (qv_u32 x = 0; x < w; ++x) dst[x] = src[x];
    }
    for (qv_u32 row = 0; row < (h >> 1); ++row) {
        qv_u8 *dst = base + uv_offset + row * uv_stride;
        const qv_u8 *src = suv + row * uv_w;
        for (qv_u32 x = 0; x < uv_w; ++x) dst[x] = src[x];
    }
    return QV_OK;
}

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
/* ---- 8-pixel (two adjacent 2x2 blocks) Q-register helpers ------------- */
static int16x8_t qv_lerp8_neon(int16x8_t a, int16x8_t b, int16x8_t f) {
    return vaddq_s16(a, vqrdmulhq_s16(vsubq_s16(b, a), f));
}
/* Join the low or high four u16 lanes of two registers into one vector. */
static int16x8_t qv_join_lo(uint16x8_t x, uint16x8_t y) {
    return vcombine_s16(vreinterpret_s16_u16(vget_low_u16(x)),
                        vreinterpret_s16_u16(vget_low_u16(y)));
}
static int16x8_t qv_join_hi(uint16x8_t x, uint16x8_t y) {
    return vcombine_s16(vreinterpret_s16_u16(vget_high_u16(x)),
                        vreinterpret_s16_u16(vget_high_u16(y)));
}
static void qv_axis8_neon(uint16x8_t v, uint16x8_t c7,
                          uint16x8_t *axis, int16x8_t *frac) {
    uint16x8_t t = vshlq_n_u16(v, 3);
    uint16x8_t pr = vaddq_u16(t, vshrq_n_u16(vaddq_u16(t, vdupq_n_u16(128)), 8));
    uint16x8_t i = vminq_u16(vshrq_n_u16(pr, 8), c7);
    uint16x8_t f = vsubq_u16(pr, vshlq_n_u16(i, 8));
    uint16x8_t q = vminq_u16(vshlq_n_u16(f, 7), vdupq_n_u16(32767));
    *axis = i;
    *frac = vreinterpretq_s16_u16(q);
}
static void qv_rgb2yuv8_neon(uint16x8_t R, uint16x8_t G, uint16x8_t B,
                             uint16x8_t *Y, uint16x8_t *U, uint16x8_t *V) {
    const int16x8_t c128s = vdupq_n_s16(128);
    uint16x8_t yt = vmulq_n_u16(R, 77);
    yt = vmlaq_n_u16(yt, G, 150);
    yt = vmlaq_n_u16(yt, B, 29);
    yt = vaddq_u16(yt, vdupq_n_u16(128));
    *Y = vshrq_n_u16(yt, 8);
    int16x8_t rs = vreinterpretq_s16_u16(R);
    int16x8_t gs = vreinterpretq_s16_u16(G);
    int16x8_t bs = vreinterpretq_s16_u16(B);
    int16x8_t ut = vmulq_n_s16(bs, 128);
    ut = vmlaq_n_s16(ut, rs, -43);
    ut = vmlaq_n_s16(ut, gs, -85);
    ut = vqaddq_s16(ut, c128s);
    *U = vaddq_u16(vreinterpretq_u16_s16(vshrq_n_s16(ut, 8)), vdupq_n_u16(128));
    int16x8_t vt = vmulq_n_s16(rs, 128);
    vt = vmlaq_n_s16(vt, gs, -107);
    vt = vmlaq_n_s16(vt, bs, -21);
    vt = vqaddq_s16(vt, c128s);
    *V = vaddq_u16(vreinterpretq_u16_s16(vshrq_n_s16(vt, 8)), vdupq_n_u16(128));
}
/* Trilinear sample of one channel for 8 pixels.  Each pixel's cell is loaded
 * as one Q register (8 corners), a 4x8 u16 transpose per 4-pixel half plus a
 * join yields the 8 corner vectors across the pixels, then the 7 Q15 lerps
 * run on 8 lanes at once.  Same order/rounding as qv_cell_channel_scalar(). */
static int16x8_t qv_interp8_neon(const qv_u16 *c0, const qv_u16 *c1,
                                 const qv_u16 *c2, const qv_u16 *c3,
                                 const qv_u16 *c4, const qv_u16 *c5,
                                 const qv_u16 *c6, const qv_u16 *c7,
                                 int16x8_t fb, int16x8_t fg, int16x8_t fr) {
    uint16x8_t A0 = vld1q_u16(c0), A1 = vld1q_u16(c1), A2 = vld1q_u16(c2), A3 = vld1q_u16(c3);
    uint16x8_t A4 = vld1q_u16(c4), A5 = vld1q_u16(c5), A6 = vld1q_u16(c6), A7 = vld1q_u16(c7);
    uint16x8x2_t ta = vtrnq_u16(A0, A1), tb = vtrnq_u16(A2, A3);
    uint16x8x2_t tc = vtrnq_u16(A4, A5), td = vtrnq_u16(A6, A7);
    uint32x4x2_t za0 = vzipq_u32(vreinterpretq_u32_u16(ta.val[0]), vreinterpretq_u32_u16(tb.val[0]));
    uint32x4x2_t za1 = vzipq_u32(vreinterpretq_u32_u16(ta.val[1]), vreinterpretq_u32_u16(tb.val[1]));
    uint32x4x2_t zb0 = vzipq_u32(vreinterpretq_u32_u16(tc.val[0]), vreinterpretq_u32_u16(td.val[0]));
    uint32x4x2_t zb1 = vzipq_u32(vreinterpretq_u32_u16(tc.val[1]), vreinterpretq_u32_u16(td.val[1]));
    uint16x8_t z00 = vreinterpretq_u16_u32(za0.val[0]);
    uint16x8_t z01 = vreinterpretq_u16_u32(za0.val[1]);
    uint16x8_t z10 = vreinterpretq_u16_u32(za1.val[0]);
    uint16x8_t z11 = vreinterpretq_u16_u32(za1.val[1]);
    uint16x8_t w00 = vreinterpretq_u16_u32(zb0.val[0]);
    uint16x8_t w01 = vreinterpretq_u16_u32(zb0.val[1]);
    uint16x8_t w10 = vreinterpretq_u16_u32(zb1.val[0]);
    uint16x8_t w11 = vreinterpretq_u16_u32(zb1.val[1]);
    int16x8_t a00 = qv_lerp8_neon(qv_join_lo(z00, w00), qv_join_lo(z10, w10), fb);
    int16x8_t a01 = qv_lerp8_neon(qv_join_hi(z00, w00), qv_join_hi(z10, w10), fb);
    int16x8_t a10 = qv_lerp8_neon(qv_join_lo(z01, w01), qv_join_lo(z11, w11), fb);
    int16x8_t a11 = qv_lerp8_neon(qv_join_hi(z01, w01), qv_join_hi(z11, w11), fb);
    int16x8_t b0 = qv_lerp8_neon(a00, a01, fg);
    int16x8_t b1 = qv_lerp8_neon(a10, a11, fg);
    return qv_lerp8_neon(b0, b1, fr);
}


static int qv_process_image_inplace_neon(const struct qv_table *t, qv_u8 *base,
                                         qv_u32 w, qv_u32 h, qv_u32 y_stride, qv_u32 y_offset,
                                         qv_u32 uv_offset, qv_u32 uv_stride, qv_u32 uv_order,
                                         qv_u32 max_ms, qv_clock_fn clock, int *why) {
    const uint16x8_t c7q = vdupq_n_u16(7);
    const uint16x8_t c255q = vdupq_n_u16(255);
    const int16x8_t c0q = vdupq_n_s16(0);
    const int16x8_t c255sq = vdupq_n_s16(255);
    const int16x8_t c2q = vdupq_n_s16(2);
    qv_clock_fn clk = clock;
    qv_u32 start = clk ? clk() : 0U;
    qv_u32 u_idx = uv_order ? 1U : 0U;
    qv_u32 v_idx = uv_order ? 0U : 1U;

    for (qv_u32 by = 0; by < h; by += 2U) {
        if (max_ms && clk && by && (clk() - start) > max_ms) {
            if (why) *why = QV_WHY_TIMEOUT;
            return QV_SKIPPED;
        }
        qv_u8 *p0 = base + y_offset + by * y_stride;
        qv_u8 *p1 = p0 + y_stride;
        qv_u8 *puv = base + uv_offset + (by >> 1) * uv_stride;
        qv_u8 *pu = puv + u_idx;
        qv_u8 *pv = puv + v_idx;
        /* 8 pixels per iteration: block A at bx, block B at bx+2 (or duplicate
         * block A for the last 2 columns when w % 4 == 2). */
        for (qv_u32 bx = 0; bx < w; bx += 4U) {
            qv_u32 bx1 = (bx + 2U < w) ? bx + 2U : bx;
            qv_u32 u0 = pu[bx], v0 = pv[bx];
            qv_u32 u1 = pu[bx1], v1 = pv[bx1];
            int dr0, dg0, db0, dr1, dg1, db1;
            qv_yuv_offsets(u0, v0, &dr0, &dg0, &db0);
            qv_yuv_offsets(u1, v1, &dr1, &dg1, &db1);

            uint32_t top, bot;
            __builtin_memcpy(&top, p0 + bx, 4);
            __builtin_memcpy(&bot, p1 + bx, 4);
            if (bx1 == bx) { /* w % 4 == 2: duplicate block A into block B lanes */
                top = (top & 0xFFFFU) | (top << 16);
                bot = (bot & 0xFFFFU) | (bot << 16);
            }
            uint16x4_t ytv = vreinterpret_u16_u32(vdup_n_u32(top));
            uint16x4_t ybv = vreinterpret_u16_u32(vdup_n_u32(bot));
            uint16x4_t yy4 = vzip_u16(ytv, ybv).val[0];
            uint8x8_t yb8 = vreinterpret_u8_u16(yy4);
            int16x8_t yv = vreinterpretq_s16_u16(vmovl_u8(yb8));

            int16x8_t drv = vcombine_s16(vdup_n_s16((int16_t)dr0), vdup_n_s16((int16_t)dr1));
            int16x8_t dgv = vcombine_s16(vdup_n_s16((int16_t)dg0), vdup_n_s16((int16_t)dg1));
            int16x8_t dbv = vcombine_s16(vdup_n_s16((int16_t)db0), vdup_n_s16((int16_t)db1));
            int16x8_t rv = vminq_s16(vmaxq_s16(vaddq_s16(yv, drv), c0q), c255sq);
            int16x8_t gv = vminq_s16(vmaxq_s16(vaddq_s16(yv, dgv), c0q), c255sq);
            int16x8_t bv = vminq_s16(vmaxq_s16(vaddq_s16(yv, dbv), c0q), c255sq);

            uint16x8_t r0, g0, b0;
            int16x8_t fr, fg, fb;
            qv_axis8_neon(vreinterpretq_u16_s16(rv), c7q, &r0, &fr);
            qv_axis8_neon(vreinterpretq_u16_s16(gv), c7q, &g0, &fg);
            qv_axis8_neon(vreinterpretq_u16_s16(bv), c7q, &b0, &fb);
            uint16x8_t cellv = vaddq_u16(vshlq_n_u16(r0, 6),
                                         vaddq_u16(vshlq_n_u16(g0, 3), b0));
            qv_u32 i0 = vgetq_lane_u16(cellv, 0);
            qv_u32 i1 = vgetq_lane_u16(cellv, 1);
            qv_u32 i2 = vgetq_lane_u16(cellv, 2);
            qv_u32 i3 = vgetq_lane_u16(cellv, 3);
            qv_u32 i4 = vgetq_lane_u16(cellv, 4);
            qv_u32 i5 = vgetq_lane_u16(cellv, 5);
            qv_u32 i6 = vgetq_lane_u16(cellv, 6);
            qv_u32 i7 = vgetq_lane_u16(cellv, 7);

            int16x8_t R10 = qv_interp8_neon(t->cell[0][i0], t->cell[0][i1],
                                            t->cell[0][i2], t->cell[0][i3],
                                            t->cell[0][i4], t->cell[0][i5],
                                            t->cell[0][i6], t->cell[0][i7], fb, fg, fr);
            int16x8_t G10 = qv_interp8_neon(t->cell[1][i0], t->cell[1][i1],
                                            t->cell[1][i2], t->cell[1][i3],
                                            t->cell[1][i4], t->cell[1][i5],
                                            t->cell[1][i6], t->cell[1][i7], fb, fg, fr);
            int16x8_t B10 = qv_interp8_neon(t->cell[2][i0], t->cell[2][i1],
                                            t->cell[2][i2], t->cell[2][i3],
                                            t->cell[2][i4], t->cell[2][i5],
                                            t->cell[2][i6], t->cell[2][i7], fb, fg, fr);
            uint16x8_t R8 = vminq_u16(vshrq_n_u16(vreinterpretq_u16_s16(vaddq_s16(R10, c2q)), 2), c255q);
            uint16x8_t G8 = vminq_u16(vshrq_n_u16(vreinterpretq_u16_s16(vaddq_s16(G10, c2q)), 2), c255q);
            uint16x8_t B8 = vminq_u16(vshrq_n_u16(vreinterpretq_u16_s16(vaddq_s16(B10, c2q)), 2), c255q);

            uint16x8_t Yv, Uv, Vv;
            qv_rgb2yuv8_neon(R8, G8, B8, &Yv, &Uv, &Vv);
            uint8x8_t yb = vqmovun_s16(vreinterpretq_s16_u16(Yv));
            uint32_t w0 = vget_lane_u32(vreinterpret_u32_u8(yb), 0);
            uint32_t w1 = vget_lane_u32(vreinterpret_u32_u8(yb), 1);
            p0[bx] = (qv_u8)w0;
            p0[bx + 1U] = (qv_u8)(w0 >> 8);
            p1[bx] = (qv_u8)(w0 >> 16);
            p1[bx + 1U] = (qv_u8)(w0 >> 24);
            p0[bx1] = (qv_u8)w1;
            p0[bx1 + 1U] = (qv_u8)(w1 >> 8);
            p1[bx1] = (qv_u8)(w1 >> 16);
            p1[bx1 + 1U] = (qv_u8)(w1 >> 24);

            uint16x4_t s0 = vpadd_u16(vget_low_u16(Uv), vget_low_u16(Vv));
            s0 = vpadd_u16(s0, s0);
            qv_u32 ua0 = ((qv_u32)vget_lane_u16(s0, 0) + 2U) >> 2;
            qv_u32 va0 = ((qv_u32)vget_lane_u16(s0, 1) + 2U) >> 2;
            uint16x4_t s1 = vpadd_u16(vget_high_u16(Uv), vget_high_u16(Vv));
            s1 = vpadd_u16(s1, s1);
            qv_u32 ua1 = ((qv_u32)vget_lane_u16(s1, 0) + 2U) >> 2;
            qv_u32 va1 = ((qv_u32)vget_lane_u16(s1, 1) + 2U) >> 2;
            pu[bx] = (qv_u8)ua0;
            pv[bx] = (qv_u8)va0;
            pu[bx1] = (qv_u8)ua1;
            pv[bx1] = (qv_u8)va1;
        }
    }
    return QV_OK;
}
#endif /* __ARM_NEON */

/* In-place variant: zero extra frame memory. Outputs are byte-identical to
 * qv_process_image() on the same input (verified by pc/qview_pc_test.c).
 * Only the visible w x h window is touched: Y starts at base+y_offset and UV at
 * base+uv_offset (both include any ox/oy crop), rows advance by y_stride /
 * uv_stride, so stride padding and crop margins stay byte-for-byte untouched.
 * Every 2x2 block reads its 4 Y bytes and shared UV pair into locals before it
 * writes any of them back, so no block depends on data changed by another.
 *
 * max_ms: 0 = run the whole frame. Non-zero = emergency brake checked once per
 * 2-row block; if it trips, already processed rows stay transformed and the
 * remaining rows stay original (return QV_SKIPPED, *why = QV_WHY_TIMEOUT).
 */
static int qv_process_image_inplace(const struct qv_table *t, qv_u8 *base,
                                    qv_u32 w, qv_u32 h, qv_u32 y_stride, qv_u32 y_offset,
                                    qv_u32 uv_offset, qv_u32 uv_stride, qv_u32 uv_order,
                                    qv_u32 matrix, qv_u32 max_ms, qv_clock_fn clock,
                                    int *why) {
    if (!qv_params_ok(t, base, w, h, y_stride, y_offset, uv_offset, uv_stride,
                      uv_order, matrix, why)) return QV_SKIPPED;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    return qv_process_image_inplace_neon(t, base, w, h, y_stride, y_offset,
                                         uv_offset, uv_stride, uv_order,
                                         max_ms, clock, why);
#else
    qv_clock_fn clk = clock;
    qv_u32 start = clk ? clk() : 0U;
    qv_u32 u_idx = uv_order ? 1U : 0U;
    qv_u32 v_idx = uv_order ? 0U : 1U;
    for (qv_u32 by = 0; by < h; by += 2U) {
        if (max_ms && clk && by && (clk() - start) > max_ms) {
            if (why) *why = QV_WHY_TIMEOUT;
            return QV_SKIPPED;
        }
        qv_u8 *p0 = base + y_offset + by * y_stride;
        qv_u8 *p1 = p0 + y_stride;
        qv_u8 *puv = base + uv_offset + (by >> 1) * uv_stride;
        qv_u8 *pu = puv + u_idx;
        qv_u8 *pv = puv + v_idx;
        for (qv_u32 bx = 0; bx < w; bx += 2U) {
            qv_u32 u = pu[bx];
            qv_u32 v = pv[bx];
            int dr, dg, db;
            qv_yuv_offsets(u, v, &dr, &dg, &db);
            qv_u8 ny00, ny01, ny10, ny11;
            qv_u32 u00, v00, u01, v01, u10, v10, u11, v11;
            qv_pixel_y_cell(t, p0[bx], dr, dg, db, &ny00, &u00, &v00);
            qv_pixel_y_cell(t, p0[bx + 1U], dr, dg, db, &ny01, &u01, &v01);
            qv_pixel_y_cell(t, p1[bx], dr, dg, db, &ny10, &u10, &v10);
            qv_pixel_y_cell(t, p1[bx + 1U], dr, dg, db, &ny11, &u11, &v11);
            p0[bx] = ny00;
            p0[bx + 1U] = ny01;
            p1[bx] = ny10;
            p1[bx + 1U] = ny11;
            qv_u32 uavg = (u00 + u01 + u10 + u11 + 2U) >> 2;
            qv_u32 vavg = (v00 + v01 + v10 + v11 + 2U) >> 2;
            puv[bx + u_idx] = (qv_u8)uavg;
            puv[bx + v_idx] = (qv_u8)vavg;
        }
    }
    return QV_OK;
#endif
}

#endif /* QVIEW_LUT_CORE_H */
