/*
 * jpeg_nv12.c —— NV12 -> JPEG（直接喂 YCbCr 平面，无色彩转换）
 */

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jpeglib.h"
#include "jpeg_nv12.h"
#include "ui_overlay.h"

/* 复用的平面缓冲，避免每帧 malloc */
/* scale x scale 平均降采样：比直接抽点更平滑，噪点被平均掉后 JPEG 更小 */
static void downscale_avg_y(const unsigned char *src, int stride,
                            unsigned char *dst, int ow, int scale)
{
    int x, i, j, n = scale * scale;
    for (x = 0; x < ow; x++) {
        const unsigned char *p = src + (size_t) x * scale;
        unsigned int sum = 0;
        for (j = 0; j < scale; j++) {
            const unsigned char *row = p + (size_t) j * stride;
            for (i = 0; i < scale; i++) sum += row[i];
        }
        dst[x] = (unsigned char) (sum / n);
    }
}

static void downscale_avg_uv(const unsigned char *src, int stride,
                             unsigned char *dcb, unsigned char *dcr,
                             int cw, int scale)
{
    int x, i, j, n = scale * scale;
    for (x = 0; x < cw; x++) {
        const unsigned char *p = src + (size_t) x * scale * 2;
        unsigned int sb = 0, sr = 0;
        for (j = 0; j < scale; j++) {
            const unsigned char *row = p + (size_t) j * stride;
            for (i = 0; i < scale; i++) {
                sb += row[i * 2];
                sr += row[i * 2 + 1];
            }
        }
        dcb[x] = (unsigned char) (sb / n);
        dcr[x] = (unsigned char) (sr / n);
    }
}
static unsigned char s_lut_y[256];
static unsigned char s_lut_c[256];
static int s_lut_ready = 0;

static void init_lut(void)
{
    int i;
    for (i = 0; i < 256; i++) {
        int y = (i - 16) * 255 / 219;
        int c = (i - 16) * 255 / 224;
        s_lut_y[i] = (unsigned char) (y < 0 ? 0 : (y > 255 ? 255 : y));
        s_lut_c[i] = (unsigned char) (c < 0 ? 0 : (c > 255 ? 255 : c));
    }
    s_lut_ready = 1;
}

static unsigned char *s_yp = NULL;
static unsigned char *s_cbp = NULL;
static unsigned char *s_crp = NULL;
static size_t s_cap = 0;

struct nx_jpeg_err {
    struct jpeg_error_mgr pub;
    jmp_buf jb;
};

static void nx_error_exit(j_common_ptr cinfo)
{
    struct nx_jpeg_err *e = (struct nx_jpeg_err *) cinfo->err;
    char buf[JMSG_LENGTH_MAX];
    (*cinfo->err->format_message)(cinfo, buf);
    fprintf(stderr, "[libjpeg fatal] %s\n", buf);
    longjmp(e->jb, 1);
}

static void nx_output_message(j_common_ptr cinfo)
{
    char buf[JMSG_LENGTH_MAX];
    (*cinfo->err->format_message)(cinfo, buf);
    fprintf(stderr, "[libjpeg] %s\n", buf);
}

/* ---- 常驻压缩器 + 可复用输出缓冲 ----
 * 原来每帧 create/destroy 压缩器并 malloc/free 输出，固定开销很高。
 * 改成只建一次，之后每帧复用；输出写入内部缓冲（调用者不要再 free）。
 */
struct nx_dest {
    struct jpeg_destination_mgr pub;
    size_t len;
};

static struct jpeg_compress_struct s_cinfo;
static struct nx_jpeg_err s_jerr;
static struct nx_dest s_dst;
static unsigned char *s_out = NULL;
static size_t s_out_cap = 0;
static int s_cinfo_ready = 0;

static void nx_dst_init(j_compress_ptr c)
{
    (void) c;
    s_dst.pub.next_output_byte = s_out;
    s_dst.pub.free_in_buffer = s_out_cap;
}

static boolean nx_dst_empty(j_compress_ptr c)
{
    size_t used = s_out_cap;
    size_t ncap = s_out_cap ? s_out_cap * 2 : 65536;
    unsigned char *n = (unsigned char *) realloc(s_out, ncap);
    (void) c;
    if (n == NULL) return FALSE;
    s_out = n;
    s_out_cap = ncap;
    s_dst.pub.next_output_byte = s_out + used;
    s_dst.pub.free_in_buffer = ncap - used;
    return TRUE;
}

static void nx_dst_term(j_compress_ptr c)
{
    (void) c;
    s_dst.len = s_out_cap - s_dst.pub.free_in_buffer;
}

