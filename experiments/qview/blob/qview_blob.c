/* NX300 QView RAM blob prototype (freestanding ARM, mapped by loader).
 *
 * Hooks the CCapturePublisher::Publish GOT slot (libcapture + 0x48ed78) and
 * only touches the image when the caller's LR is the QViewReady call return
 * address (libcapture + 0x1fda50). All other callers pass straight through.
 *
 * Modes (config.mode):
 *   0 passthrough: validate LR/args and call original Publish unchanged.
 *   1 probe:       read-only; log image metadata + candidate UV samples.
 *   2 lut:         CPU soft 3D LUT (9^3, 3x730 u16 table.d4lut), applied
 *                  in place to the QView buffer. No scratch frame buffer is
 *                  used, so the whole resident blob is well under 32 KB.
 *                  Layout/validation/timeout failures leave the buffer
 *                  untouched except a timeout trip mid-frame (see core header).
 *
 * No libc, no heap, no TLS. Raw Linux ARM EABI syscalls only.
 */
#include "qview_blob.h"
#include "../qview_lut_core.h"

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;

#define QV_SELECTION_PATH "/var/run/nx300m-lut-selection"
#define QV_TABLE_BYTES 4380U
#define QV_TABLE_WORDS 2190U
#define QV_TABLE_CHANNEL_WORDS 730U
#define QV_TABLE_CACHE_PATH "/tmp/nx300m-qview-table.cache"
#define QV_TABLE_CACHE_MAGIC 0x51544331U /* 'QTC1' */
#define QV_TABLE_CACHE_VERSION 1U
#define QV_EVENT_QVIEW 0x02010006U
#define QV_IMAGE_OBJECT_SPAN 0x80U /* CCapImage up to and including CCapBuffer */

/* libcapture-fw-slpcam-nx300.so CCapImage/CCapBuffer field offsets, verified
 * offline from the exported getters (getGWidth 0x158e4c -> [r0+0x00], etc.;
 * getBuffer 0x15e390 returns r0+0x58; getTopAddress 0x1596a4 -> [r0+4];
 * getTopVirtAddress 0x159758 -> [r0+0x14]; getBufferId 0x1fea0c -> [r0+0x24];
 * getAddressType 0x158df8 -> [r0+0]). */
#define IMG_GWIDTH 0x00U
#define IMG_GHEIGHT 0x04U
#define IMG_WIDTH 0x08U
#define IMG_HEIGHT 0x0CU
#define IMG_OFFSETX 0x10U
#define IMG_OFFSETY 0x14U
#define IMG_FORMAT 0x20U
#define IMG_YCCFORMAT 0x24U
#define IMG_YCCPACK 0x28U
#define IMG_BUFFER 0x58U
#define BUF_ADDRTYPE 0x00U
#define BUF_TOPADDR 0x04U
#define BUF_TOPVIRT 0x14U
#define BUF_ID 0x24U

struct file_stamp {
    unsigned long long device;
    unsigned char pad0[4];
    u32 old_inode, mode, links, uid, gid;
    unsigned long long rdev;
    unsigned char pad3[4];
    long long size;
    u32 block_size;
    unsigned long long blocks;
    u32 atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns;
    unsigned long long inode;
};
typedef char qv_stamp_size_check[sizeof(struct file_stamp) == 104 ? 1 : -1];

struct qview_state {
    volatile u32 busy;
    u32 frames, applied, skipped, errors, timeouts, log_lines, log_suppressed;
    u32 last_why, last_ms, last_cpu_ms;
    /* selection cache */
    u32 sel_valid, sel_gen, sel_strength, sel_reads, sel_hits;
    struct file_stamp sel_stamp;
    char sel_path[256];
    /* table read / tmpfs cache counters */
    u32 table_reads, table_cache_hits, table_cache_misses;
    /* cell table built from the last validated table + strength */
    u32 lut_valid, lut_strength;
    struct qv_table lut;
};

__attribute__((section(".config"), visibility("hidden")))
struct qview_blob_config qview_config;

__attribute__((visibility("hidden")))
struct qview_state qview_state;

/* ---- raw syscalls ------------------------------------------------------- */
static int sys3(int n, int a, int b, int c) {
    register int r0 __asm__("r0") = a;
    register int r1 __asm__("r1") = b;
    register int r2 __asm__("r2") = c;
    register int r7 __asm__("r7") = n;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory", "cc");
    return r0;
}

static u32 rd32(u32 addr) { return *(volatile u32 *)(unsigned long)addr; }

