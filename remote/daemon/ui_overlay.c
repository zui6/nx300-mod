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
#include "ui_fb.h"

/* X 根窗口是 480x800 竖屏，传感器画面是 800x480：
 *     out(x, y) = in(行 = x, 列 = 479 - y) */
#define UI_SRC_W 480
#define UI_SRC_H 800
#define UI_DST_W 800
#define UI_DST_H 480

/* 亮度回退模式的阈值（r+g+b），仅当 alpha 不可用时使用 */
#define UI_FALLBACK_THRESHOLD 90

static unsigned char *s_y = NULL;    /* w*h     UI 亮度（已乘 alpha） */
static unsigned char *s_uv = NULL;   /* w*h/2   UI 色度（已乘 alpha，交错），紧跟在 s_y 后面 */
static unsigned char *s_a = NULL;    /* w*h     alpha 0..255 */
static unsigned char *s_blk = NULL;  /* (w/8)*h  8 像素块里有没有 UI，合成时只碰这些块 */
static int s_w = 0;
static int s_h = 0;
static int s_valid = 0;
static int s_dirty = 1;
static int s_bright = 0;             /* 1 = alpha 不可用，按亮度重建 */
static unsigned long s_version = 0;  /* UI 可能变了的次数，网页据此决定要不要重取叠加图 */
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
    s_version++;
}

unsigned long ui_overlay_version(void)
{
    return s_version;
}

int ui_overlay_get_nv12(unsigned char **nv12, unsigned char **alpha, int *w, int *h)
{
    if (!s_valid || s_y == NULL) return -1;
    if (nv12 != NULL) *nv12 = s_y;      /* Y 平面在前、UV 交错在后，正好是 NV12 */
    if (alpha != NULL) *alpha = s_a;
    if (w != NULL) *w = s_w;
    if (h != NULL) *h = s_h;
    return 0;
}

void ui_overlay_release(void)
{
    free(s_y);                           /* s_uv 紧跟在 s_y 后面，一起释放 */
    free(s_a);
    free(s_blk);
    s_y = NULL;
    s_uv = NULL;
    s_a = NULL;
    s_blk = NULL;
    s_w = 0;
    s_h = 0;
    s_valid = 0;
    s_dirty = 1;
}

static int ensure_buffers(int w, int h)
{
    if (s_w == w && s_h == h && s_y != NULL) return 0;

    ui_overlay_release();

    /* Y 和 UV 连在一块：这样缓存本身就是一张 NV12，可以直接丢给编码器
     * 单独出一张「UI 叠在黑底上」的图（网页叠加用）。 */
    s_y = (unsigned char *) malloc((size_t) w * h * 3 / 2);
    s_a = (unsigned char *) malloc((size_t) w * h);
    s_blk = (unsigned char *) malloc((size_t) (w >> 3) * h);

    if (s_y == NULL || s_a == NULL || s_blk == NULL) {
        ui_overlay_release();
        return -1;
    }
    s_uv = s_y + (size_t) w * h;
    s_w = w;
    s_h = h;
    return 0;
}

/* ---- 直接 framebuffer 模式：块哈希找变化，只转换变化块 ----
 * X server 不支持 DAMAGE/MIT-SHM，GetImage 每次要把 1.5MB 整屏走 socket；
 * 直接读 UI 窗口内存后，16x16 块全屏哈希一次约 6~10ms，只有变化块才做换算。
 * 失败（/dev/mem 不可用、寄存器异常）就退回 X11 路径。 */
#define FB_BLK    UI_OVERLAY_BLK
#define FB_COLS   UI_OVERLAY_BLK_COLS
#define FB_ROWS   UI_OVERLAY_BLK_ROWS
#define FB_GRID   UI_OVERLAY_BLK_COUNT

static struct ui_fb s_fb;
static int s_fb_state = 0;          /* 0=未尝试 1=可用 -1=不可用 */
static int s_fb_bright = 0;         /* 1=按亮度判定 alpha（第 4 字节不可用） */
static unsigned char s_fb_pending[UI_OVERLAY_PENDING_BYTES];
static unsigned long s_fb_seq = 0;

/* 采样判定第 4 字节是不是 24 位 X 的填充：只有 0/255 就退回亮度阈值 */
static int fb_detect_bright(void)
{
    const size_t n = (size_t) UI_FB_WIDTH * UI_FB_HEIGHT;
    const unsigned char *base = (const unsigned char *) s_fb.fb_map;
    size_t i;

    for (i = 0; i < n; i += 997) {
        const int x = (int) (i % UI_FB_WIDTH);
        const int y = (int) (i / UI_FB_WIDTH);
        const unsigned char v = base[(size_t) y * s_fb.stride + (size_t) x * 4 + 3];
        if (v != 0 && v != 255) return 0;
    }
    return 1;
}

