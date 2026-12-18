#ifndef UI_OVERLAY_H_INCLUDED
#define UI_OVERLAY_H_INCLUDED

/*
 * UI 图层叠加。
 *
 * 相机 LCD 上看到的那一帧，是显示控制器把「视频层 + UI 层」合成好的成品。
 * 这里做的是同一件事的软件版：把 X11 的 UI 层按 premultiplied alpha 合到
 * 传感器画面上，结果应与原机屏幕逐像素一致。
 *
 * 用法：
 *   ui_overlay_prepare()        —— 需要时刷新（首次 / 有输入之后），内部会限频
 *   ui_overlay_blend_planar()   —— 把缓存好的 UI 合到平面 YCbCr 上
 *
 * 合到平面上而不是 NV12：JPEG 编码本来就要把 NV12 拆成平面，UI 直接合进
 * 那份平面里，就省掉一次整帧拷贝（576 KB，每帧 ~8 ms）。
 */

/* 刷新间隔下限：两次抓屏之间至少隔这么久（毫秒），防止连续输入打爆 CPU */
#define UI_OVERLAY_MIN_INTERVAL_MS 150

/* UI 层是否已经有一份可用的缓存 */
int ui_overlay_valid(void);

/* 标记「UI 可能变了」，下一次 ui_overlay_prepare() 会重新抓一次。
 * 注入按键 / 触摸之后调用。 */
void ui_overlay_invalidate(void);

/* UI 可能变了的次数（invalidate 时 +1）。网页轮询它决定要不要重取叠加图，
 * 这样按键后的菜单能及时出现，又不用每帧重发一遍静态的 UI。 */
unsigned long ui_overlay_version(void);

/* 把缓存当成 NV12（Y 平面在前、UV 交错在后）和 alpha 交出去，给「UI 层单独出图」用。
 * 缓存不可用时返回非 0。 */
int ui_overlay_get_nv12(unsigned char **nv12, unsigned char **alpha, int *w, int *h);

/* 按需刷新：无效、已过期、或距离上次刷新超过 min_interval_ms 时重新抓屏。
 * 返回 0 表示当前有一份可用缓存，非 0 表示没有。
 * 抓屏本身要几百毫秒，所以调用方应把它放在「这一帧本来就要多花时间」的位置。 */
int ui_overlay_prepare(int min_interval_ms);

/* 把 UI 合到平面 YCbCr 上：y 是 w*h 的亮度，cb / cr 各是 w*h/4 的色度，
 * 尺寸必须和缓存一致（也就是只能合到源分辨率的平面上）。
 * 没有可用缓存、或尺寸对不上时直接返回，不改缓冲区。 */
void ui_overlay_blend_planar(unsigned char *y, unsigned char *cb, unsigned char *cr,
                             int w, int h);

/* 释放缓存 */
void ui_overlay_release(void);

/* ---- 直接 framebuffer 增量模式（:8082 的 ui_poll 用） ----
 * 不走 X11 GetImage，直接读 UI 窗口内存（ui_fb.c）：16x16 块哈希找变化，
 * 只把变化块转进 Y/UV/alpha 缓存，并把变化块记到 pending 位图里给网页增量拉取。
 * 失败时自动退回上面的 X11 路径。 */
#define UI_OVERLAY_BLK          16
#define UI_OVERLAY_OUT_W        800
#define UI_OVERLAY_OUT_H        480
#define UI_OVERLAY_BLK_COLS     (UI_OVERLAY_OUT_W / UI_OVERLAY_BLK)   /* 50 */
#define UI_OVERLAY_BLK_ROWS     (UI_OVERLAY_OUT_H / UI_OVERLAY_BLK)   /* 30 */
#define UI_OVERLAY_BLK_COUNT    (UI_OVERLAY_BLK_COLS * UI_OVERLAY_BLK_ROWS) /* 1500 */
#define UI_OVERLAY_PENDING_BYTES ((UI_OVERLAY_BLK_COUNT + 7) / 8)     /* 188 */

/* framebuffer 是否可用（首次会尝试 mmap；不可用返回 0） */
int ui_overlay_fb_available(void);

/* 扫描一次：首次做整屏转换，之后只转换变化块。
 * 返回变化块数（>=0，首次整屏转换返回 0）或 -1（fb 不可用）。 */
int ui_overlay_fb_scan(void);

/* 每次扫描（或整屏转换）后递增的序号，网页拿它判断有没有漏帧 */
unsigned long ui_overlay_fb_seq(void);

/* 自上次 clear 以来变化过的输出块位图（50x30，位序号 = y*50+x） */
const unsigned char *ui_overlay_fb_pending(void);
void ui_overlay_fb_pending_clear(void);

#endif