/* mincore(2) on ARM EABI is syscall 219. Used as a cheap read-only guard
 * before dereferencing an address taken from target heap objects, so a stale
 * or bogus QView image pointer cannot fault inside the callback. */
static int page_mapped(u32 addr) {
    u8 vec = 0;
    int rc;
    do { rc = sys3(219, (int)(addr & ~4095U), 4096, (int)&vec); } while (rc == -4);
    return rc == 0;
}
static int range_mapped(u32 base, u32 span) {
    if (!base || !span || base > 0xFFFFFFFFU - span) return 0;
    u32 first = base & ~4095U;
    u32 last = (base + span - 1U) & ~4095U;
    if (last < first) return 0;
    for (u32 p = first; ; p += 4096U) {
        if (!page_mapped(p)) return 0;
        if (p == last) break;
        if (p > 0xFFFFFFFFU - 4096U) return 0;
    }
    return 1;
}

static u32 qv_now_ms(void) {
    struct { int sec, usec; } tv;
    if (sys3(78, (int)&tv, 0, 0) < 0) return 0;
    u64 ms = (u64)(u32)tv.sec * 1000ULL + (u64)((u32)tv.usec / 1000U);
    return (u32)ms;
}

/* Per-thread CPU clock: ARM EABI __NR_clock_gettime=263, clockid
 * CLOCK_THREAD_CPUTIME_ID=3.  Logged next to the wall ms so a run can be
 * attributed to real compute vs. preemption by other threads. */
static u32 qv_thread_cpu_ms(void) {
    struct { int sec, nsec; } ts;
    if (sys3(263, 3, (int)&ts, 0) < 0) return 0;
    u64 ms = (u64)(u32)ts.sec * 1000ULL + (u64)((u32)ts.nsec / 1000000U);
    return (u32)ms;
}

/* ---- tiny string/number helpers (no libc) ------------------------------- */
static int seq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}
static char *sapp(char *p, const char *s) { while (*s) *p++ = *s++; *p = 0; return p; }
static char *snum(char *p, u32 v) {
    char b[10]; unsigned n = 0;
    do { b[n++] = (char)('0' + v % 10U); v /= 10U; } while (v);
    while (n) *p++ = b[--n];
    *p = 0; return p;
}
static char *shex8(char *p, u32 v) {
    static const char hx[] = "0123456789abcdef";
    for (int i = 28; i >= 0; i -= 4) *p++ = hx[(v >> i) & 15U];
    *p = 0; return p;
}
static char *shex16(char *p, const u8 *d, unsigned n) {
    static const char hx[] = "0123456789abcdef";
    for (unsigned i = 0; i < n; ++i) { *p++ = hx[d[i] >> 4]; *p++ = hx[d[i] & 15U]; }
    *p = 0; return p;
}
static void scopy(char *d, const char *s, unsigned cap) {
    unsigned i = 0;
    while (i + 1U < cap && s[i]) { d[i] = s[i]; i++; }
    d[i] = 0;
}
static int sdec(const char **p, u32 *value) {
    unsigned n = 0; u32 v = 0;
    while (**p >= '0' && **p <= '9') {
        unsigned d = (unsigned)(*(*p)++ - '0');
        if (v > 429496729U || (v == 429496729U && d > 5U)) return 0;
        v = v * 10U + d; n++;
    }
    *value = v; return n != 0;
}
static int is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static int read_file(const char *path, void *dst, unsigned capacity) {
    int fd = sys3(5, (int)path, 0, 0);
    if (fd < 0) return fd;
    unsigned n = 0; int rc = 0;
    while (n < capacity) {
        rc = sys3(3, fd, (int)((char *)dst + n), (int)(capacity - n));
        if (rc == -4) continue;
        if (rc <= 0) break;
        n += (unsigned)rc;
    }
    char extra;
    if (n == capacity) {
        do { rc = sys3(3, fd, (int)&extra, 1); } while (rc == -4);
        if (rc > 0) rc = -1;
    }
    sys3(6, fd, 0, 0);
    return rc < 0 ? -1 : (int)n;
}

static int file_stamp(const char *path, struct file_stamp *stamp) {
    int rc;
    do { rc = sys3(195, (int)path, (int)stamp, 0); } while (rc == -4);
    return rc;
}
static int same_stamp(const struct file_stamp *a, const struct file_stamp *b) {
    return a->device == b->device && a->inode == b->inode && a->mode == b->mode &&
           a->size == b->size && a->mtime == b->mtime && a->mtime_ns == b->mtime_ns &&
           a->ctime == b->ctime && a->ctime_ns == b->ctime_ns;
}
static void save_stamp(struct file_stamp *d, const struct file_stamp *s) {
    d->device = s->device; d->inode = s->inode; d->mode = s->mode; d->size = s->size;
    d->mtime = s->mtime; d->mtime_ns = s->mtime_ns; d->ctime = s->ctime; d->ctime_ns = s->ctime_ns;
}