static int fb_open_once(void)
{
    char err[160];

    if (s_fb_state != 0) return s_fb_state == 1;
    if (ui_fb_open(&s_fb, err, sizeof(err)) != UI_FB_OK) {
        fprintf(stderr, "[ui] fb unavailable: %s\n", err[0] ? err : "?");
        s_fb_state = -1;
        return 0;
    }
    if (ensure_buffers(UI_DST_W, UI_DST_H) != 0) {
        ui_fb_close(&s_fb);
        s_fb_state = -1;
        return 0;
    }
    s_fb_bright = fb_detect_bright();
    s_fb_state = 1;
    fprintf(stderr, "[ui] fb ready base=0x%x %dx%d alpha=%s\n",
            s_fb.base_phys, s_fb.width, s_fb.height,
            s_fb_bright ? "brightness" : "x11");
    return 1;
}

/* 把一个 16x16 输出块从 framebuffer 转进 s_y/s_uv/s_a/s_blk。
 * 坐标映射：out(x, y) = in(行 = x, 列 = 479 - y)。 */
static void fb_convert_block(int ox0, int oy0)
{
    uint8_t tile[FB_BLK][FB_BLK][4];
    uint8_t abuf[FB_BLK][FB_BLK];
    const unsigned char *map = (const unsigned char *) s_fb.fb_map;
    const int c_start = (UI_SRC_W - 1) - oy0 - (FB_BLK - 1);
    const int bw = UI_DST_W >> 3;
    int i, j, k;

    for (i = 0; i < FB_BLK; i++) {
        const unsigned char *row = map +
            (size_t) (ox0 + i) * (size_t) s_fb.stride + (size_t) c_start * 4;
        for (k = 0; k < FB_BLK; k++) {
            j = FB_BLK - 1 - k;          /* 列递增 -> 输出 y 递减 */
            tile[i][j][0] = row[k * 4 + 0];
            tile[i][j][1] = row[k * 4 + 1];
            tile[i][j][2] = row[k * 4 + 2];
            tile[i][j][3] = row[k * 4 + 3];
        }
    }

    for (j = 0; j < FB_BLK; j++) {
        const int row = (oy0 + j) * UI_DST_W + ox0;
        for (i = 0; i < FB_BLK; i++) {
            unsigned char *p = tile[i][j];
            const int b = p[0], g = p[1], r = p[2], raw = p[3];
            const int a = s_fb_bright
                ? ((r + g + b > UI_FALLBACK_THRESHOLD) ? 255 : 0) : raw;
            int y = (77 * r + 150 * g + 29 * b) >> 8;

            /* framebuffer 的 RGB 已经是预乘 alpha（实测半透明像素 R/G/B <= A），
             * 不能再乘一次 alpha；全透明像素直接清 0（亮度兜底模式也是）。 */
            if (!a) {
                y = 0;
                p[0] = p[1] = p[2] = 0;
            }
            s_y[row + i] = (unsigned char) clampi(y);
            s_a[row + i] = (unsigned char) a;
            abuf[j][i] = (unsigned char) a;
        }
    }

    /* 重算这个块覆盖的 2x2 个 8 像素块掩码（合成时跳过空白块用） */
    for (j = 0; j < 2; j++) {
        for (i = 0; i < 2; i++) {
            int any = 0, jj, ii;
            for (jj = 0; jj < 8 && !any; jj++) {
                for (ii = 0; ii < 8; ii++) {
                    if (abuf[j * 8 + jj][i * 8 + ii]) { any = 1; break; }
                }
            }
            s_blk[((oy0 >> 3) + j) * bw + ((ox0 >> 3) + i)] = (unsigned char) any;
        }
    }

    /* 色度：每 2x2 一块，算法与 process_tile 一致（预乘、块内平均 alpha） */
    for (j = 0; j < FB_BLK / 2; j++) {
        const int sy0 = 2 * j;
        for (i = 0; i < FB_BLK / 2; i++) {
            const int sx0 = 2 * i;
            const unsigned char *p;
            int sr, sg, sb, ci;

            p = tile[sx0][sy0];         sr = p[2]; sg = p[1]; sb = p[0];
            p = tile[sx0 + 1][sy0];     sr += p[2]; sg += p[1]; sb += p[0];
            p = tile[sx0][sy0 + 1];     sr += p[2]; sg += p[1]; sb += p[0];
            p = tile[sx0 + 1][sy0 + 1]; sr += p[2]; sg += p[1]; sb += p[0];
            sr >>= 2; sg >>= 2; sb >>= 2;

            ci = (((oy0 >> 1) + j) * (UI_DST_W / 2) + ((ox0 >> 1) + i)) * 2;
            /* RGB 已预乘 alpha，偏移量本身就带 alpha 权重，不再乘 sa */
            s_uv[ci + 0] = (unsigned char) clampi(
                128 + ((-43 * sr - 85 * sg + 128 * sb) >> 8));
            s_uv[ci + 1] = (unsigned char) clampi(
                128 + ((128 * sr - 107 * sg - 21 * sb) >> 8));
        }
    }
}

