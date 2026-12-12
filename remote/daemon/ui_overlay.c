/*
 * ui_overlay.c —— 把相机 UI 图层合成到传感器画面上
 *
 * 目标：网页里看到的，和相机 LCD 上看到的一样。
 *
 * 内存
 * ----
 * 相机空闲内存只有 5MB 左右，而整屏 X11 抓屏是 1.5MB。
 * 所以这里不保留任何整屏的 RGBA 缓冲：X11 层按行读进一块 16 行的临时区，
 * 转置成 Y/UV/alpha 写进常驻缓存（合计约 0.9MB）后这块就复用。
 * 早期版本先存整屏、再旋转出第二份、再加合成用的帧副本，峰值 4.5MB，
 * 实测直接把相机拖进 OOM 重启。
 * 也因此不再退回 xwd 路径：xwd 要先攒整屏 RGB，同样会顶到 OOM。
 *
 * alpha
 * -----
 * 合成按 premultiplied over：out = ui + video * (255 - a) / 255。
 * 相机 X 根窗口是 24 位深度，每像素第 4 字节是填充（实测全是 0xff），不带 alpha。
 * 这种情况下退回亮度阈值判定（UI 层里视频区域是纯黑）。
 * 只有 alpha 真的可用（既不是全 0 也不是全 0xff）才按 alpha 合成——
 * 否则「整屏不透明」会被当成「整屏都是 UI」，菜单会连视频一起盖掉。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "ui_overlay.h"
#include "x11_capture.h"

/* X 根窗口是 480x800 竖屏，传感器画面是 800x480：
 *     out(x, y) = in(行 = x, 列 = 479 - y) */
#define UI_SRC_W 480
#define UI_SRC_H 800
#define UI_DST_W 800
#define UI_DST_H 480

/* 亮度回退模式的阈值（r+g+b），仅当 alpha 不可用时使用 */
#define UI_FALLBACK_THRESHOLD 90

static unsigned char *s_y = NULL;    /* w*h     UI 亮度（已乘 alpha） */
static unsigned char *s_uv = NULL;   /* w*h/2   UI 色度（已乘 alpha，交错） */
static unsigned char *s_a = NULL;    /* w*h     alpha 0..255 */
static unsigned char *s_row = NULL;  /* h       该行是否有可见像素 */
static int s_w = 0;
static int s_h = 0;
static int s_valid = 0;
static int s_dirty = 1;
static int s_bright = 0;             /* 1 = alpha 不可用，按亮度重建 */
static long long s_stamp = 0;
static long long s_convert_ms = 0;   /* 最近一次抓屏里转置占的时间（诊断用） */
static long long s_luma_ms = 0;
static long long s_chroma_ms = 0;

static struct x11_conn s_x11;
static int s_x11_tried = 0;

