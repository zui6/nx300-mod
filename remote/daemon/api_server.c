#include "api_server.h"
#include "command.h"
#include "input.h"
#include "jpeg_nv12.h"
#include "lcd.h"
#include "led.h"
#include "liveview.h"
#include "screen_jpeg.h"
#include "params.h"
#include "fields.h"
#include "names.h"
#include "mongoose.h"
#include "network.h"
#include "nx_model.h"
#include "osd.h"
#include "shutter.h"
#include "status.h"
#include "ui_overlay.h"
#include "util.h"

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

static const char *s_http_port = "80";
static struct mg_serve_http_opts s_http_server_opts;

void send_200(struct mg_connection *nc)
{
    mg_printf(nc, "%s", "HTTP/1.1 200 OK\r\n"
                        "Access-Control-Allow-Origin: *\r\n"
                        "Access-Control-Allow-Headers: X-Requested-With\r\n"
                        "Content-Length: 0\r\n\r\n");
}

void send_404(struct mg_connection *nc)
{
    mg_printf(nc, "%s", "HTTP/1.1 404 Not Found\r\n"
                        "Content-Length: 3\r\n\r\n"
                        "404");
}

void send_500(struct mg_connection *nc)
{
    mg_printf(nc, "%s", "HTTP/1.1 500 Internal Server Error\r\n"
                        "Content-Length: 3\r\n\r\n"
                        "500");
}

static void handle_camera_api(struct mg_connection *nc,
                              struct http_message *hm,
                              struct mg_str *func)
{
    if (mg_vcmp(func, "info") == 0) {
        mg_printf(nc, "HTTP/1.1 200 OK\r\n"
                      "Access-Control-Allow-Origin: *\r\n"
                      "Access-Control-Allow-Headers: X-Requested-With\r\n"
                      "Transfer-Encoding: chunked\r\n"
                      "Content-Type: application/json; charset=utf-8\r\n\r\n");
        mg_printf_http_chunk(nc, "{\"model\":\"%s\","
                                  "\"fw_ver\":\"%s\","
                                  "\"mac_address\":\"%s\"}",
                             get_nx_model_name(),
                             get_nx_model_version(),
                             get_mac_address());
        mg_send_http_chunk(nc, "", 0);
    } else if (mg_vcmp(func, "status") == 0) {
        char json_cameras[1024];
        int json_size = network_get_discovered_cameras(
                            json_cameras, sizeof(json_cameras));
        if (json_size == -1) {
            snprintf(json_cameras, sizeof(json_cameras), "[]");
        }
        mg_printf(nc, "HTTP/1.1 200 OK\r\n"
                      "Access-Control-Allow-Origin: *\r\n"
                      "Access-Control-Allow-Headers: X-Requested-With\r\n"
                      "Transfer-Encoding: chunked\r\n"
                      "Content-Type: application/json; charset=utf-8\r\n\r\n");
        mg_printf_http_chunk(nc,
                             "{\"battery_charging\":%s,"
                             "\"battery_percent\":%d,"
                             "\"battery_level\":%d,"
                             "\"drive\":\"%s\","
                             "\"mode\":\"%s\","
                             "\"hevc\":\"%s\","
                             "\"cameras\":%s}",
                             is_battery_charging() ? "true" : "false",
                             get_battery_percent(),
                             get_battery_level(),
                             get_dial_drive_string(),
                             get_dial_mode_string(),
                             get_hevc_state_string(),
                             json_cameras);
        mg_send_http_chunk(nc, "", 0);
    } else {
        send_404(nc);
    }
}

static void handle_lcd_api(struct mg_connection *nc,
                           struct http_message *hm,
                           struct mg_str *func)
{
    if (mg_vcmp(func, "on") == 0) {
        lcd_set_state(LCD_ON);
        send_200(nc);
    } else if (mg_vcmp(func, "off") == 0) {
        lcd_set_state(LCD_OFF);
        send_200(nc);
    } else if (mg_vcmp(func, "video") == 0) {
        lcd_set_state(LCD_VIDEO);
        send_200(nc);
    } else {
        send_404(nc);
    }
}

static void handle_led_api(struct mg_connection *nc,
                           struct http_message *hm,
                           struct mg_str *func)
{
    if (mg_vcmp(func, "on") == 0) {
        led_set(true);
        send_200(nc);
    } else if (mg_vcmp(func, "off") == 0) {
        led_set(false);
        send_200(nc);
    } else {
        send_404(nc);
    }
}

static void handle_shutter_api(struct mg_connection *nc,
                               struct http_message *hm,
                               struct mg_str *func)
{
    if (mg_vcmp(func, "normal") == 0) {
        shutter_set_silent(false);
        send_200(nc);
    } else if (mg_vcmp(func, "silent") == 0) {
        shutter_set_silent(true);
        send_200(nc);
    } else {
        send_404(nc);
    }
}

static int query_int(struct http_message *hm, const char *name, int defval)
{
    const char *p = hm->query_string.p;
    int len = (int) hm->query_string.len;
    int nlen = (int) strlen(name);
    int i;

    for (i = 0; i + nlen < len; i++) {
        if ((i == 0 || p[i - 1] == '&') &&
            memcmp(p + i, name, nlen) == 0 && p[i + nlen] == '=') {
            return atoi(p + i + nlen + 1);
        }
    }
    return defval;
}