static void fb_convert_all(void)
{
    int by, bx;

    for (by = 0; by < FB_ROWS; by++) {
        for (bx = 0; bx < FB_COLS; bx++) {
            fb_convert_block(bx * FB_BLK, by * FB_BLK);
        }
    }
}

int ui_overlay_fb_available(void)
{
    return fb_open_once();
}

int ui_overlay_fb_scan(void)
{
    const long long t0 = now_ms();
    int n, i;

    if (!fb_open_once()) return -1;

    /* 显示窗口是双缓冲（0xdf300000 / 0xdf480000 来回翻），每次扫描跟随当前
     * 显示中的那块。两块映射都缓存着，基线哈希不重置，所以翻页后仍然只报
     * 内容真正变化的块（而不是整屏重传）。 */
    {
        char ferr[96];
        const int fol = ui_fb_follow(&s_fb, ferr, sizeof(ferr));
        if (fol < 0) {
            fprintf(stderr, "[ui] fb follow failed: %s\n", ferr);
            return -1;
        }
        if (fol == 1) {
            /* 只在真正切换缓冲时打印一次；注意别刷屏 */
            static uint32_t last_logged;
            if (s_fb.base_phys != last_logged) {
                last_logged = s_fb.base_phys;
                fprintf(stderr, "[ui] fb base -> 0x%x\n", s_fb.base_phys);
            }
        }
    }

    if (!s_valid) {
        if (ensure_buffers(UI_DST_W, UI_DST_H) != 0) return -1;
        if (ui_fb_hash_init(&s_fb) != UI_FB_OK) return -1;
        fb_convert_all();
        s_valid = 1;
        s_dirty = 0;
        s_stamp = now_ms();
        s_version++;
        s_fb_seq++;
        memset(s_fb_pending, 0, sizeof(s_fb_pending));
        fprintf(stderr, "[ui] fb full %dx%d in %lld ms (alpha=%s)\n",
                UI_DST_W, UI_DST_H, s_stamp - t0,
                s_fb_bright ? "brightness" : "x11");
        return 0;
    }

    n = ui_fb_hash_refresh(&s_fb);
    if (n < 0) return -1;
    if (n > 0) {
        const uint16_t *list = ui_fb_changed_list(&s_fb);
        for (i = 0; i < n; i++) {
            const int blk = (int) list[i];
            const int ibx = blk % UI_FB_COLS;     /* 输入列块 -> 输出 y 块 */
            const int iby = blk / UI_FB_COLS;     /* 输入行块 -> 输出 x 块 */
            const int obx = iby;
            const int oby = (UI_FB_COLS - 1) - ibx;
            const int idx = oby * FB_COLS + obx;

            fb_convert_block(obx * FB_BLK, oby * FB_BLK);
            s_fb_pending[idx >> 3] |= (unsigned char) (1u << (idx & 7));
        }
        s_version++;
        s_fb_seq++;
        s_dirty = 0;
    }
    s_stamp = now_ms();
    return n;
}

unsigned long ui_overlay_fb_seq(void)
{
    return s_fb_seq;
}

const unsigned char *ui_overlay_fb_pending(void)
{
    return s_fb_pending;
}