/* 把 NV12 源铺到内部平面：Y 按 scale 抽样（可选扩量程），UV 拆成 Cb / Cr */
static int fill_planes(const unsigned char *nv12, int width, int height,
                       int scale, int expand_range, int *ow, int *oh)
{
    int cw, ch, x, y;
    size_t need;
    const unsigned char *uv;

    if (!s_lut_ready) init_lut();
    if (scale < 1) scale = 1;

    *ow = (width / scale) & ~1;
    *oh = (height / scale) & ~15;
    if (*ow < 16 || *oh < 16) return -1;

    cw = *ow / 2;
    ch = *oh / 2;

    need = (size_t) *ow * *oh + 2u * (size_t) cw * ch;
    if (need > s_cap) {
        free(s_yp);
        s_yp = (unsigned char *) malloc(need);
        if (s_yp == NULL) { s_cap = 0; return -1; }
        s_cbp = s_yp + (size_t) *ow * *oh;
        s_crp = s_cbp + (size_t) cw * ch;
        s_cap = need;
    }

    /* Y 平面：按 scale 抽样 */
    for (y = 0; y < *oh; y++) {
        const unsigned char *src = nv12 + (size_t) (y * scale) * width;
        unsigned char *dst = s_yp + (size_t) y * *ow;
        if (expand_range) {
            if (scale == 1) {
                for (x = 0; x < *ow; x++) dst[x] = s_lut_y[src[x]];
            } else {
                for (x = 0; x < *ow; x++) dst[x] = s_lut_y[src[x * scale]];
            }
        } else if (scale == 1) {
            memcpy(dst, src, (size_t) *ow);
        } else {
            downscale_avg_y(src, width, dst, *ow, scale);
        }
    }

    /* 色度平面：从交错的 UV 里拆出 Cb / Cr */
    uv = nv12 + (size_t) width * height;
    for (y = 0; y < ch; y++) {
        const unsigned char *src = uv + (size_t) (y * scale) * width;
        unsigned char *dcb = s_cbp + (size_t) y * cw;
        unsigned char *dcr = s_crp + (size_t) y * cw;
        if (scale == 1) {
            for (x = 0; x < cw; x++) {
                size_t off = (size_t) x * 2;
                if (expand_range) {
                    dcb[x] = s_lut_c[src[off]];
                    dcr[x] = s_lut_c[src[off + 1]];
                } else {
                    dcb[x] = src[off];
                    dcr[x] = src[off + 1];
                }
            }
        } else if (expand_range) {
            for (x = 0; x < cw; x++) {
                size_t off = (size_t) (x * scale) * 2;
                dcb[x] = s_lut_c[src[off]];
                dcr[x] = s_lut_c[src[off + 1]];
            }
        } else {
            downscale_avg_uv(src, width, dcb, dcr, cw, scale);
        }
    }
    return 0;
}

/* 把铺好的平面编码成 JPEG。Y 直接从 y_src（行步长 y_stride）读，不再强制先拷进 s_yp；
 * 色度仍用 s_cbp/s_crp。输出在内部缓冲里，调用者不要 free。 */