static void qv_log(const char *text, unsigned len) {
    struct qview_state *s = &qview_state;
    if (!qview_config.log_path[0]) return;
    u32 limit = qview_config.log_max ? qview_config.log_max : 200U;
    if (s->log_lines >= limit) { s->log_suppressed++; return; }
    /* O_WRONLY|O_CREAT|O_APPEND on ARM EABI: 1 | 0100 | 02000 */
    int fd = sys3(5, (int)qview_config.log_path, 1 | 64 | 1024, 0644);
    if (fd < 0) return;
    unsigned done = 0;
    while (done < len) {
        int rc = sys3(4, fd, (int)(text + done), (int)(len - done));
        if (rc == -4) continue;
        if (rc <= 0) break;
        done += (unsigned)rc;
    }
    sys3(6, fd, 0, 0);
    s->log_lines++;
}

/* ---- image metadata validation ------------------------------------------ */
struct qview_view {
    u32 image, w, h, gw, gh, ox, oy, fmt, ycc, pack, atype, phys, virt, bid;
    u32 y_stride, y_offset, uv_offset, uv_stride, span, uv_order;
};

static const char *qv_bad(u32 *why, const char *text, u32 reason) {
    if (why) *why = reason;
    return text;
}

/* Reads the CCapImage/CCapBuffer fields without applying any policy. Probe
 * mode logs these fields even when validation below rejects the image, so a
 * layout surprise in P1 is still visible in the log. The image pointer comes
 * from the target heap, so it is mapping-checked before any dereference. */
static int load_fields(u32 image, struct qview_view *v, const char **bad) {
    u32 *z = (u32 *)v;
    for (unsigned i = 0; i < sizeof(*v) / sizeof(u32); ++i) z[i] = 0U;
    if (bad) *bad = 0;
    if (!image || (image & 3U)) { if (bad) *bad = "image-ptr"; return 0; }
    if (!range_mapped(image, QV_IMAGE_OBJECT_SPAN)) { if (bad) *bad = "image-unmapped"; return 0; }
    v->image = image;
    v->gw = rd32(image + IMG_GWIDTH);
    v->gh = rd32(image + IMG_GHEIGHT);
    v->w = rd32(image + IMG_WIDTH);
    v->h = rd32(image + IMG_HEIGHT);
    v->ox = rd32(image + IMG_OFFSETX);
    v->oy = rd32(image + IMG_OFFSETY);
    v->fmt = rd32(image + IMG_FORMAT);
    v->ycc = rd32(image + IMG_YCCFORMAT);
    v->pack = rd32(image + IMG_YCCPACK);
    u32 buf = image + IMG_BUFFER;
    v->atype = rd32(buf + BUF_ADDRTYPE);
    v->phys = rd32(buf + BUF_TOPADDR);
    v->virt = rd32(buf + BUF_TOPVIRT);
    v->bid = rd32(buf + BUF_ID);
    return 1;
}