static int query_ulong(struct http_message *hm, const char *name, unsigned long *out)
{
    const char *p = hm->query_string.p;
    int len = (int) hm->query_string.len;
    int nlen = (int) strlen(name);
    int i;

    for (i = 0; i + nlen < len; i++) {
        if ((i == 0 || p[i - 1] == '&') &&
            memcmp(p + i, name, nlen) == 0 && p[i + nlen] == '=') {
            char tmp[32];
            int j = 0;
            const char *v = p + i + nlen + 1;
            while (v + j < p + len && v[j] != '&' && j < (int) sizeof(tmp) - 1) {
                tmp[j] = v[j];
                j++;
            }
            tmp[j] = '\0';
            if (j == 0) return 0;
            *out = strtoul(tmp, NULL, 10);
            return 1;
        }
    }
    return 0;
}
/*
 * UI 层单独出图（网页叠加用）。UI 是静态的，不该每帧重发一遍——
 * 带 UI 的帧 49 KB、纯视频 31 KB，帧率就是被这点字节数除下来的。
 *   ui_ver   只回版本号（文本），网页轮询它，变了才重取
 *   ui_pair  预乘 UI 的 JPEG + 无损 PackBits alpha，一次抓屏、一次响应
 *   ui_rgb   预乘的 UI（叠在黑底上），JPEG（单图调试用）
 *   ui_mask  255 - alpha 的灰度图，JPEG（旧路径/调试用）
 * 配合 CSS：mask 用 mix-blend-mode:multiply 把视频压暗，rgb 用 plus-lighter 叠上去，
 * 结果和服务端合成逐像素一致。
 */
static void send_ui_version(struct mg_connection *nc)
{
    char body[32];
    int n = snprintf(body, sizeof(body), "%lu", ui_overlay_version());

    mg_printf(nc, "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n"
                  "Cache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\n"
                  "Content-Length: %d\r\n\r\n%s", n, body);
}

static void send_ui_overlay(struct mg_connection *nc, struct http_message *hm, int want_mask)
{
    unsigned char *nv12 = NULL, *alpha = NULL;
    unsigned char *buf = NULL;
    unsigned long len = 0;
    int w = 0, h = 0, q, rc;

    ui_overlay_prepare(query_int(hm, "ui_ms", 2000));
    if (ui_overlay_get_nv12(&nv12, &alpha, &w, &h) != 0) {
        mg_printf(nc, "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\n\r\n");
        return;
    }

    q = query_int(hm, "q", 70);
    if (q < 10) q = 10;
    if (q > 95) q = 95;

    if (want_mask) {
        rc = jpeg_gray_encode(alpha, w, h, q, 1, &buf, &len);
    } else {
        rc = jpeg_nv12_encode(nv12, w, h, q, 1, 0, &buf, &len);
    }
    if (rc != 0 || buf == NULL) {
        mg_printf(nc, "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n\r\n");
        return;
    }

    mg_printf(nc, "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\n"
                  "Cache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\n"
                  "Content-Length: %d\r\n\r\n", (int) len);
    mg_send(nc, buf, (int) len);
}

/* PackBits: 0..127 = literal run (value+1), 128..255 = repeated run ((value&127)+1).
 * Alpha is mostly long runs of 0/255, so this is both lossless and much cheaper
 * than asking libjpeg to encode a second full-screen image. */
static unsigned long ui_alpha_rle_size(const unsigned char *a, size_t n)
{
    size_t i = 0;
    unsigned long out = 0;
    while (i < n) {
        size_t run = 1;
        while (i + run < n && run < 128 && a[i + run] == a[i]) run++;
        if (run >= 3) {
            out += 2;
            i += run;
        } else {
            size_t start = i;
            i += run;
            while (i < n && i - start < 128) {
                run = 1;
                while (i + run < n && run < 128 && a[i + run] == a[i]) run++;
                if (run >= 3) break;
                i += run;
            }
            out += 1 + (unsigned long) (i - start);
        }
    }
    return out;
}

static unsigned long ui_alpha_rle_encode(const unsigned char *a, size_t n,
                                         unsigned char *dst)
{
    size_t i = 0;
    unsigned char *p = dst;
    while (i < n) {
        size_t run = 1;
        while (i + run < n && run < 128 && a[i + run] == a[i]) run++;
        if (run >= 3) {
            *p++ = (unsigned char) (128 + run - 1);
            *p++ = a[i];
            i += run;
        } else {
            size_t start = i;
            i += run;
            while (i < n && i - start < 128) {
                run = 1;
                while (i + run < n && run < 128 && a[i + run] == a[i]) run++;
                if (run >= 3) break;
                i += run;
            }
            *p++ = (unsigned char) (i - start - 1);
            memcpy(p, a + start, i - start);
            p += i - start;
        }
    }
    return (unsigned long) (p - dst);
}

static void put_u16le(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char) v;
    p[1] = (unsigned char) (v >> 8);
}

static void put_u32le(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char) v;
    p[1] = (unsigned char) (v >> 8);
    p[2] = (unsigned char) (v >> 16);
    p[3] = (unsigned char) (v >> 24);
}

/* One request, one capture, one network round trip. Header:
 * "NXP1" | jpeg_len:u32le | alpha_rle_len:u32le | width:u16le | height:u16le
 * followed by the RGB JPEG and the lossless PackBits alpha plane. */
static void send_ui_pair(struct mg_connection *nc, struct http_message *hm)
{
    unsigned char *nv12 = NULL, *alpha = NULL, *rle = NULL;
    unsigned char header[16];
    unsigned char *jpeg = NULL;
    unsigned long jpeg_len = 0, rle_len;
    int w = 0, h = 0, q, rc;

    if (query_int(hm, "refresh", 0)) ui_overlay_invalidate();
    ui_overlay_prepare(query_int(hm, "ui_ms", 2000));
    if (ui_overlay_get_nv12(&nv12, &alpha, &w, &h) != 0) {
        mg_printf(nc, "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\n\r\n");
        return;
    }
    q = query_int(hm, "q", 80);
    if (q < 10) q = 10;
    if (q > 95) q = 95;
    rc = jpeg_nv12_encode(nv12, w, h, q, 1, 0, &jpeg, &jpeg_len);
    if (rc != 0 || jpeg == NULL) {
        mg_printf(nc, "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n\r\n");
        return;
    }

    rle_len = ui_alpha_rle_size(alpha, (size_t) w * h);
    rle = (unsigned char *) malloc(rle_len);
    if (rle == NULL) {
        mg_printf(nc, "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n\r\n");
        return;
    }
    rle_len = ui_alpha_rle_encode(alpha, (size_t) w * h, rle);

    memcpy(header, "NXP1", 4);
    put_u32le(header + 4, jpeg_len);
    put_u32le(header + 8, rle_len);
    put_u16le(header + 12, (unsigned) w);
    put_u16le(header + 14, (unsigned) h);

    mg_printf(nc, "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
                  "Cache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\n"
                  "Content-Length: %lu\r\n\r\n",
              (unsigned long) (sizeof(header) + jpeg_len + rle_len));
    mg_send(nc, header, sizeof(header));
    mg_send(nc, jpeg, (int) jpeg_len);
    mg_send(nc, rle, (int) rle_len);
    free(rle);
}

