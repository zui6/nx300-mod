/*
 * ui_overlay.c —— 把相机 UI 图层合成到传感器画面上
 *
 * 目标：网页里看到的，和相机 LCD 上看到的一样。
 *
 * 内存
 * ----
 * 相机空闲内存只有 5MB 左右，而整屏 X11 抓屏是 1.5MB。
 * 所以这里不保留任何整屏的 RGBA 缓冲：socket 上读一行、就地转成 Y/UV/alpha
 * 写进常驻缓存（合计约 0.9MB），全程峰值就是这份缓存。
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
static int scale255(int v, int a)
{
    const int t = v * a;
    return (t >= 0) ? (t + 127) / 255 : -((-t + 127) / 255);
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

/* 一次抓屏的扫描状态 */
struct ui_scan {
    const unsigned char *even;  /* 最近读到的偶数行，凑 2x2 色度块用 */
    int ir, ib;                 /* R / B 在像素里的字节偏移 */
    int bright;                 /* 本次按亮度重建 alpha */
    unsigned int n_zero;        /* 第 4 字节为 0 的像素数 */
    unsigned int n_ff;          /* 第 4 字节为 0xff 的像素数 */
};

/* 写一个像素的亮度与 alpha（已乘 alpha），返回 alpha；RGB 累加给调用方算色度 */
static int put_luma(struct ui_scan *sc, const unsigned char *p, int i, int oy,
                    int *sr, int *sg, int *sb)
{
    const int r = p[sc->ir], g = p[1], b = p[sc->ib];
    const int raw = p[3];
    const int a = sc->bright ? ((r + g + b > UI_FALLBACK_THRESHOLD) ? 255 : 0) : raw;
    int y = (77 * r + 150 * g + 29 * b) >> 8;

    if (a < 255) y = (y * a + 127) / 255;
    s_y[i] = (unsigned char) clampi(y);
    s_a[i] = (unsigned char) a;
    if (a) s_row[oy] = 1;
    if (raw == 0) sc->n_zero++;
    else if (raw == 0xff) sc->n_ff++;

    *sr += r;
    *sg += g;
    *sb += b;
    return a;
}

/*
 * 处理相邻两行输入（ye 与 ye+1），它们对应输出的第 ye、ye+1 两列。
 * 输出色度块 (cy, ye/2) 的四个像素是 out(ye,2cy) out(ye+1,2cy)
 * out(ye,2cy+1) out(ye+1,2cy+1)，也就是输入的 (行 ye/ye+1) x (列 sx0/sx0-1)。
 */
static void scan_pair(struct ui_scan *sc, const unsigned char *ra,
                      const unsigned char *rb, int ye)
{
    int cy;

    for (cy = 0; cy < UI_DST_H / 2; cy++) {
        const int oy0 = 2 * cy;
        const int oy1 = oy0 + 1;
        const int sx0 = UI_SRC_W - 1 - oy0;
        const int i0 = oy0 * UI_DST_W + ye;
        const int i1 = oy1 * UI_DST_W + ye;
        const int ci = (cy * (UI_DST_W / 2) + (ye >> 1)) * 2;
        int sr = 0, sg = 0, sb = 0, sa;

        sa  = put_luma(sc, ra + (size_t) sx0 * 4,       i0,     oy0, &sr, &sg, &sb);
        sa += put_luma(sc, rb + (size_t) sx0 * 4,       i0 + 1, oy0, &sr, &sg, &sb);
        sa += put_luma(sc, ra + (size_t) (sx0 - 1) * 4, i1,     oy1, &sr, &sg, &sb);
        sa += put_luma(sc, rb + (size_t) (sx0 - 1) * 4, i1 + 1, oy1, &sr, &sg, &sb);

        sr >>= 2;
        sg >>= 2;
        sb >>= 2;
        sa >>= 2;

        /* Cb/Cr 是围绕 128 的偏移量，这里存 128 + 偏移*a/255，合成时只需再加视频那一项 */
        s_uv[ci + 0] = (unsigned char) clampi(128 + scale255((-43 * sr - 85 * sg + 128 * sb) >> 8, sa));
        s_uv[ci + 1] = (unsigned char) clampi(128 + scale255((128 * sr - 107 * sg - 21 * sb) >> 8, sa));
    }
}

static int scan_row(void *user, const unsigned char *row, int y)
{
    struct ui_scan *sc = (struct ui_scan *) user;

    if ((y & 1) == 0) {
        sc->even = row;   /* 等下一行来凑 2x2 色度块 */
        return 0;
    }
    scan_pair(sc, sc->even, row, y - 1);
    return 0;
}

/* 抓一帧并写满缓存。返回 0 成功，-1 失败，1 表示 alpha 不可用、需要按亮度重抓一遍 */
static int stream_once(int bright)
{
    struct ui_scan sc;

    memset(s_row, 0, (size_t) s_h);
    sc.even = NULL;
    sc.ir = s_x11.lsb_first ? 2 : 0;
    sc.ib = s_x11.lsb_first ? 0 : 2;
    sc.bright = bright;
    sc.n_zero = 0;
    sc.n_ff = 0;

    if (x11_get_image_rows(&s_x11, scan_row, &sc) != 0) return -1;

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
    fprintf(stderr, "[ui] refreshed %dx%d in %lld ms (alpha=%s)\n",
            s_w, s_h, s_stamp - t0, s_bright ? "brightness" : "x11");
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

void ui_overlay_blend(unsigned char *nv12, int w, int h)
{
    unsigned char *Y;
    unsigned char *uv;
    int x, y;

    if (!s_valid || nv12 == NULL) return;
    if (s_w != w || s_h != h) return;

    Y = nv12;
    uv = nv12 + (size_t) w * h;

    for (y = 0; y < h; y++) {
        const int row = y * w;
        if (!s_row[y]) continue;

        for (x = 0; x < w; x++) {
            const int i = row + x;
            int a;

            /* 色度每 2x2 只做一次，用块内平均 alpha，避免边缘偏色。
             * 必须放在亮度判断之前：块内可能只有左上角像素透明，
             * 若先 continue 掉就会漏掉这一块的色度更新。 */
            if (!(x & 1) && !(y & 1)) {
                const int aa = (s_a[i] + s_a[i + 1] + s_a[i + w] + s_a[i + w + 1]) >> 2;
                if (aa) {
                    const int ci = (y >> 1) * (w >> 1) + (x >> 1);
                    /* 缓存里已经是 128 + (Cb_ui-128)*a/255，这里只加视频那一项的偏移 */
                    uv[ci * 2 + 0] = (unsigned char) clampi(s_uv[ci * 2 + 0] +
                                          scale255(uv[ci * 2 + 0] - 128, 255 - aa));
                    uv[ci * 2 + 1] = (unsigned char) clampi(s_uv[ci * 2 + 1] +
                                          scale255(uv[ci * 2 + 1] - 128, 255 - aa));
                }
            }

            a = s_a[i];
            if (!a) continue;

            /* premultiplied over：UI 已含 alpha，视频乘 (255-a) */
            Y[i] = (unsigned char) clampi(s_y[i] + (Y[i] * (255 - a) + 127) / 255);
        }
    }
}