static int validate_view(struct qview_view *v, const char **bad, u32 *why_out) {
    u32 why = QV_WHY_BOUNDS;
    if (bad) *bad = 0;
    if (!v->image || (v->image & 3U)) {
        if (bad) *bad = qv_bad(&why, "image-ptr", QV_WHY_NULL);
        goto fail;
    }
    if (v->w < 64U || v->h < 64U || (v->w & 1U) || (v->h & 1U) ||
        v->w > 1024U || v->h > 1024U || v->w * v->h > 1000000U) {
        if (bad) *bad = qv_bad(&why, "size", QV_WHY_BOUNDS); goto fail;
    }
    if (v->gw < v->w || v->gw > 2048U || v->gh < v->h || v->gh > 1088U) {
        if (bad) *bad = qv_bad(&why, "gwidth-gheight", QV_WHY_BOUNDS); goto fail;
    }
    if (v->fmt != 2U || v->ycc != 2U || v->pack != 0U || v->atype != 7U) {
        if (bad) *bad = qv_bad(&why, "format", QV_WHY_UNSUPPORTED); goto fail;
    }
    /* Safety hardening after the 19:48 camera hang: only the QView buffer id
     * actually observed in P1/P2 (bid=8) has a verified memory layout.  The
     * previously speculative 0x00010006 path is rejected until its buffer
     * geometry/ownership is independently verified on hardware. */
    if (v->bid != 8U) {
        if (bad) *bad = qv_bad(&why, "buffer-id", QV_WHY_UNSUPPORTED); goto fail;
    }
    if (v->virt < 4096U || (v->virt & 1U)) {
        if (bad) *bad = qv_bad(&why, "virt-addr", QV_WHY_BOUNDS); goto fail;
    }
    u32 layout = qview_config.layout;
    if (layout & ~4U) {
        if (bad) *bad = qv_bad(&why, "layout-bits", QV_WHY_UNSUPPORTED); goto fail;
    }
    /* P1 layout: the QView buffer is a GWidth x (GHeight+4) canvas; 16:9 and
     * 1:1 are crop windows (ox/oy) inside it; the UV plane starts after the
     * extra 4 Y rows. Only the visible window is processed. */
    if ((v->gw & 1U) || (v->gh & 1U)) {
        if (bad) *bad = qv_bad(&why, "stride", QV_WHY_BOUNDS); goto fail;
    }
    if (v->ox > v->gw - v->w || v->oy > v->gh - v->h) {
        if (bad) *bad = qv_bad(&why, "offset", QV_WHY_BOUNDS); goto fail;
    }
    if ((v->ox | v->oy) & 1U) {
        if (bad) *bad = qv_bad(&why, "odd-offset", QV_WHY_BOUNDS); goto fail;
    }
    u32 y_stride = v->gw;
    u32 y_offset = v->oy * y_stride + v->ox;
    u32 uv_plane = v->gw * (v->gh + 4U);
    u32 uv_offset = uv_plane + (v->oy >> 1) * y_stride + v->ox;
    u32 uv_stride = y_stride;
    if (y_offset > 0x00FFFFFFU || uv_plane > 0x00FFFFFFU || uv_offset > 0x00FFFFFFU) {
        if (bad) *bad = qv_bad(&why, "offset", QV_WHY_BOUNDS); goto fail;
    }
    /* Visible Y window (exclusive end) must stay in the Y plane; visible UV
     * end must be within the configured span and actually mapped. */
    u32 y_end = y_offset + (v->h - 1U) * y_stride + v->w;
    u32 uv_end = uv_offset + ((v->h >> 1) - 1U) * uv_stride + v->w;
    u32 max_span = qview_config.max_span ? qview_config.max_span : 1048576U;
    /* Observed canvas allocation is gw x (gh+4) NV12: Y plane gw*(gh+4),
     * UV plane half that many bytes. Never let the visible UV end exceed the
     * theoretical canvas size even if metadata offsets are inconsistent. */
    u32 canvas_total = uv_plane + uv_plane / 2U;
    if (y_end < y_offset || y_end > uv_plane || uv_end < uv_offset ||
        uv_end > canvas_total || uv_end > max_span) {
        if (bad) *bad = qv_bad(&why, "span", QV_WHY_BOUNDS); goto fail;
    }
    if (!range_mapped(v->virt, uv_end)) {
        if (bad) *bad = qv_bad(&why, "unmapped", QV_WHY_BOUNDS); goto fail;
    }
    v->y_stride = y_stride; v->y_offset = y_offset;
    v->uv_offset = uv_offset; v->uv_stride = uv_stride; v->span = uv_end;
    v->uv_order = (layout >> 2) & 1U;
    if (why_out) *why_out = QV_WHY_NONE;
    return 1;
fail:
    if (why_out) *why_out = why;
    return 0;
}

/* ---- selection file + table loading (mirrors lut-port rules) ----------- */
static int ends_with(const char *s, const char *tail) {
    unsigned n = 0, m = 0;
    while (s[n]) n++;
    while (tail[m]) m++;
    if (m > n) return 0;
    return seq(s + (n - m), tail);
}
static int valid_path(const char *path) {
    const char *r = qview_config.root;
    if (!*r) return 0;
    while (*r) if (*path++ != *r++) return 0;
    r = "/looks/";
    while (*r) if (*path++ != *r++) return 0;
    if (!*path) return 0;
    for (const char *p = path; *p; p++) {
        unsigned c = (unsigned char)*p;
        if (c == '.' && p[1] == '.') return 0;
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '/' || c == '_' || c == '-' || c == '.')) return 0;
    }
    /* QView is a preview: table-stock3d.d4lut is the still pipeline's combined
     * factory table and must never be applied a second time here. */
    if (ends_with(path, "table-stock3d.d4lut")) return 0;
    return 1;
}

