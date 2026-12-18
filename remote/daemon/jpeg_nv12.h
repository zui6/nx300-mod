#ifndef JPEG_NV12_H_INCLUDED
#define JPEG_NV12_H_INCLUDED

/*
 * 把 NV12 (YUV420 semi-planar) 直接编码成 JPEG。
 *
 * NV12 的 Y/Cb/Cr 布局和 JPEG 内部的 YCbCr 4:2:0 完全一致，
 * 所以这里不需要任何色彩空间转换，只是把平面拆开喂给 libjpeg。
 *
 * nv12    : width*height*3/2 字节，Y 平面在前，UV 交错在后
 * quality : 1..100
 * scale   : 1 = 原始尺寸, 2 = 半尺寸（宽高各除2）
 * out/len : 成功时指向内部复用的 JPEG 缓冲（下次编码会覆盖），调用方不要 free
 *
 * 返回 0 成功，非 0 失败。
 */
int jpeg_nv12_encode(const unsigned char *nv12, int width, int height,
                     int quality, int scale, int expand_range,
                     unsigned char **out, unsigned long *out_len);

/*
 * 同上，但先把 UI 层（ui_overlay 的缓存）合进平面再编码，省掉一次整帧拷贝。
 * 只支持原始尺寸（scale 固定为 1），因为 UI 缓存是按源分辨率存的。
 * 调用前要 ui_overlay_prepare() 过一次；没有可用缓存时合成就等于不做事。
 */
int jpeg_nv12_encode_ui(const unsigned char *nv12, int width, int height,
                        int quality, int expand_range,
                        unsigned char **out, unsigned long *out_len);

/*
 * 把一张 8 位灰度图编成 JPEG（invert 非 0 时取反），给 UI 层的 alpha 掩码用。
 * 输出在内部缓冲里，调用者不要 free。
 */
int jpeg_gray_encode(const unsigned char *gray, int width, int height, int quality,
                     int invert, unsigned char **out, unsigned long *out_len);

/*
 * 只编码整幅 NV12 里的一个矩形（给 UI 增量补丁用）。
 * x/y 必须偶数，rw/rh 必须是 16 的倍数；输出在内部缓冲里（下次编码会覆盖），
 * 调用者不要再 free。
 */
int jpeg_nv12_encode_rect(const unsigned char *nv12, int full_w, int full_h,
                          int x, int y, int rw, int rh, int quality,
                          unsigned char **out, unsigned long *out_len);

#endif