void ui_overlay_fb_pending_clear(void)
{
    memset(s_fb_pending, 0, sizeof(s_fb_pending));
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

/* 把 s_tile 里的 n 行转置进缓存：这 n 行对应输出的 x0 .. x0+n-1 列 */
static void process_tile(struct ui_scan *sc)
{
    const long long t0 = now_ms();
    long long t1;
    const int n = sc->n;
    const int x0 = sc->x0;
    const int bpl = sc->bpl;
    const int ir = sc->ir, ib = sc->ib, bright = sc->bright;
    unsigned int n_zero = 0, n_ff = 0;
    int oy, x, cy;

    /*
     * 亮度：输出行 oy 取输入列 479 - oy。
     * 结构体字段和计数器都提到循环外：编译器没法证明写 s_y / s_a 不会改到 *sc，
     * 不提的话每像素都要把字段重读一遍，计数器还带一个跨迭代的内存依赖。
     */
    for (oy = 0; oy < UI_DST_H; oy++) {
        const unsigned char *base = s_tile + (size_t) (UI_SRC_W - 1 - oy) * 4;
        const int row = oy * UI_DST_W + x0;

        for (x = 0; x < n; x++) {
            const unsigned char *p = base + (size_t) x * bpl;
            const int r = p[ir], g = p[1], b = p[ib];
            const int raw = p[3];
            const int a = bright ? ((r + g + b > UI_FALLBACK_THRESHOLD) ? 255 : 0) : raw;
            int y = (77 * r + 150 * g + 29 * b) >> 8;

            if (a < 255) y = scale255(y, a);
            s_y[row + x] = (unsigned char) clampi(y);
            s_a[row + x] = (unsigned char) a;
            if (a) s_blk[(row + x) >> 3] = 1;     /* w 是 8 的倍数，所以 i>>3 就是块号 */
            if (raw == 0) n_zero++;
            else if (raw == 0xff) n_ff++;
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
                const unsigned char *p = s_tile + (size_t) (x + (k & 1)) * bpl +
                                         (size_t) ((k & 2) ? sx0 - 1 : sx0) * 4;
                sr += p[ir];
                sg += p[1];
                sb += p[ib];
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

    sc->n_zero += n_zero;
    sc->n_ff += n_ff;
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

    memset(s_blk, 0, (size_t) (s_w >> 3) * s_h);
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
    /* 优先走直接 framebuffer：不再每次整屏 GetImage。
     * 只有首次、被 invalidate 标记过、或超过间隔时才扫描；变化块才会被换算。 */
    if (fb_open_once()) {
        if (!s_valid || s_dirty || s_stamp == 0 || now - s_stamp >= min_interval_ms) {
            if (ui_overlay_fb_scan() != 0 && !s_valid) return -1;
        }
        return s_valid ? 0 : -1;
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
    const int bw = w >> 3;              /* 每行多少个 8 像素块 */
    int x, yy, bx, cx, cy;

    if (!s_valid || y == NULL || cb == NULL || cr == NULL) return;
    if (s_w != w || s_h != h) return;

    /*
     * 色度一趟：每 2x2 一块，用块内平均 alpha，避免边缘偏色。
     * 单独扫而不是塞在亮度循环里：以前按 (x&1)&&(y&1) 触发，
     * 块的上两行要是没 UI（整行被 s_row 跳掉），那块的色度就永远不更新。
     * 一个 2x2 色度块落在 cx/4 这个 8 像素块里，先按块掩码跳过大片空白。
     */
    for (cy = 0; cy < h / 2; cy++) {
        const unsigned char *b0 = s_blk + (size_t) (cy * 2) * bw;
        const unsigned char *b1 = s_blk + (size_t) (cy * 2 + 1) * bw;

        for (cx = 0; cx < w / 2; cx++) {
            const int i = (cy * 2) * w + cx * 2;
            const int ci = cy * (w / 2) + cx;
            int aa;

            if (!b0[cx >> 2] && !b1[cx >> 2]) continue;
            aa = (s_a[i] + s_a[i + 1] + s_a[i + w] + s_a[i + w + 1]) >> 2;
            if (!aa) continue;
            /* 缓存里已经是 128 + (Cb_ui-128)*a/255，这里只加视频那一项的偏移 */
            cb[ci] = (unsigned char) clampi(s_uv[ci * 2 + 0] + scale255(cb[ci] - 128, 255 - aa));
            cr[ci] = (unsigned char) clampi(s_uv[ci * 2 + 1] + scale255(cr[ci] - 128, 255 - aa));
        }
    }

    /* 亮度一趟：只进有 UI 的 8 像素块，块内再逐像素跳掉全透明的 */
    for (yy = 0; yy < h; yy++) {
        const unsigned char *blk = s_blk + (size_t) yy * bw;

        for (bx = 0; bx < bw; bx++) {
            const int row = yy * w + bx * 8;

            if (!blk[bx]) continue;
            for (x = 0; x < 8; x++) {
                const int a = s_a[row + x];
                if (!a) continue;
                /* premultiplied over：UI 已含 alpha，视频乘 (255-a) */
                y[row + x] = (unsigned char) clampi(s_y[row + x] + scale255(y[row + x], 255 - a));
            }
        }
    }
}