/* ---- fast selection/table loading + tmpfs table cache ------------------- */
/* ARM EABI fstat64 = 197 (same struct stat64 layout as stat64 = 195). */
static int fstat_fd(int fd, struct file_stamp *st) {
    return sys3(197, fd, (int)st, 0) == 0;
}
static int read_full_fd(int fd, void *dst, unsigned len) {
    unsigned got = 0;
    u8 *p = (u8 *)dst;
    while (got < len) {
        int r = sys3(3, fd, (int)(p + got), (int)(len - got));
        if (r == -4) continue;
        if (r <= 0) return 0;
        got += (unsigned)r;
    }
    return 1;
}
static int write_full_fd(int fd, const void *src, unsigned len) {
    unsigned done = 0;
    const u8 *p = (const u8 *)src;
    while (done < len) {
        int r = sys3(4, fd, (int)(p + done), (int)(len - done));
        if (r == -4) continue;
        if (r <= 0) return 0;
        done += (unsigned)r;
    }
    return 1;
}
static void qv_memzero(void *dst, unsigned len) {
    u8 *p = (u8 *)dst;
    while (len--) *p++ = 0;
}
struct qv_table_cache_hdr {
    u32 magic, version, table_size, path_len;
    struct file_stamp stamp;
    char path[256];
};
typedef char qv_table_cache_hdr_size_check[sizeof(struct qv_table_cache_hdr) == 376 ? 1 : -1];

/* Cache stores the validated raw 4,380-byte table in tmpfs (/tmp) together
 * with the table path and its SD file stamp.  A fresh blob mapping (after
 * restore+apply) can then skip the slow exFAT open/read with one stat check. */
static int table_cache_load(const char *path, qv_u16 *raw) {
    int fd = sys3(5, (int)QV_TABLE_CACHE_PATH, 0, 0);
    if (fd < 0) return 0;
    struct qv_table_cache_hdr h;
    int ok = read_full_fd(fd, &h, (unsigned)sizeof h);
    if (ok) ok = h.magic == QV_TABLE_CACHE_MAGIC && h.version == QV_TABLE_CACHE_VERSION &&
                 h.table_size == QV_TABLE_BYTES && h.path_len > 0 && h.path_len < sizeof h.path &&
                 h.path[h.path_len] == 0 && seq(h.path, path);
    if (ok) {
        struct file_stamp cur;
        ok = file_stamp(path, &cur) == 0 && same_stamp(&h.stamp, &cur);
    }
    if (ok) ok = read_full_fd(fd, raw, QV_TABLE_BYTES);
    sys3(6, fd, 0, 0);
    return ok && qv_table_valid(raw);
}

static void table_cache_store(const char *path, const qv_u16 *raw, const struct file_stamp *st) {
    unsigned plen = 0;
    while (path[plen]) plen++;
    if (!plen || plen >= 256U) return;
    struct qv_table_cache_hdr h;
    qv_memzero(&h, sizeof h);
    h.magic = QV_TABLE_CACHE_MAGIC;
    h.version = QV_TABLE_CACHE_VERSION;
    h.table_size = QV_TABLE_BYTES;
    h.path_len = plen;
    h.stamp = *st;
    for (unsigned i = 0; i <= plen; ++i) h.path[i] = path[i];
    /* O_WRONLY | O_CREAT | O_TRUNC */
    int fd = sys3(5, (int)QV_TABLE_CACHE_PATH, 1 | 64 | 512, 0600);
    if (fd < 0) return;
    if (write_full_fd(fd, &h, (unsigned)sizeof h)) write_full_fd(fd, raw, QV_TABLE_BYTES);
    sys3(6, fd, 0, 0);
}

static int table_sd_load(const char *path, qv_u16 *raw, struct file_stamp *st_out) {
    int fd = sys3(5, (int)path, 0, 0);
    if (fd < 0) return 0;
    struct file_stamp st;
    int have = fstat_fd(fd, &st);
    if (!have && file_stamp(path, &st) != 0) { sys3(6, fd, 0, 0); return 0; }
    if (st.size != (long long)QV_TABLE_BYTES) { sys3(6, fd, 0, 0); return 0; }
    int ok = read_full_fd(fd, raw, QV_TABLE_BYTES);
    if (ok && !have) {
        struct file_stamp after;
        ok = file_stamp(path, &after) == 0 && same_stamp(&st, &after);
    }
    sys3(6, fd, 0, 0);
    if (!ok) return 0;
    *st_out = st;
    return 1;
}

/* Returns 1 when a valid selection is cached in qview_state (including
 * strength 0), 0 on missing/invalid selection or table. */