/* ---- 增量 UI 补丁协议（NXP2） ----
 * 响应头 16 字节：
 *   "NXP2" | seq:u32le | flags:u32le(bit0=full) | nrects:u16le | rsv:u16le
 * 每个矩形 16 字节头 + JPEG + PackBits alpha（逐行，解码仍按 w*h 顺序展开）：
 *   x:u16le | y:u16le | w:u16le | h:u16le | jpeg_len:u32le | alpha_len:u32le
 * nrects==0 表示自客户端 seq 以来没有变化（只回 16 字节头）。 */

struct ui_patch_rect {
    int x, y, w, h;
};

static unsigned long rle_row_size(const unsigned char *p, int n)
{
    int i = 0;
    unsigned long out = 0;

    while (i < n) {
        int run = 1;
        while (i + run < n && run < 128 && p[i + run] == p[i]) run++;
        if (run >= 3) {
            out += 2;
            i += run;
        } else {
            int start = i;
            i += run;
            while (i < n && i - start < 128) {
                run = 1;
                while (i + run < n && run < 128 && p[i + run] == p[i]) run++;
                if (run >= 3) break;
                i += run;
            }
            out += 1 + (unsigned long) (i - start);
        }
    }
    return out;
}

static unsigned char *rle_row_encode(const unsigned char *p, int n, unsigned char *dst)
{
    int i = 0;

    while (i < n) {
        int run = 1;
        while (i + run < n && run < 128 && p[i + run] == p[i]) run++;
        if (run >= 3) {
            *dst++ = (unsigned char) (128 + run - 1);
            *dst++ = p[i];
            i += run;
        } else {
            int start = i;
            i += run;
            while (i < n && i - start < 128) {
                run = 1;
                while (i + run < n && run < 128 && p[i + run] == p[i]) run++;
                if (run >= 3) break;
                i += run;
            }
            *dst++ = (unsigned char) (i - start - 1);
            memcpy(dst, p + start, (size_t) (i - start));
            dst += i - start;
        }
    }
    return dst;
}

static unsigned long alpha_rect_rle_size(const unsigned char *a, int full_w,
                                         int x, int y, int w, int h)
{
    unsigned long out = 0;
    int j;

    for (j = 0; j < h; j++) {
        out += rle_row_size(a + (size_t) (y + j) * full_w + x, w);
    }
    return out;
}

static unsigned long alpha_rect_rle_encode(const unsigned char *a, int full_w,
                                           int x, int y, int w, int h,
                                           unsigned char *dst)
{
    unsigned char *p = dst;
    int j;

    for (j = 0; j < h; j++) {
        p = rle_row_encode(a + (size_t) (y + j) * full_w + x, w, p);
    }
    return (unsigned long) (p - dst);
}

static int buf_reserve(unsigned char **buf, size_t *cap, size_t need)
{
    size_t ncap;
    unsigned char *n;

    if (need <= *cap) return 0;
    ncap = *cap ? *cap : 4096;
    while (ncap < need) ncap *= 2;
    n = (unsigned char *) realloc(*buf, ncap);
    if (n == NULL) return -1;
    *buf = n;
    *cap = ncap;
    return 0;
}

/* 把 pending 位图合并成矩形列表；变化面积过大或矩形过多时退回整屏 */
static int ui_coalesce_pending(const unsigned char *bits,
                               struct ui_patch_rect *out, int max)
{
    struct run { int x0, x1, y0, y1; } runs[160];
    int nruns = 0, changed = 0, i, y, x;

    for (i = 0; i < UI_OVERLAY_BLK_COUNT; i++) {
        if (bits[i >> 3] & (1u << (i & 7))) changed++;
    }
    if (changed == 0) return 0;
    if (changed * 2 >= UI_OVERLAY_BLK_COUNT) {
        out[0].x = 0; out[0].y = 0;
        out[0].w = UI_OVERLAY_OUT_W; out[0].h = UI_OVERLAY_OUT_H;
        return 1;
    }

    for (y = 0; y < UI_OVERLAY_BLK_ROWS; y++) {
        x = 0;
        while (x < UI_OVERLAY_BLK_COLS) {
            int x0, x1, k, merged = 0;

            while (x < UI_OVERLAY_BLK_COLS) {
                const int idx = y * UI_OVERLAY_BLK_COLS + x;
                if (bits[idx >> 3] & (1u << (idx & 7))) break;
                x++;
            }
            if (x >= UI_OVERLAY_BLK_COLS) break;
            x0 = x;
            while (x < UI_OVERLAY_BLK_COLS) {
                const int idx = y * UI_OVERLAY_BLK_COLS + x;
                if (!(bits[idx >> 3] & (1u << (idx & 7)))) break;
                x++;
            }
            x1 = x;
            for (k = 0; k < nruns; k++) {
                if (runs[k].y1 == y - 1 && runs[k].x0 == x0 && runs[k].x1 == x1) {
                    runs[k].y1 = y;
                    merged = 1;
                    break;
                }
            }
            if (!merged && nruns < (int) (sizeof(runs) / sizeof(runs[0]))) {
                runs[nruns].x0 = x0;
                runs[nruns].x1 = x1;
                runs[nruns].y0 = y;
                runs[nruns].y1 = y;
                nruns++;
            }
        }
    }

