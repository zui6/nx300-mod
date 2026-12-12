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
 *   ui_overlay_prepare()   —— 需要时刷新（首次 / 有输入之后），内部会限频
 *   ui_overlay_blend()     —— 把缓存好的 UI 合到一帧 NV12 上
 *
 * ui_overlay_blend() 会直接改写传入的缓冲区，所以调用方必须先自己 memcpy
 * 一份，不能拿 daemon 正在读写的相机缓冲去合。
 */

/* 刷新间隔下限：两次抓屏之间至少隔这么久（毫秒），防止连续输入打爆 CPU */
#define UI_OVERLAY_MIN_INTERVAL_MS 150

/* UI 层是否已经有一份可用的缓存 */
int ui_overlay_valid(void);

/* 标记「UI 可能变了」，下一次 ui_overlay_prepare() 会重新抓一次。
 * 注入按键 / 触摸之后调用。 */
void ui_overlay_invalidate(void);

/* 按需刷新：无效、已过期、或距离上次刷新超过 min_interval_ms 时重新抓屏。
 * 返回 0 表示当前有一份可用缓存，非 0 表示没有。
 * 抓屏本身要几百毫秒，所以调用方应把它放在「这一帧本来就要多花时间」的位置。 */
int ui_overlay_prepare(int min_interval_ms);

/* 把 UI 合到 nv12（w*h*3/2 字节，Y 平面在前、UV 交错在后）上。
 * 没有可用缓存、或尺寸对不上时直接返回，不改缓冲区。 */
void ui_overlay_blend(unsigned char *nv12, int w, int h);

/* 释放缓存 */
void ui_overlay_release(void);

#endif