static int load_selection_and_table(void) {
    struct qview_state *s = &qview_state;
    struct file_stamp now;
    int rc = file_stamp(QV_SELECTION_PATH, &now);
    if (rc == -2) { s->sel_valid = 0; s->lut_valid = 0; return 0; }
    if (rc != 0) return 0;
    if (s->sel_valid && s->lut_valid && same_stamp(&s->sel_stamp, &now)) {
        s->sel_hits++;
        return 1;
    }
    s->sel_valid = 0;
    s->lut_valid = 0;
    s->sel_reads++;
    char text[320];
    int fd = sys3(5, (int)QV_SELECTION_PATH, 0, 0);
    if (fd < 0) return 0;
    struct file_stamp st;
    int have = fstat_fd(fd, &st);
    if (!have && file_stamp(QV_SELECTION_PATH, &st) != 0) { sys3(6, fd, 0, 0); return 0; }
    long long fsize = st.size;
    if (fsize <= 4 || fsize > (long long)(sizeof(text) - 1U)) { sys3(6, fd, 0, 0); return 0; }
    int n = (int)fsize;
    int got = read_full_fd(fd, text, (unsigned)n);
    sys3(6, fd, 0, 0);
    if (!got) return 0;
    for (int i = 0; i < n; ++i) if (!text[i]) return 0;
    text[n] = 0;
    const char *p = text;
    u32 gen = 0, strength = 100U;
    if (!sdec(&p, &gen) || !gen || !is_space(*p)) return 0;
    while (is_space(*p)) p++;
    char path[256]; unsigned k = 0;
    while (*p && !is_space(*p)) {
        if (k >= 255U) return 0;
        path[k++] = *p++;
    }
    path[k] = 0;
    while (is_space(*p)) p++;
    if (*p) {
        if (!sdec(&p, &strength) || strength > 100U) return 0;
        while (is_space(*p)) p++;
        if (*p) return 0;
    }
    if (!valid_path(path)) return 0;
    scopy(s->sel_path, path, sizeof(s->sel_path));
    save_stamp(&s->sel_stamp, &st);
    s->sel_gen = gen; s->sel_strength = strength;
    s->sel_valid = 1;
    if (strength == 0U) { s->lut_strength = 0U; s->lut_valid = 1U; return 1; }

    qv_u16 raw[QV_TABLE_WORDS];
    s->table_reads++;
    struct file_stamp tst;
    int from_cache = table_cache_load(s->sel_path, raw);
    if (from_cache) {
        s->table_cache_hits++;
    } else {
        s->table_cache_misses++;
        if (!table_sd_load(s->sel_path, raw, &tst)) return 0;
        if (!qv_table_valid(raw)) return 0;
        table_cache_store(s->sel_path, raw, &tst);
    }
    qv_blend_table(raw, s->sel_strength, &s->lut);
    s->lut_strength = s->sel_strength;
    s->lut_valid = 1;
    return 1;
}

/* ---- logging ------------------------------------------------------------- */
static void log_skip(u32 tid, const struct qview_view *v, const char *bad, u32 why_txt) {
    struct qview_state *s = &qview_state;
    char text[512]; char *p = text;
    p = sapp(p, "{\"qview\":1,\"mode\":");
    p = snum(p, qview_config.mode);
    p = sapp(p, ",\"tid\":"); p = snum(p, tid);
    p = sapp(p, ",\"event\":\"skip\",\"reason\":\""); p = sapp(p, bad ? bad : "unknown");
    p = sapp(p, "\",\"why\":"); p = snum(p, why_txt);
    p = sapp(p, ",\"image\":\""); p = shex8(p, v ? v->image : 0U); p = sapp(p, "\"");
    p = sapp(p, ",\"w\":"); p = snum(p, v ? v->w : 0U);
    p = sapp(p, ",\"h\":"); p = snum(p, v ? v->h : 0U);
    p = sapp(p, ",\"frames\":"); p = snum(p, s->frames);
    p = sapp(p, ",\"skipped\":"); p = snum(p, s->skipped);
    p = sapp(p, "}\n");
    qv_log(text, (unsigned)(p - text));
}