    if (nruns > max) {
        out[0].x = 0; out[0].y = 0;
        out[0].w = UI_OVERLAY_OUT_W; out[0].h = UI_OVERLAY_OUT_H;
        return 1;
    }
    for (i = 0; i < nruns; i++) {
        out[i].x = runs[i].x0 * UI_OVERLAY_BLK;
        out[i].y = runs[i].y0 * UI_OVERLAY_BLK;
        out[i].w = (runs[i].x1 - runs[i].x0) * UI_OVERLAY_BLK;
        out[i].h = (runs[i].y1 - runs[i].y0 + 1) * UI_OVERLAY_BLK;
    }
    return nruns;
}

/* 把选定的矩形编码成一帧 NXP2。nrects 为 0 时只回 16 字节空头（保活/无变化）。 */
static int ui_encode_frame(const unsigned char *nv12, const unsigned char *alpha,
                           int w, int h, const struct ui_patch_rect *rects, int nrects,
                           unsigned long seq, int full, int q,
                           unsigned char **out, size_t *out_len)
{
    unsigned char *buf = NULL;
    size_t cap = 0, len = 0;
    unsigned char hdr[16];
    int i;

    memcpy(hdr, "NXP2", 4);
    put_u32le(hdr + 4, seq);
    put_u32le(hdr + 8, full ? 1u : 0u);
    put_u16le(hdr + 12, (unsigned) nrects);
    put_u16le(hdr + 14, 0);
    if (buf_reserve(&buf, &cap, sizeof(hdr)) != 0) return -1;
    memcpy(buf, hdr, sizeof(hdr));
    len = sizeof(hdr);

    for (i = 0; i < nrects; i++) {
        const struct ui_patch_rect *r = &rects[i];
        unsigned char *jpeg = NULL, *a_buf;
        unsigned long jpeg_len = 0, a_len, a_cap;

        if (jpeg_nv12_encode_rect(nv12, w, h, r->x, r->y, r->w, r->h, q,
                                  &jpeg, &jpeg_len) != 0 || jpeg == NULL) {
            free(buf);
            return -1;
        }
        a_cap = alpha_rect_rle_size(alpha, w, r->x, r->y, r->w, r->h);
        a_buf = (unsigned char *) malloc(a_cap + 16);
        if (a_buf == NULL) { free(buf); return -1; }
        a_len = alpha_rect_rle_encode(alpha, w, r->x, r->y, r->w, r->h, a_buf);
        if (buf_reserve(&buf, &cap, len + 16 + (size_t) jpeg_len + (size_t) a_len) != 0) {
            free(a_buf);
            free(buf);
            return -1;
        }
        put_u16le(buf + len, (unsigned) r->x);
        put_u16le(buf + len + 2, (unsigned) r->y);
        put_u16le(buf + len + 4, (unsigned) r->w);
        put_u16le(buf + len + 6, (unsigned) r->h);
        put_u32le(buf + len + 8, jpeg_len);
        put_u32le(buf + len + 12, a_len);
        len += 16;
        memcpy(buf + len, jpeg, (size_t) jpeg_len);
        len += (size_t) jpeg_len;
        memcpy(buf + len, a_buf, (size_t) a_len);
        len += (size_t) a_len;
        free(a_buf);
    }
    *out = buf;
    *out_len = len;
    return 0;
}

