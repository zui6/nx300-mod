/*
 * ui_overlay.c —— 把相机 UI 图层合成到传感器画面上
 *
 * 目标：网页里看到的，和相机 LCD 上看到的一样。
 *
 * 和旧实现的区别
 * --------------
 * 1) 旧版用「亮度 > 阈值」猜哪些像素是 UI：
 *        mask[i] = (r+g+b > 90)
 *    这个假设只在「UI 层里视频区域是纯黑」时成立。一旦相机弹出**不透明的黑底菜单**，
 *    整块菜单都会被判成「透明」，画面从菜单里透出来，和原机屏幕完全对不上。
 *    新版直接用 XWD 的 alpha 字节，按 premultiplied alpha 合成：
 *        out = ui_premult + video * (255 - alpha) / 255
 *    alpha=0 处露出视频，alpha=255 的黑底如实盖住视频，抗锯齿边缘自然过渡。
 *    这才是原机显示控制器的做法。
 *
 * 2) 旧版每帧都把 UI 从 RGB 转一次 YUV（38 万个像素里逐个算系数）。
 *    新版在刷新时只转一次，之后每帧只剩乘加。
 *
 * 3) 旧版每帧扫满整屏。新版记录「哪一行有可见像素」，整行跳过；
 *    UV 按 2x2 块整体判断，全透明块不碰。
 *
 * 退化保护
 * --------
 * 如果抓到的 alpha 全是 0（某些 X server / xwd 组合不给 alpha），
 * 自动退回旧的亮度判定，保证不会出现「UI 整个消失」。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "screen_jpeg.h"
#include "ui_overlay.h"
#include "x11_capture.h"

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
static long long s_stamp = 0;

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

/*
 * 色度混合。注意 Cb/Cr 是**围绕 128 的偏移量**，不是绝对值：
 *   Cb_out = 128 + (Cb_ui-128)*a/255 + (Cb_vid-128)*(255-a)/255
 * convert() 里已经用 premultiplied RGB 算出了 (Cb_ui-128)*a/255 + 128，
 * 所以这里只要再加视频那一项的偏移。
 * 早期版本直接写 s_uv + uv*(255-a)/255，把 128 的偏置算了两遍，红色会溢出成 255。
 */