static void log_probe(u32 tid, const struct qview_view *v, int loaded, int valid, const char *bad) {
    char text[1600]; char *p = text;
    p = sapp(p, "{\"qview\":1,\"mode\":1,\"tid\":"); p = snum(p, tid);
    p = sapp(p, ",\"t\":"); p = snum(p, qv_now_ms());
    p = sapp(p, ",\"loaded\":"); p = snum(p, (u32)loaded);
    p = sapp(p, ",\"valid\":"); p = snum(p, (u32)valid);
    p = sapp(p, ",\"bad\":\""); p = sapp(p, bad ? bad : "");
    p = sapp(p, "\"");
    p = sapp(p, ",\"w\":"); p = snum(p, v->w);
    p = sapp(p, ",\"h\":"); p = snum(p, v->h);
    p = sapp(p, ",\"gw\":"); p = snum(p, v->gw);
    p = sapp(p, ",\"gh\":"); p = snum(p, v->gh);
    p = sapp(p, ",\"ox\":"); p = snum(p, v->ox);
    p = sapp(p, ",\"oy\":"); p = snum(p, v->oy);
    p = sapp(p, ",\"fmt\":"); p = snum(p, v->fmt);
    p = sapp(p, ",\"ycc\":"); p = snum(p, v->ycc);
    p = sapp(p, ",\"pack\":"); p = snum(p, v->pack);
    p = sapp(p, ",\"atype\":"); p = snum(p, v->atype);
    p = sapp(p, ",\"bid\":"); p = snum(p, v->bid);
    p = sapp(p, ",\"phys\":\""); p = shex8(p, v->phys); p = sapp(p, "\"");
    p = sapp(p, ",\"virt\":\""); p = shex8(p, v->virt); p = sapp(p, "\"");
    p = sapp(p, ",\"ystride\":"); p = snum(p, v->y_stride);
    p = sapp(p, ",\"uvoff\":"); p = snum(p, v->uv_offset);
    p = sapp(p, ",\"uvstride\":"); p = snum(p, v->uv_stride);
    p = sapp(p, ",\"span\":"); p = snum(p, v->span);
    p = sapp(p, ",\"image\":\""); p = shex8(p, v->image); p = sapp(p, "\"");
    p = sapp(p, ",\"samples\":[");
    /* Read-only byte samples at candidate UV-plane offsets. Candidates cover
     * width*height, GWidth*height, GWidth*GHeight (+/-4), 4 KiB-aligned Y-plane
     * ends and the raw base, so P1 can tell which plane actually follows Y. */
    u32 raw_c[8]; unsigned nr = 0;
    u32 pixels = v->w * v->h;
    raw_c[nr++] = 0U;
    raw_c[nr++] = pixels;
    raw_c[nr++] = v->gw * v->h;
    raw_c[nr++] = v->gw * v->gh;
    raw_c[nr++] = v->gw * (v->gh > 4U ? v->gh - 4U : v->gh);
    raw_c[nr++] = (pixels + 4095U) & ~4095U;
    raw_c[nr++] = (v->gw * v->h + 4095U) & ~4095U;
    raw_c[nr++] = v->gw * (v->gh + 4U);
    u32 cand[8]; unsigned nc = 0;
    for (unsigned i = 0; i < nr; ++i) {
        u32 off = raw_c[i];
        int dup = 0;
        for (unsigned j = 0; j < nc; ++j) if (cand[j] == off) dup = 1;
        if (!dup && nc < 8U) cand[nc++] = off;
    }
    unsigned emitted = 0;
    for (unsigned i = 0; i < nc; ++i) {
        u32 off = cand[i];
        if (!loaded || !v->virt || off > 0x00FFFFFFU || off + 16U > 0x00FFFFFFU) continue;
        /* Probe never dereferences an address without a mapping confirmation. */
        if (!page_mapped(v->virt + off) || !page_mapped(v->virt + off + 15U)) continue;
        if (emitted) p = sapp(p, ",");
        p = sapp(p, "{\"o\":"); p = snum(p, off);
        p = sapp(p, ",\"hex\":\"");
        p = shex16(p, (const u8 *)(unsigned long)(v->virt + off), 16U);
        p = sapp(p, "\"}");
        emitted++;
    }
    p = sapp(p, "]}\n");
    qv_log(text, (unsigned)(p - text));
}