static int encode_planes(const unsigned char *y_src, int y_stride,
                         int ow, int oh, int quality,
                         unsigned char **out, unsigned long *out_len)
{
    struct jpeg_compress_struct *cinfo = &s_cinfo;
    JSAMPROW yrows[16], cbrows[8], crrows[8];
    JSAMPARRAY planes[3];
    const int cw = ow / 2;
    int row;

    *out = NULL;
    *out_len = 0;

    /* 输出缓冲必须先有：libjpeg 写文件头（SOI）时是直接往 next_output_byte 写字节、
     * 写完才判断缓冲够不够，s_out 还是 NULL 的新进程会在这一字节上段错误。 */
    if (s_out_cap == 0) {
        s_out = (unsigned char *) malloc(65536);
        if (s_out == NULL) return -1;
        s_out_cap = 65536;
    }

    /* 每帧独立创建压缩器：常驻复用会在出错后残留状态，实测会导致请求挂死。 */
    s_cinfo.err = jpeg_std_error(&s_jerr.pub);
    s_jerr.pub.error_exit = nx_error_exit;
    s_jerr.pub.output_message = nx_output_message;
    jpeg_create_compress(&s_cinfo);
    s_cinfo_ready = 0;
    s_dst.pub.init_destination = nx_dst_init;
    s_dst.pub.empty_output_buffer = nx_dst_empty;
    s_dst.pub.term_destination = nx_dst_term;
    s_cinfo.dest = &s_dst.pub;

    if (setjmp(s_jerr.jb)) {
        jpeg_abort_compress(&s_cinfo);
        return -1;
    }

    s_dst.len = 0;

    cinfo->image_width = (JDIMENSION) ow;
    cinfo->image_height = (JDIMENSION) oh;
    cinfo->input_components = 3;
    cinfo->in_color_space = JCS_YCbCr;

    jpeg_set_defaults(cinfo);
    jpeg_set_quality(cinfo, quality, TRUE);

    cinfo->raw_data_in = TRUE;
    cinfo->dct_method = JDCT_IFAST;

    cinfo->comp_info[0].h_samp_factor = 2;
    cinfo->comp_info[0].v_samp_factor = 2;
    cinfo->comp_info[1].h_samp_factor = 1;
    cinfo->comp_info[1].v_samp_factor = 1;
    cinfo->comp_info[2].h_samp_factor = 1;
    cinfo->comp_info[2].v_samp_factor = 1;

    jpeg_start_compress(cinfo, TRUE);

    planes[0] = yrows;
    planes[1] = cbrows;
    planes[2] = crrows;

    for (row = 0; row + 16 <= oh; row += 16) {
        int i;
        for (i = 0; i < 16; i++) {
            yrows[i] = (JSAMPROW) (y_src + (size_t) (row + i) * (size_t) y_stride);
        }
        for (i = 0; i < 8; i++) {
            cbrows[i] = s_cbp + (size_t) (row / 2 + i) * cw;
            crrows[i] = s_crp + (size_t) (row / 2 + i) * cw;
        }
        jpeg_write_raw_data(cinfo, planes, 16);
    }

    jpeg_finish_compress(cinfo);

    *out = s_out;
    *out_len = s_dst.len;

    jpeg_destroy_compress(cinfo);

    return (s_dst.len > 0) ? 0 : -1;
}

/* 只拆 UV 平面（scale=1、不扩量程时 Y 直接由 encode_planes 从源 NV12 读，省一次 384KB 拷贝） */
static int fill_uv_only(const unsigned char *nv12, int width, int height,
                        int *ow, int *oh)
{
    int cw, ch, x, y;
    size_t need;
    const unsigned char *uv;

    *ow = width & ~1;
    *oh = height & ~15;
    if (*ow < 16 || *oh < 16) return -1;
    cw = *ow / 2;
    ch = *oh / 2;

    need = (size_t) *ow * *oh + 2u * (size_t) cw * ch;
    if (need > s_cap) {
        free(s_yp);
        s_yp = (unsigned char *) malloc(need);
        if (s_yp == NULL) { s_cap = 0; return -1; }
        s_cbp = s_yp + (size_t) *ow * *oh;
        s_crp = s_cbp + (size_t) cw * ch;
        s_cap = need;
    }

    uv = nv12 + (size_t) width * height;
    for (y = 0; y < ch; y++) {
        const unsigned char *src = uv + (size_t) y * width;
        unsigned char *dcb = s_cbp + (size_t) y * cw;
        unsigned char *dcr = s_crp + (size_t) y * cw;
        for (x = 0; x < cw; x++) {
            dcb[x] = src[x * 2];
            dcr[x] = src[x * 2 + 1];
        }
    }
    return 0;
}

int jpeg_nv12_encode(const unsigned char *nv12, int width, int height,
                     int quality, int scale, int expand_range,
                     unsigned char **out, unsigned long *out_len)
{
    int ow, oh;

    if (nv12 == NULL || out == NULL || out_len == NULL) return -1;
    if (scale == 1 && !expand_range) {
        if (fill_uv_only(nv12, width, height, &ow, &oh) != 0) return -1;
        return encode_planes(nv12, width, ow, oh, quality, out, out_len);
    }
    if (fill_planes(nv12, width, height, scale, expand_range, &ow, &oh) != 0) return -1;
    return encode_planes(s_yp, ow, ow, oh, quality, out, out_len);
}

/*
 * 带 UI 合成：平面铺好之后直接把 UI 层合进平面再编码，省掉一次整帧拷贝
 * （576 KB，每帧约 8 ms）。所以只支持 scale==1 —— 平面要和 UI 缓存同尺寸。
 */
int jpeg_nv12_encode_ui(const unsigned char *nv12, int width, int height,
                        int quality, int expand_range,
                        unsigned char **out, unsigned long *out_len)
{
    int ow, oh;

    if (nv12 == NULL || out == NULL || out_len == NULL) return -1;
    if (fill_planes(nv12, width, height, 1, expand_range, &ow, &oh) != 0) return -1;
    ui_overlay_blend_planar(s_yp, s_cbp, s_crp, ow, oh);
    return encode_planes(s_yp, ow, ow, oh, quality, out, out_len);
}