static int blend_chroma(int ui_premult, int video, int a)
{
    const int d = video - 128;
    const int t = d * (255 - a);
    const int r = (t >= 0) ? (t + 127) / 255 : -((-t + 127) / 255);
    return clampi(ui_premult + r);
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

/* 按当前 s_a 重算「哪一行有可见像素」 */
static void rebuild_rows(int w, int h)
{
    int x, y;

    for (y = 0; y < h; y++) {
        int any = 0;
        for (x = 0; x < w; x++) {
            if (s_a[y * w + x]) { any = 1; break; }
        }
        s_row[y] = (unsigned char) any;
    }
}

/* 把 RGBA（premultiplied）转成 Y/U/V 并写进缓存 */
static void convert(const unsigned char *rgba, int w, int h)
{
    const int n = w * h;
    int i, x, y;

    for (i = 0; i < n; i++) {
        const int r = rgba[i * 4 + 0];
        const int g = rgba[i * 4 + 1];
        const int b = rgba[i * 4 + 2];
        s_a[i] = rgba[i * 4 + 3];
        s_y[i] = (unsigned char) clampi((77 * r + 150 * g + 29 * b) >> 8);
    }

    /* UV：每 2x2 取平均后转色度。全透明块直接清零。 */
    for (y = 0; y < h; y += 2) {
        const int crow = y >> 1;
        for (x = 0; x < w; x += 2) {
            const int i00 = y * w + x;
            const int i01 = i00 + 1;
            const int i10 = i00 + w;
            const int i11 = i10 + 1;
            const int ci = crow * (w >> 1) + (x >> 1);
            int sr = 0, sg = 0, sb = 0, k;

            for (k = 0; k < 4; k++) {
                const int idx = (k == 0) ? i00 : (k == 1) ? i01 : (k == 2) ? i10 : i11;
                sr += rgba[idx * 4 + 0];
                sg += rgba[idx * 4 + 1];
                sb += rgba[idx * 4 + 2];
            }
            sr >>= 2;
            sg >>= 2;
            sb >>= 2;

            s_uv[ci * 2 + 0] = (unsigned char) clampi(128 + ((-43 * sr - 85 * sg + 128 * sb) >> 8));
            s_uv[ci * 2 + 1] = (unsigned char) clampi(128 + ((128 * sr - 107 * sg - 21 * sb) >> 8));
        }
    }

    /* 行有效位：这一行有没有任何可见像素 */
    rebuild_rows(w, h);
}

/* alpha 不可用时，用亮度重建一张「伪 alpha」 */
static void fallback_from_brightness(const unsigned char *rgba, int w, int h)
{
    const int n = w * h;
    int i;

    for (i = 0; i < n; i++) {
        const int sum = rgba[i * 4 + 0] + rgba[i * 4 + 1] + rgba[i * 4 + 2];
        s_a[i] = (sum > UI_FALLBACK_THRESHOLD) ? 255 : 0;
    }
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

/* 根窗口是 480x800 竖屏，按 rot=2 转成 800x480：
 *   out[y][x] = in[x][W-1-y]
 * 尺寸不是 480x800 时（别的机型）原样拷贝，交给上层按尺寸判断。 */
static unsigned char *rotate_rgba(const unsigned char *in, int W, int H, int *ow, int *oh)
{
    unsigned char *out;
    int x, y;

    if (W != 480 || H != 800) {
        out = (unsigned char *) malloc((size_t) W * H * 4);
        if (out != NULL) memcpy(out, in, (size_t) W * H * 4);
        *ow = W;
        *oh = H;
        return out;
    }

    *ow = 800;
    *oh = 480;
    out = (unsigned char *) malloc((size_t) 800 * 480 * 4);
    if (out == NULL) return NULL;

    for (y = 0; y < 480; y++) {
        const int sx = W - 1 - y;
        for (x = 0; x < 800; x++) {
            memcpy(out + ((size_t) y * 800 + x) * 4,
                   in + ((size_t) x * W + sx) * 4, 4);
        }
    }
    return out;
}

static struct x11_conn s_x11;
static int s_x11_tried = 0;

/*
 * 抓 UI 层。
 * 首选进程内 X11 GetImage：实测 53ms/次（xwd 要 300ms，因为每次 fork+exec 还要
 * 经管道搬 1.5MB）。X11 不可用时退回 xwd，保证功能不丢。
 */
static int capture_rgba(unsigned char **out, int *w, int *h)
{
    if (!s_x11_tried) {
        s_x11_tried = 1;
        s_x11.fd = -1;
        if (x11_open(&s_x11, getenv("DISPLAY")) != 0) {
            fprintf(stderr, "[ui] x11 unavailable, using xwd\n");
            s_x11.fd = -1;
        }
    }

    if (s_x11.fd >= 0) {
        unsigned char *raw = NULL;
        int rw = 0, rh = 0;

        if (x11_get_image(&s_x11, &raw, &rw, &rh) == 0) {
            unsigned char *rot = rotate_rgba(raw, rw, rh, w, h);
            free(raw);
            if (rot != NULL) {
                *out = rot;
                return 0;
            }
            return -1;
        }
        /* 连接坏了就下次重连 */
        x11_close(&s_x11);
        s_x11_tried = 0;
        fprintf(stderr, "[ui] x11 capture failed, using xwd\n");
    }

    return screen_capture_rgba(2, out, w, h);
}

static int do_refresh(void)
{
    unsigned char *rgba = NULL;
    int w = 0, h = 0;
    int i, n, any_alpha = 0;
    long long t0 = now_ms();

    if (capture_rgba(&rgba, &w, &h) != 0 || rgba == NULL) {
        fprintf(stderr, "[ui] capture failed\n");
        return -1;
    }
    if (w <= 0 || h <= 0 || (w & 1) || (h & 1)) {
        free(rgba);
        return -1;
    }
    if (ensure_buffers(w, h) != 0) {
        free(rgba);
        return -1;
    }

    n = w * h;
    for (i = 0; i < n; i++) {
        if (rgba[i * 4 + 3]) { any_alpha = 1; break; }
    }

    convert(rgba, w, h);

    /* convert() 会用 XWD 的 alpha 覆盖 s_a。如果那份 alpha 全是 0，
     * 说明这个 X server 没提供 alpha，改用亮度重建，并把行标记重算一遍。 */
    if (!any_alpha) {
        fprintf(stderr, "[ui] alpha unavailable, falling back to brightness\n");
        fallback_from_brightness(rgba, w, h);
        rebuild_rows(w, h);
    }

    free(rgba);

    s_valid = 1;
    s_dirty = 0;
    s_stamp = now_ms();
    fprintf(stderr, "[ui] refreshed %dx%d in %lld ms\n", w, h, s_stamp - t0);
    return 0;
}

int ui_overlay_prepare(int min_interval_ms)
{
    const long long now = now_ms();

    if (min_interval_ms < UI_OVERLAY_MIN_INTERVAL_MS) {
        min_interval_ms = UI_OVERLAY_MIN_INTERVAL_MS;
    }
    /* 周期性刷新：UI 里的直方图、曝光读数会自己变，不能只在按键后才抓。
     * 间隔由调用方给，下限 UI_OVERLAY_MIN_INTERVAL_MS。 */
    if (s_stamp != 0 && now - s_stamp < min_interval_ms) {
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
                    uv[ci * 2 + 0] = (unsigned char) blend_chroma(s_uv[ci * 2 + 0], uv[ci * 2 + 0], aa);
                    uv[ci * 2 + 1] = (unsigned char) blend_chroma(s_uv[ci * 2 + 1], uv[ci * 2 + 1], aa);
                }
            }

            a = s_a[i];
            if (!a) continue;

            /* premultiplied over：UI 已含 alpha，视频乘 (255-a) */
            Y[i] = (unsigned char) clampi(s_y[i] + (Y[i] * (255 - a) + 127) / 255);
        }
    }
}