static long long now_ms(void)
{
    struct timeval tv;
    if (gettimeofday(&tv, NULL) != 0) return 0;
    return (long long) tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static int clampi(int v)
{
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

/* v * a / 255，四舍五入，负数同样对称 */
/* v * a / 255，四舍五入，负数同样对称。
 * 不用除法：ARM 上除法要几十个周期，而这里是每像素一次。
 * (t + 128) * 257 >> 16 对 0..65025 的 t 与 t/255 的四舍五入结果一致。 */
static int scale255(int v, int a)
{
    const int t = v * a;
    return (t >= 0) ? (((t + 128) * 257) >> 16) : -((((-t) + 128) * 257) >> 16);
}

int ui_overlay_valid(void)
{
    return s_valid;
}

void ui_overlay_invalidate(void)
{
    s_dirty = 1;
}

void ui_overlay_release(void)
{
    free(s_y);
    free(s_uv);
    free(s_a);
    free(s_row);
    s_y = NULL;
    s_uv = NULL;
    s_a = NULL;
    s_row = NULL;
    s_w = 0;
    s_h = 0;
    s_valid = 0;
    s_dirty = 1;
}

static int ensure_buffers(int w, int h)
{
    if (s_w == w && s_h == h && s_y != NULL) return 0;

    ui_overlay_release();

    s_y = (unsigned char *) malloc((size_t) w * h);
    s_uv = (unsigned char *) malloc((size_t) w * h / 2);
    s_a = (unsigned char *) malloc((size_t) w * h);
    s_row = (unsigned char *) malloc((size_t) h);

    if (s_y == NULL || s_uv == NULL || s_a == NULL || s_row == NULL) {
        ui_overlay_release();
        return -1;
    }
    s_w = w;
    s_h = h;
    return 0;
}

/*
 * 抓屏转换按块转置。
 *
 * 输入是 480x800 竖屏、要转成 800x480：out(x, y) = in(行 x, 列 479 - y)。
 * 逐行处理的话，输出端每写一个像素就跨 800 字节，基本全是 cache miss
 * （实测转换要 100~200 ms）。所以先攒 TILE_ROWS 行输入（都在 L1/L2 里），
 * 再一次把同一输出行的 TILE_ROWS 个像素连续写出去——它们落在同一条 cache line 上。
 */
#define TILE_ROWS_MAX 64
#define TILE_ROWS_DEFAULT 16

static unsigned char s_tile[(size_t) UI_SRC_W * 4 * TILE_ROWS_MAX];
static int s_tile_rows = TILE_ROWS_DEFAULT;   /* 实际用几行，NX_TILE_ROWS 可调（诊断用） */

/* 一次抓屏的扫描状态 */
struct ui_scan {
    int bpl;                    /* 一行输入的字节数 */
    int n;                      /* 已经读进 s_tile 的行数 */
    int x0;                     /* s_tile 第一行对应的输出列 */
    int ir, ib;                 /* R / B 在像素里的字节偏移 */
    int bright;                 /* 本次按亮度重建 alpha */
    unsigned int n_zero;        /* 第 4 字节为 0 的像素数 */
    unsigned int n_ff;          /* 第 4 字节为 0xff 的像素数 */
    long long t_convert;        /* 累计的转置耗时（诊断用） */
    long long t_luma;           /* 其中亮度那段 */
    long long t_chroma;         /* 其中色度那段 */
};

/* 写一个像素的亮度与 alpha（已乘 alpha） */
static void put_luma(struct ui_scan *sc, const unsigned char *p, int i, int oy)
{
    const int r = p[sc->ir], g = p[1], b = p[sc->ib];
    const int raw = p[3];
    const int a = sc->bright ? ((r + g + b > UI_FALLBACK_THRESHOLD) ? 255 : 0) : raw;
    int y = (77 * r + 150 * g + 29 * b) >> 8;

    if (a < 255) y = scale255(y, a);
    s_y[i] = (unsigned char) clampi(y);
    s_a[i] = (unsigned char) a;
    if (a) s_row[oy] = 1;
    if (raw == 0) sc->n_zero++;
    else if (raw == 0xff) sc->n_ff++;
}

/* 把 s_tile 里的 n 行转置进缓存：这 n 行对应输出的 x0 .. x0+n-1 列 */
static void process_tile(struct ui_scan *sc)
{
    const long long t0 = now_ms();
    long long t1;
    const int n = sc->n;
    const int x0 = sc->x0;
    int oy, x, cy;

    /* 亮度：输出行 oy 取输入列 479 - oy */
    for (oy = 0; oy < UI_DST_H; oy++) {
        const unsigned char *base = s_tile + (size_t) (UI_SRC_W - 1 - oy) * 4;
        const int row = oy * UI_DST_W + x0;

        for (x = 0; x < n; x++) {
            put_luma(sc, base + (size_t) x * sc->bpl, row + x, oy);
        }
    }
    sc->t_luma += now_ms() - t0;
    t1 = now_ms();

    /* 色度：每 2x2 一块，四个像素是 (输入行 x, x+1) x (输入列 sx0, sx0-1) */
    for (cy = 0; cy < UI_DST_H / 2; cy++) {
        const int sx0 = UI_SRC_W - 1 - 2 * cy;
        const int oy0 = 2 * cy;

        for (x = 0; x + 1 < n; x += 2) {
            const int ox = x0 + x;
            const int ci = (cy * (UI_DST_W / 2) + (ox >> 1)) * 2;
            int sr = 0, sg = 0, sb = 0, sa = 0, k;

            for (k = 0; k < 4; k++) {
                const unsigned char *p = s_tile + (size_t) (x + (k & 1)) * sc->bpl +
                                         (size_t) ((k & 2) ? sx0 - 1 : sx0) * 4;
                sr += p[sc->ir];
                sg += p[1];
                sb += p[sc->ib];
                sa += s_a[(oy0 + (k >> 1)) * UI_DST_W + ox + (k & 1)];
            }
            sr >>= 2;
            sg >>= 2;
            sb >>= 2;
            sa >>= 2;

            /* Cb/Cr 是围绕 128 的偏移量，这里存 128 + 偏移*a/255，合成时只需再加视频那一项 */
            s_uv[ci + 0] = (unsigned char) clampi(128 + scale255((-43 * sr - 85 * sg + 128 * sb) >> 8, sa));
            s_uv[ci + 1] = (unsigned char) clampi(128 + scale255((128 * sr - 107 * sg - 21 * sb) >> 8, sa));
        }
    }

    sc->t_chroma += now_ms() - t1;
    sc->t_convert += now_ms() - t0;
}

/* 块大小：默认 16 行，NX_TILE_ROWS 可以改（相机 L2 只有 64KB，要实测才知道哪个最顺） */
static void tile_rows_init(void)
{
    const char *env = getenv("NX_TILE_ROWS");
    int v = (env != NULL) ? atoi(env) : TILE_ROWS_DEFAULT;

    if (v < 2) v = 2;
    if (v > TILE_ROWS_MAX) v = TILE_ROWS_MAX;
    s_tile_rows = v;
}

/* X11 层每读一行之前问这里要缓冲 */
static unsigned char *scan_next_row(void *user, int y)
{
    struct ui_scan *sc = (struct ui_scan *) user;

    if (sc->n == s_tile_rows) {     /* 这块满了，先转置掉 */
        process_tile(sc);
        sc->n = 0;
    }
    if (sc->n == 0) sc->x0 = y;     /* 新的一块：记下它对应的输出列起点 */
    return s_tile + (size_t) sc->n++ * sc->bpl;
}

/* 抓一帧并写满缓存。返回 0 成功，-1 失败，1 表示 alpha 不可用、需要按亮度重抓一遍 */
static int stream_once(int bright)
{
    struct ui_scan sc;

    memset(s_row, 0, (size_t) s_h);
    sc.bpl = s_x11.bytes_per_line;
    sc.n = 0;
    sc.x0 = 0;
    sc.ir = s_x11.lsb_first ? 2 : 0;
    sc.ib = s_x11.lsb_first ? 0 : 2;
    sc.bright = bright;
    sc.n_zero = 0;
    sc.n_ff = 0;
    sc.t_convert = 0;
    sc.t_luma = 0;
    sc.t_chroma = 0;

    if (x11_get_image_rows(&s_x11, scan_next_row, &sc) != 0) return -1;
    if (sc.n > 0) process_tile(&sc);          /* 最后一块（正好凑满时也要处理） */
    s_convert_ms = sc.t_convert;
    s_luma_ms = sc.t_luma;
    s_chroma_ms = sc.t_chroma;

    if (!bright) {
        const unsigned int n = (unsigned int) s_w * (unsigned int) s_h;
        if (sc.n_zero == n || sc.n_ff == n) return 1;
    }
    return 0;
}

static int do_refresh(void)
{
    const long long t0 = now_ms();
    int rc;

    tile_rows_init();

    if (!s_x11_tried) {
        s_x11_tried = 1;
        s_x11.fd = -1;
        if (x11_open(&s_x11, getenv("DISPLAY")) != 0) s_x11.fd = -1;
    }
    if (s_x11.fd < 0) return -1;

    if (s_x11.width != UI_SRC_W || s_x11.height != UI_SRC_H) {
        fprintf(stderr, "[ui] unexpected root %dx%d\n", s_x11.width, s_x11.height);
        return -1;
    }
    if (s_x11.bytes_per_line > UI_SRC_W * 4) {
        fprintf(stderr, "[ui] unexpected line size %d\n", s_x11.bytes_per_line);
        return -1;
    }
    if (ensure_buffers(UI_DST_W, UI_DST_H) != 0) return -1;

    rc = stream_once(s_bright);
    if (rc == 1) {
        fprintf(stderr, "[ui] alpha unavailable, falling back to brightness\n");
        s_bright = 1;
        rc = stream_once(1);
    }
    if (rc != 0) {
        /* 连接坏了就下次重连 */
        x11_close(&s_x11);
        s_x11_tried = 0;
        fprintf(stderr, "[ui] capture failed\n");
        return -1;
    }

    s_valid = 1;
    s_dirty = 0;
    s_stamp = now_ms();
    fprintf(stderr, "[ui] refreshed %dx%d in %lld ms (convert %lld = luma %lld + chroma %lld, alpha=%s)\n",
            s_w, s_h, s_stamp - t0, s_convert_ms, s_luma_ms, s_chroma_ms,
            s_bright ? "brightness" : "x11");
    return 0;
}

int ui_overlay_prepare(int min_interval_ms)
{
    const long long now = now_ms();

    if (min_interval_ms < UI_OVERLAY_MIN_INTERVAL_MS) {
        min_interval_ms = UI_OVERLAY_MIN_INTERVAL_MS;
    }
    /* 周期性刷新：UI 里的直方图、曝光读数会自己变，不能只在按键后才抓。
     * 间隔由调用方给，下限 UI_OVERLAY_MIN_INTERVAL_MS；
     * 但被 invalidate() 标记过（注入过按键、客户端要 refresh）就立刻重抓。 */
    if (!s_dirty && s_stamp != 0 && now - s_stamp < min_interval_ms) {
        return s_valid ? 0 : -1;
    }
    if (do_refresh() != 0) return s_valid ? 0 : -1;
    return 0;
}

void ui_overlay_blend_planar(unsigned char *y, unsigned char *cb, unsigned char *cr,
                             int w, int h)
{
    int x, yy, cx, cy;

    if (!s_valid || y == NULL || cb == NULL || cr == NULL) return;
    if (s_w != w || s_h != h) return;

    /*
     * 色度一趟：每 2x2 一块，用块内平均 alpha，避免边缘偏色。
     * 单独扫而不是塞在亮度循环里：以前按 (x&1)&&(y&1) 触发，
     * 块的上两行要是没 UI（整行被 s_row 跳掉），那块的色度就永远不更新。
     */
    for (cy = 0; cy < h / 2; cy++) {
        if (!s_row[cy * 2] && !s_row[cy * 2 + 1]) continue;
        for (cx = 0; cx < w / 2; cx++) {
            const int i = (cy * 2) * w + cx * 2;
            const int aa = (s_a[i] + s_a[i + 1] + s_a[i + w] + s_a[i + w + 1]) >> 2;
            const int ci = cy * (w / 2) + cx;

            if (!aa) continue;
            /* 缓存里已经是 128 + (Cb_ui-128)*a/255，这里只加视频那一项的偏移 */
            cb[ci] = (unsigned char) clampi(s_uv[ci * 2 + 0] + scale255(cb[ci] - 128, 255 - aa));
            cr[ci] = (unsigned char) clampi(s_uv[ci * 2 + 1] + scale255(cr[ci] - 128, 255 - aa));
        }
    }

    /* 亮度一趟：逐像素，只碰有 alpha 的 */
    for (yy = 0; yy < h; yy++) {
        const int row = yy * w;
        if (!s_row[yy]) continue;

        for (x = 0; x < w; x++) {
            const int a = s_a[row + x];
            if (!a) continue;
            /* premultiplied over：UI 已含 alpha，视频乘 (255-a) */
            y[row + x] = (unsigned char) clampi(s_y[row + x] + scale255(y[row + x], 255 - a));
        }
    }
}