/* 只编码整幅 NV12 的一个矩形（UI 增量补丁）。 */
int jpeg_nv12_encode_rect(const unsigned char *nv12, int full_w, int full_h,
                          int x, int y, int rw, int rh, int quality,
                          unsigned char **out, unsigned long *out_len)
{
    int cw, ch, i, j;
    size_t need;
    const unsigned char *uv;

    if (nv12 == NULL || out == NULL || out_len == NULL) return -1;
    if (rw < 16 || rh < 16 || (rw & 15) || (rh & 15)) return -1;
    if (x < 0 || y < 0 || (x & 1) || (y & 1)) return -1;
    if (x + rw > full_w || y + rh > full_h) return -1;

    cw = rw / 2;
    ch = rh / 2;
    need = (size_t) rw * rh + 2u * (size_t) cw * ch;
    if (need > s_cap) {
        free(s_yp);
        s_yp = (unsigned char *) malloc(need);
        if (s_yp == NULL) { s_cap = 0; return -1; }
        s_cbp = s_yp + (size_t) rw * rh;
        s_crp = s_cbp + (size_t) cw * ch;
        s_cap = need;
    }

    uv = nv12 + (size_t) full_w * full_h;
    for (j = 0; j < ch; j++) {
        const unsigned char *src = uv + (size_t) (y / 2 + j) * full_w + x;
        unsigned char *dcb = s_cbp + (size_t) j * cw;
        unsigned char *dcr = s_crp + (size_t) j * cw;
        for (i = 0; i < cw; i++) {
            dcb[i] = src[i * 2];
            dcr[i] = src[i * 2 + 1];
        }
    }
    /* Y 直接从源 NV12 的行读，不再拷进 s_yp */
    return encode_planes(nv12 + (size_t) y * full_w + x, full_w,
                         rw, rh, quality, out, out_len);
}

/*
 * 把一张 8 位灰度图编成 JPEG。invert 非 0 时先取反（255 - v）。
 * 给 UI 层的 alpha 掩码用：网页要的是「把视频压暗多少」，也就是 255 - alpha。
 */
int jpeg_gray_encode(const unsigned char *gray, int width, int height, int quality,
                     int invert, unsigned char **out, unsigned long *out_len)
{
    struct jpeg_compress_struct *cinfo = &s_cinfo;
    JSAMPROW rowp[1];
    unsigned char *row = NULL;
    int y;

    if (gray == NULL || out == NULL || out_len == NULL) return -1;

    *out = NULL;
    *out_len = 0;

    if (s_out_cap == 0) {
        s_out = (unsigned char *) malloc(65536);
        if (s_out == NULL) return -1;
        s_out_cap = 65536;
    }

    row = (unsigned char *) malloc((size_t) width);
    if (row == NULL) return -1;

    s_cinfo.err = jpeg_std_error(&s_jerr.pub);
    s_jerr.pub.error_exit = nx_error_exit;
    s_jerr.pub.output_message = nx_output_message;
    jpeg_create_compress(&s_cinfo);
    s_dst.pub.init_destination = nx_dst_init;
    s_dst.pub.empty_output_buffer = nx_dst_empty;
    s_dst.pub.term_destination = nx_dst_term;
    s_cinfo.dest = &s_dst.pub;

    if (setjmp(s_jerr.jb)) {
        jpeg_abort_compress(&s_cinfo);
        free(row);
        return -1;
    }

    s_dst.len = 0;

    cinfo->image_width = (JDIMENSION) width;
    cinfo->image_height = (JDIMENSION) height;
    cinfo->input_components = 1;
    cinfo->in_color_space = JCS_GRAYSCALE;

    jpeg_set_defaults(cinfo);
    jpeg_set_quality(cinfo, quality, TRUE);
    cinfo->dct_method = JDCT_IFAST;

    jpeg_start_compress(cinfo, TRUE);

    for (y = 0; y < height; y++) {
        const unsigned char *src = gray + (size_t) y * width;

        if (invert) {
            int x;
            for (x = 0; x < width; x++) row[x] = (unsigned char) (255 - src[x]);
        } else {
            memcpy(row, src, (size_t) width);
        }
        rowp[0] = row;
        jpeg_write_scanlines(cinfo, rowp, 1);
    }

    jpeg_finish_compress(cinfo);

    *out = s_out;
    *out_len = s_dst.len;

    jpeg_destroy_compress(cinfo);
    free(row);

    return (s_dst.len > 0) ? 0 : -1;
}