static void log_lut(u32 tid, const struct qview_view *v, int ok, const char *bad) {
    struct qview_state *s = &qview_state;
    char text[512]; char *p = text;
    p = sapp(p, "{\"qview\":1,\"mode\":2,\"tid\":"); p = snum(p, tid);
    p = sapp(p, ",\"event\":"); p = sapp(p, ok ? "\"applied\"" : "\"skipped\"");
    p = sapp(p, ",\"reason\":\""); p = sapp(p, bad ? bad : "ok");
    p = sapp(p, "\",\"frames\":"); p = snum(p, s->frames);
    p = sapp(p, ",\"applied\":"); p = snum(p, s->applied);
    p = sapp(p, ",\"skipped\":"); p = snum(p, s->skipped);
    p = sapp(p, ",\"timeouts\":"); p = snum(p, s->timeouts);
    p = sapp(p, ",\"ms\":"); p = snum(p, s->last_ms);
    p = sapp(p, ",\"cpu_ms\":"); p = snum(p, s->last_cpu_ms);
    p = sapp(p, ",\"why\":"); p = snum(p, s->last_why);
    p = sapp(p, ",\"gen\":"); p = snum(p, s->sel_gen);
    p = sapp(p, ",\"strength\":"); p = snum(p, s->sel_strength);
    p = sapp(p, ",\"w\":"); p = snum(p, v ? v->w : 0U);
    p = sapp(p, ",\"h\":"); p = snum(p, v ? v->h : 0U);
    p = sapp(p, ",\"bid\":"); p = snum(p, v ? v->bid : 0U);
    p = sapp(p, "}\n");
    qv_log(text, (unsigned)(p - text));
}

/* ---- callback handling --------------------------------------------------- */
static int qv_lock(volatile u32 *p) { return __sync_bool_compare_and_swap(p, 0U, 1U); }
static void qv_unlock(volatile u32 *p) { __atomic_store_n(p, 0U, __ATOMIC_RELEASE); }

static void qview_handle(u32 image) {
    struct qview_state *s = &qview_state;
    u32 tid = (u32)sys3(224, 3, 0, 0);
    s->frames++;
    struct qview_view v;
    const char *bad = 0;
    int loaded = load_fields(image, &v, &bad);
    u32 mode = qview_config.mode;
    if (mode == QVIEW_MODE_PROBE) {
        u32 why = 0;
        int valid = loaded && validate_view(&v, &bad, &why);
        /* Probe logs fields even when the image fails validation. */
        log_probe(tid, &v, loaded, valid, bad);
        return;
    }
    if (mode != QVIEW_MODE_LUT) return;
    u32 why = 0;
    if (!loaded || !validate_view(&v, &bad, &why)) {
        s->skipped++;
        if (s->log_lines < 12U) log_skip(tid, loaded ? &v : 0, bad, why);
        return;
    }

    if (!qv_lock(&s->busy)) {
        s->skipped++;
        if (s->log_lines < 12U) log_skip(tid, &v, "busy", QV_WHY_NONE);
        return;
    }
    u32 start = qv_now_ms();
    u32 cpu_start = qv_thread_cpu_ms();
    int ok = 0; const char *reason = "nosel";
    if (!load_selection_and_table()) {
        reason = "selection-table";
    } else if (s->sel_strength == 0U) {
        reason = "strength-zero";
    } else {
        int pwhy = 0;
        int rc = qv_process_image_inplace(&s->lut, (u8 *)(unsigned long)v.virt,
                                          v.w, v.h, v.y_stride, v.y_offset,
                                          v.uv_offset, v.uv_stride, v.uv_order, 0U,
                                          qview_config.max_ms, qv_now_ms, &pwhy);
        s->last_why = (u32)pwhy;
        if (rc == QV_OK) { ok = 1; reason = "ok"; }
        else if (pwhy == QV_WHY_TIMEOUT) { s->timeouts++; reason = "timeout"; }
        else if (pwhy == QV_WHY_SCRATCH) { reason = "scratch"; }
        else if (pwhy == QV_WHY_UNSUPPORTED) { reason = "unsupported"; }
        else { reason = "bounds"; }
    }
    s->last_ms = qv_now_ms() - start;
    s->last_cpu_ms = qv_thread_cpu_ms() - cpu_start;
    if (ok) s->applied++; else s->skipped++;
    qv_unlock(&s->busy);
    log_lut(tid, &v, ok, reason);
}

/* Reached through the CCapturePublisher::Publish PLT GOT slot (libcapture +
 * 0x48ed78). lr is the original call return address; only the QViewReady call
 * site (base + 0x1fda50) is intercepted. Other callers are forwarded intact. */
__attribute__((visibility("hidden"), noinline))
void qview_publish_hook(void *self, unsigned long event, long param, void *image) {
    void (*orig)(void *, unsigned long, long, void *) =
        (void (*)(void *, unsigned long, long, void *))(unsigned long)qview_config.original_publish;
    u32 lr = (u32)(unsigned long)__builtin_return_address(0);
    if (qview_config.abi == QVIEW_BLOB_ABI &&
        qview_config.size == sizeof(struct qview_blob_config) &&
        lr == qview_config.qview_return && event == QV_EVENT_QVIEW && image) {
        qview_handle((u32)(unsigned long)image);
    }
    orig(self, event, param, image);
}