static void send_ui_poll(struct mg_connection *nc, struct http_message *hm)
{
    unsigned char *nv12 = NULL, *alpha = NULL, *out = NULL;
    size_t out_len = 0;
    int w = 0, h = 0, q, i, nrects = 0, full = 0;
    unsigned long seq_req = 0, seq_now;
    struct ui_patch_rect rects[33];

    if (!ui_overlay_fb_available()) {
        mg_printf(nc, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n");
        return;
    }
    ui_overlay_fb_scan();
    if (ui_overlay_get_nv12(&nv12, &alpha, &w, &h) != 0) {
        mg_printf(nc, "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\n\r\n");
        return;
    }
    q = query_int(hm, "q", 80);
    if (q < 10) q = 10;
    if (q > 95) q = 95;

    seq_now = ui_overlay_fb_seq();
    if (!query_ulong(hm, "seq", &seq_req) || seq_req == 0xFFFFFFFFUL) {
        full = 1;
    } else {
        const unsigned char *bits = ui_overlay_fb_pending();
        int any = 0;

        for (i = 0; i < UI_OVERLAY_PENDING_BYTES; i++) {
            if (bits[i]) { any = 1; break; }
        }
        if (any) {
            nrects = ui_coalesce_pending(bits, rects, 32);
            if (nrects <= 0) full = 1;
        } else if (seq_req != seq_now) {
            full = 1;
        }
    }
    if (full) {
        rects[0].x = 0; rects[0].y = 0;
        rects[0].w = w; rects[0].h = h;
        nrects = 1;
    }

    if (ui_encode_frame(nv12, alpha, w, h, rects, nrects, seq_now, full, q,
                        &out, &out_len) != 0) {
        mg_printf(nc, "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n\r\n");
        return;
    }
    if (full || nrects > 0) ui_overlay_fb_pending_clear();
    mg_printf(nc, "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
                  "Cache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\n"
                  "Content-Length: %lu\r\n\r\n", (unsigned long) out_len);
    mg_send(nc, out, (int) out_len);
    free(out);
}

/* ---- 长连接增量推流：/api/v1/liveview/ui_stream ----
 * 与 ui_poll 同一种 NXP2 帧，但只建一次连接，daemon 扫到变化就推。
 * 省掉每次轮询的 HTTP 往返（相机负载高时一次小请求也要 60~100ms）。
 * 连接建立后先推一帧整屏快照；平时空闲 120ms 扫一次，输入后 35ms 扫一次
 *（网页输入后调 /ui_boost 打开 2.5 秒的加速窗口）。没有变化时每 1 秒
 * 发一个 16 字节空帧保活。 */
static struct mg_connection *s_ui_stream_nc = NULL;
static long long s_ui_stream_next_ms = 0;
static long long s_ui_stream_last_ms = 0;
static long long s_ui_boost_until = 0;
static int s_ui_stream_initial = 0;
#define UI_STREAM_IDLE_MS  150
#define UI_STREAM_BOOST_MS 60
#define UI_STREAM_BOOST_WINDOW_MS 2500

static void ui_stream_start(struct mg_connection *nc)
{
    if (s_ui_stream_nc != NULL && s_ui_stream_nc != nc) {
        s_ui_stream_nc->flags |= MG_F_CLOSE_IMMEDIATELY;
    }
    s_ui_stream_nc = nc;
    s_ui_stream_initial = 1;
    s_ui_stream_next_ms = 0;
    mg_printf(nc, "HTTP/1.1 200 OK\r\n"
                  "Content-Type: application/octet-stream\r\n"
                  "Cache-Control: no-store\r\n"
                  "Access-Control-Allow-Origin: *\r\n"
                  "Transfer-Encoding: chunked\r\n\r\n");
}

static void ui_stream_send_empty(struct mg_connection *nc)
{
    unsigned char hdr[16];

    memcpy(hdr, "NXP2", 4);
    put_u32le(hdr + 4, ui_overlay_fb_seq());
    put_u32le(hdr + 8, 0);
    put_u16le(hdr + 12, 0);
    put_u16le(hdr + 14, 0);
    mg_send_http_chunk(nc, (const char *) hdr, sizeof(hdr));
}

static void ui_stream_poll(struct mg_connection *nc)
{
    const long long now = get_current_time();
    unsigned char *nv12 = NULL, *alpha = NULL, *out = NULL;
    size_t out_len = 0;
    int w = 0, h = 0, q = 80;

    if (s_ui_stream_next_ms != 0 && now < s_ui_stream_next_ms) return;
    s_ui_stream_next_ms = now + ((now < s_ui_boost_until)
                                 ? UI_STREAM_BOOST_MS : UI_STREAM_IDLE_MS);

    if (!ui_overlay_fb_available()) {
        nc->flags |= MG_F_CLOSE_IMMEDIATELY;
        return;
    }

    if (s_ui_stream_initial) {
        if (ui_overlay_fb_scan() < 0) { nc->flags |= MG_F_CLOSE_IMMEDIATELY; return; }
        if (ui_overlay_get_nv12(&nv12, &alpha, &w, &h) != 0) return;
        {
            struct ui_patch_rect r;
            r.x = 0; r.y = 0; r.w = w; r.h = h;
            if (ui_encode_frame(nv12, alpha, w, h, &r, 1,
                                ui_overlay_fb_seq(), 1, q, &out, &out_len) == 0) {
                mg_send_http_chunk(nc, (const char *) out, (int) out_len);
                free(out);
                ui_overlay_fb_pending_clear();
                s_ui_stream_initial = 0;
                s_ui_stream_last_ms = now;
            }
        }
        return;
    }

    /* 发送缓冲积压时不扫也不发，等客户端消费后再追最新状态 */
    if (nc->send_mbuf.len >= 96 * 1024) return;

    {
        const int n = ui_overlay_fb_scan();
        if (n > 0) {
            struct ui_patch_rect rects[33];
            const unsigned char *bits = ui_overlay_fb_pending();
            const int nr = ui_coalesce_pending(bits, rects, 32);
            if (nr > 0 && ui_overlay_get_nv12(&nv12, &alpha, &w, &h) == 0) {
                const int isfull = (nr == 1 && rects[0].x == 0 && rects[0].y == 0 &&
                                    rects[0].w == w && rects[0].h == h);
                if (ui_encode_frame(nv12, alpha, w, h, rects, nr,
                                    ui_overlay_fb_seq(), isfull, q, &out, &out_len) == 0) {
                    mg_send_http_chunk(nc, (const char *) out, (int) out_len);
                    free(out);
                    ui_overlay_fb_pending_clear();
                    s_ui_stream_last_ms = now;
                }
            }
        } else if (n == 0 && now - s_ui_stream_last_ms >= 1000) {
            ui_stream_send_empty(nc);
            s_ui_stream_last_ms = now;
        }
    }
}

static void handle_liveview_api(struct mg_connection *nc,
                                struct http_message *hm,
                                struct mg_str *func)
{
    if (mg_vcmp(func, "get") == 0) {
        liveview_http_send(nc, hm, false);
    } else if (mg_vcmp(func, "get_low") == 0) {
        liveview_http_send(nc, hm, true);
    } else if (mg_vcmp(func, "jpeg") == 0) {
        int q = query_int(hm, "q", 70);
        int scale = query_int(hm, "scale", 1);
        if (q < 10) q = 10;
        if (q > 95) q = 95;
        if (scale < 1) scale = 1;
        if (scale > 4) scale = 4;
        /* ui=1：把相机 UI 层合到画面上，和原机屏幕一致 */
        liveview_http_send_jpeg(nc, q, scale, query_int(hm, "rng", 0),
                                query_int(hm, "ui", 0),
                                query_int(hm, "ui_ms", 150));
    } else if (mg_vcmp(func, "uijpeg") == 0) {
        int q = query_int(hm, "q", 70);
        int scale = query_int(hm, "scale", 1);
        if (q < 10) q = 10;
        if (q > 95) q = 95;
        if (scale < 1) scale = 1;
        if (scale > 4) scale = 4;
        if (query_int(hm, "refresh", 0)) ui_overlay_invalidate();
        liveview_http_send_jpeg(nc, q, scale, query_int(hm, "rng", 0), 1,
                                query_int(hm, "ui_ms", 150));
    } else if (mg_vcmp(func, "raw") == 0) {
        int scale = query_int(hm, "scale", 3);
        liveview_http_send_raw(nc, scale);
    } else if (mg_vcmp(func, "ui_ver") == 0) {
        send_ui_version(nc);
    } else if (mg_vcmp(func, "ui_rgb") == 0) {
        send_ui_overlay(nc, hm, 0);
    } else if (mg_vcmp(func, "ui_mask") == 0) {
        send_ui_overlay(nc, hm, 1);
    } else if (mg_vcmp(func, "ui_pair") == 0) {
        send_ui_pair(nc, hm);
    } else if (mg_vcmp(func, "ui_poll") == 0) {
        send_ui_poll(nc, hm);
    } else if (mg_vcmp(func, "ui_stream") == 0) {
        ui_stream_start(nc);
    } else if (mg_vcmp(func, "ui_boost") == 0) {
        s_ui_boost_until = get_current_time() + UI_STREAM_BOOST_WINDOW_MS;
        send_200(nc);
    } else {
        /* 未知接口必须回包，否则客户端会一直等（mongoose 单线程，会拖死其它请求） */
        mg_printf(nc, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n");
    }
}
static void handle_osd_api(struct mg_connection *nc,
                           struct http_message *hm,
                           struct mg_str *func)
{
    if (mg_ncasecmp(func->p, "get", 3) == 0) {
        osd_http_send(nc, hm);
    } else if (mg_ncasecmp(func->p, "snap", 4) == 0) {
        /* 按需抓一张屏幕（含 OSD 按钮位置），用于预览界面叠加。
         * 抓屏约 0.6s，会阻塞 daemon，所以只在客户端显式请求时调用。 */
        unsigned char *buf = NULL;
        unsigned long len = 0;
        if (screen_capture_jpeg(60, 2, &buf, &len) == 0 && buf != NULL && len > 0) {
            mg_printf(nc, "HTTP/1.1 200 OK\r\nX-NX-Rebuilt: 1\r\n"
                          "Content-Type: image/jpeg\r\n"
                          "Access-Control-Allow-Origin: *\r\n"
                          "Content-Length: %lu\r\n\r\n", len);
            mg_send(nc, buf, (int) len);
            free(buf);
        } else {
            if (buf != NULL) free(buf);
            mg_printf(nc, "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\n\r\n");
        }
    }
}

static void handle_input_api(struct mg_connection *nc,
                             struct http_message *hm,
                             struct mg_str *func)
{
    static const struct mg_str inject_prefix = MG_MK_STR("inject?");
    struct mg_str command_start;
    char command[128];
    char *p;

    if (mg_ncasecmp(func->p, "inject?", 7) == 0) {
        command_start.p = func->p + inject_prefix.len;
        command_start.len = func->len - inject_prefix.len;
        p = strstr(command_start.p, " ");
        strncpy(command, command_start.p, p - command_start.p);
        command[p - command_start.p] = '\0';
        p = strstr(command, "=");
        if (p != NULL) {
            *p = ' ';
        }
        p = strstr(command, "-");
        if (p != NULL) {
            *p = ' ';
        }
        print_log("command = %s", command);
        input_inject(command);
        /* 按键之后相机 UI 会变，标记一下，下一帧取景会重新抓 UI 层 */
        ui_overlay_invalidate();

        send_200(nc);
    } else if (mg_vcmp(func, "inject_keep_alive") == 0) {
        input_inject_keep_alive();
        send_200(nc);
    } else if (mg_ncasecmp(func->p, "touch?", 6) == 0) {
        /* 触摸点击：移动 + 按下 + 抬起，相机 UI 会当成手指触摸，
         * 在全屏取景下就是"点这里对焦"。 */
        char xbuf[16], ybuf[16], cmd[64];
        int x = 0, y = 0;

        if (mg_get_http_var(&hm->query_string, "x", xbuf, sizeof(xbuf)) > 0)
            x = atoi(xbuf);
        if (mg_get_http_var(&hm->query_string, "y", ybuf, sizeof(ybuf)) > 0)
            y = atoi(ybuf);

        if (x > 0 && y > 0) {
            snprintf(cmd, sizeof(cmd), "mousemove %d %d", x, y);
            input_inject(cmd);
            input_inject("mousedown 1");
            input_inject("mouseup 1");
            print_log("touch %d %d", x, y);
            ui_overlay_invalidate();
            send_200(nc);
        } else {
            mg_printf(nc, "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n");
        }
    } else if (mg_ncasecmp(func->p, "focus?", 6) == 0) {
        /* 对焦到预览图上的某点。
         * 入参 x,y 是 800x480 预览坐标；内部换算成屏幕点击坐标再注入。
         * 换算系数由实机标定：
         *   AF_x = 0.9092*click_y - 9.9
         *   AF_y = -0.9487*click_x + 419.1
         * 可点区域实测约 x∈[40,470] y∈[100,770]（480x800 竖屏）。 */
        char xbuf[16], ybuf[16], cmd[64];
        int px = -1, py = -1, cx, cy;

        if (mg_get_http_var(&hm->query_string, "x", xbuf, sizeof(xbuf)) > 0)
            px = atoi(xbuf);
        if (mg_get_http_var(&hm->query_string, "y", ybuf, sizeof(ybuf)) > 0)
            py = atoi(ybuf);

        if (px >= 0 && py >= 0) {
            /* 完全照搬原版 web UI (web_root/js/mouseinput.js) 对 NX300 的处理：
             *   click_x = 480 - canvas_y
             *   click_y = canvas_x
             * canvas 是 800x480（横屏取景），X 屏幕是 480x800（竖屏）。 */
            cx = 480 - py;
            cy = px;
            if (cx < 0) cx = 0;
            if (cx > 479) cx = 479;
            if (cy < 0) cy = 0;
            if (cy > 799) cy = 799;
            snprintf(cmd, sizeof(cmd), "mousemove %d %d", cx, cy);
            input_inject(cmd);
            usleep(120000);          /* 相机 UI 需要时间处理移动 */
            input_inject("mousedown 1");
            usleep(80000);
            input_inject("mouseup 1");
            print_log("focus preview(%d,%d) -> click(%d,%d)", px, py, cx, cy);
            ui_overlay_invalidate();
            send_200(nc);
        } else {
            mg_printf(nc, "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n");
        }
    }
}

static int has_prefix(const struct mg_str *uri, const struct mg_str *prefix) {
    return uri->len > prefix->len && memcmp(uri->p, prefix->p, prefix->len) == 0;
}

static void ev_handler(struct mg_connection *nc, int ev, void *p)
{
    static const struct mg_str api_prefix = MG_MK_STR("/api/v1/");
    static const struct mg_str camera_prefix = MG_MK_STR("camera/");
    static const struct mg_str liveview_prefix = MG_MK_STR("liveview/");
    static const struct mg_str param_prefix = MG_MK_STR("/api/v1/param");
static const struct mg_str params_prefix = MG_MK_STR("/api/v1/params");
static const struct mg_str fields_prefix = MG_MK_STR("/api/v1/fields");
    static const struct mg_str osd_prefix = MG_MK_STR("osd/");
    static const struct mg_str input_prefix = MG_MK_STR("input/");
    static const struct mg_str lcd_prefix = MG_MK_STR("lcd/");
    static const struct mg_str led_prefix = MG_MK_STR("led/");
    static const struct mg_str shutter_prefix = MG_MK_STR("shutter/");
    struct http_message *hm = (struct http_message *) p;
    struct mg_str uri;
    struct mg_str func;

    switch (ev) {
        case MG_EV_ACCEPT: {
            /* 默认 sndbuf 很小，576KB 的帧会被拆成上百次写；
               mongoose 每次写完都要 memmove 剩余数据，O(n^2)。
               放大到 512KB 后通常 1-2 次就能写完。 */
            int sz = 512 * 1024;
            int on = 1;
            setsockopt(nc->sock, SOL_SOCKET, SO_SNDBUF,
                       (const char *) &sz, sizeof(sz));
            setsockopt(nc->sock, IPPROTO_TCP, TCP_NODELAY,
                       (const char *) &on, sizeof(on));
            break;
        }
        case MG_EV_POLL:
            if (nc == s_ui_stream_nc) {
                ui_stream_poll(nc);
            }
            break;
        case MG_EV_CLOSE:
            if (nc == s_ui_stream_nc) {
                s_ui_stream_nc = NULL;
            }
            print_log("CLOSE");
            break;
        case MG_EV_HTTP_REQUEST:
            if (hm->uri.len == fields_prefix.len &&
                memcmp(hm->uri.p, fields_prefix.p, fields_prefix.len) == 0) {
                static struct field_dump fd;
                static char jbuf[16384];
                if (fields_read_all(&fd) == 0) {
                    int i, used;
                    used = snprintf(jbuf, sizeof(jbuf),
                                    "{\"pid\":%d,\"count\":%d,\"items\":[", fd.pid, fd.count);
                    for (i = 0; i < fd.count && used < (int) sizeof(jbuf) - 80; i++) {
                        used += snprintf(jbuf + used, sizeof(jbuf) - used,
                                         "%s{\"i\":%d,\"a\":%lu,\"v\":%u",
                                         i ? "," : "", i, fd.items[i].addr, fd.items[i].value);
                        if (fd.items[i].name != NULL)
                            used += snprintf(jbuf + used, sizeof(jbuf) - used,
                                             ",\"n\":\"%s\"", fd.items[i].name);
                        used += snprintf(jbuf + used, sizeof(jbuf) - used, "}");
                    }
                    used += snprintf(jbuf + used, sizeof(jbuf) - used, "]}");
                    mg_printf(nc, "HTTP/1.1 200 OK\r\nX-NX-Rebuilt: 1\r\n"
                                  "Content-Type: application/json\r\n"
                                  "Access-Control-Allow-Origin: *\r\n"
                                  "Content-Length: %d\r\n\r\n", used);
                    mg_send(nc, jbuf, used);
                } else {
                    mg_printf(nc, "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\n\r\n");
                }
                break;
            }
            if (hm->uri.len == params_prefix.len &&
                memcmp(hm->uri.p, params_prefix.p, params_prefix.len) == 0) {
                struct cam_params cp;
                char js[512];
                if (params_read(&cp) == 0) {
                    const char *nwb = name_wb(cp.wb);
                    const char *nmt = name_metering(cp.metering);
                    const char *naf = name_af_area(cp.af_area);
                    const char *ndr = name_drive(cp.drive);
                    int used = snprintf(js, sizeof(js),
                             "{\"iso\":%d,\"iso_max\":%d,\"af_area\":%d,\"shutter_num\":%u,"
                             "\"shutter_den\":%u,\"aperture10\":%u,\"tv16\":%u,\"av16\":%u,"
                             "\"wb\":%d,\"metering\":%d,\"drive\":%d,\"quality\":%d,\"pw\":%d,\"af_mode\":%d,\"flash\":%d,\"touch_af\":%d,"
                             "\"af_x\":%d,\"af_y\":%d",
                             cp.iso, cp.iso_max, cp.af_area, cp.shutter_num, cp.shutter_den,
                             cp.aperture10, cp.tv16, cp.av16,
                             cp.wb, cp.metering, cp.drive, cp.quality, cp.pw, cp.af_mode, cp.flash, cp.touch_af,
                             cp.af_x, cp.af_y);
                    if (nwb) used += snprintf(js + used, sizeof(js) - used, ",\"wb_name\":\"%s\"", nwb);
                    if (nmt) used += snprintf(js + used, sizeof(js) - used, ",\"metering_name\":\"%s\"", nmt);
                    if (naf) used += snprintf(js + used, sizeof(js) - used, ",\"af_area_name\":\"%s\"", naf);
                    if (ndr) used += snprintf(js + used, sizeof(js) - used, ",\"drive_name\":\"%s\"", ndr);
                    { const char *nq = name_quality(cp.quality); const char *np = name_picture_wizard(cp.pw);
                      if (nq) used += snprintf(js + used, sizeof(js) - used, ",\"quality_name\":\"%s\"", nq);
                      if (np) used += snprintf(js + used, sizeof(js) - used, ",\"pw_name\":\"%s\"", np);
                      { const char *nam = name_af_mode(cp.af_mode); const char *nfl = name_flash(cp.flash);
                        if (nam) used += snprintf(js + used, sizeof(js) - used, ",\"af_mode_name\":\"%s\"", nam);
                        if (nfl) used += snprintf(js + used, sizeof(js) - used, ",\"flash_name\":\"%s\"", nfl);
                        { const char *ntr = name_touch_af(cp.touch_af); if (ntr) used += snprintf(js + used, sizeof(js) - used, ",\"touch_af_name\":\"%s\"", ntr); } } }
                    snprintf(js + used, sizeof(js) - used, "}");
                    mg_printf(nc, "HTTP/1.1 200 OK\r\nX-NX-Rebuilt: 1\r\n"
                                  "Content-Type: application/json\r\n"
                                  "Access-Control-Allow-Origin: *\r\n"
                                  "Content-Length: %d\r\n\r\n%s",
                              (int) strlen(js), js);
                } else {
                    mg_printf(nc, "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\n\r\n");
                }
                break;
            }
            if (hm->uri.len == param_prefix.len &&
                memcmp(hm->uri.p, param_prefix.p, param_prefix.len) == 0) {
                int pq = query_int(hm, "q", 80);
                int py0 = query_int(hm, "y0", 425);
                int py1 = query_int(hm, "y1", 480);
                unsigned char *pbuf = NULL;
                unsigned long plen = 0;
                long long pt0 = get_current_time();
                if (screen_capture_band(pq, py0, py1, &pbuf, &plen) == 0 && pbuf != NULL) {
                    mg_printf(nc, "HTTP/1.1 200 OK\r\nX-NX-Rebuilt: 1\r\n"
                                  "Content-Length: %d\r\n"
                                  "Content-Type: image/jpeg\r\n"
                                  "Access-Control-Allow-Origin: *\r\n\r\n", (int) plen);
                    mg_send(nc, pbuf, (int) plen);
                    free(pbuf);
                    print_log("param band %d-%d -> %lu bytes in %lld ms",
                              py0, py1, plen, get_current_time() - pt0);
                } else {
                    mg_printf(nc, "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\n\r\n");
                }
                break;
            }            print_log("REQ %.*s %.*s", (int) hm->method.len, hm->method.p,
                      (int) hm->uri.len, hm->uri.p);
            if (has_prefix(&hm->uri, &api_prefix)) {
                uri.p = hm->uri.p + api_prefix.len;
                uri.len = hm->uri.len - api_prefix.len;
                if (has_prefix(&uri, &camera_prefix)) {
                    func.p = uri.p + camera_prefix.len;
                    func.len = uri.len - camera_prefix.len;
                    handle_camera_api(nc, hm, &func);
                } else if (has_prefix(&uri, &liveview_prefix)) {
                    func.p = uri.p + liveview_prefix.len;
                    func.len = uri.len - liveview_prefix.len;
                    handle_liveview_api(nc, hm, &func);
                } else if (has_prefix(&uri, &osd_prefix)) {
                    func.p = uri.p + osd_prefix.len;
                    func.len = uri.len - osd_prefix.len;
                    handle_osd_api(nc, hm, &func);
                } else if (has_prefix(&uri, &input_prefix)) {
                    func.p = uri.p + input_prefix.len;
                    func.len = uri.len - input_prefix.len;
                    handle_input_api(nc, hm, &func);
                } else if (has_prefix(&uri, &lcd_prefix)) {
                    func.p = uri.p + lcd_prefix.len;
                    func.len = uri.len - lcd_prefix.len;
                    handle_lcd_api(nc, hm, &func);
                } else if (has_prefix(&uri, &led_prefix)) {
                    func.p = uri.p + led_prefix.len;
                    func.len = uri.len - led_prefix.len;
                    handle_led_api(nc, hm, &func);
                } else if (has_prefix(&uri, &shutter_prefix)) {
                    func.p = uri.p + shutter_prefix.len;
                    func.len = uri.len - shutter_prefix.len;
                    handle_shutter_api(nc, hm, &func);
                }

            } else {
                mg_serve_http(nc, hm, s_http_server_opts);
            }
            break;
        default:
            break;
    }
}

bool api_server_run(void)
{
    char web_root[256];
    struct mg_mgr mgr;
    struct mg_connection *nc;

    {
        const char *env_port = getenv("NX_HTTP_PORT");
        if (env_port != NULL && env_port[0] != '\0') {
            s_http_port = env_port;
        }
    }

    snprintf(web_root, sizeof(web_root), "%s/web_root", get_app_path());

    mg_mgr_init(&mgr, NULL);

    s_http_server_opts.document_root = web_root;
    s_http_server_opts.enable_directory_listing = "yes";

    nc = mg_bind(&mgr, s_http_port, ev_handler);
    if (nc == NULL) {
        print_error("mg_bind() failed!");
        mg_mgr_free(&mgr);
        return false;
    }
    mg_set_protocol_http_websocket(nc);

    print_log("Starting threaded server on port %s", s_http_port);

    for (;;) {
        if (network_get_wifi_ip_address() == NULL) {
            print_log("wifi down! stopping api server...");
            break;
        }
        mg_mgr_poll(&mgr, 5);
    }

    mg_mgr_free(&mgr);

    return true;
}
