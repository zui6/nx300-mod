/*
 * x11_capture.c —— 极简 X11 客户端，只做一件事：GetImage 抓根窗口
 *
 * 为什么不用 libX11：
 *   daemon 是静态链接的（`not a dynamic executable`），把 libX11 + libxcb +
 *   libXau + libXdmcp 一起静态塞进去代价太大。而 GetImage 的线协议很简单：
 *   连 socket → 握手 → 一个请求 → 读回复。这里直接说协议，零依赖。
 *
 * 为什么不用 xwd：
 *   xwd 每次要 fork+exec、经管道搬 1.5MB，实测 **300ms/次**，最多 3fps。
 *   进程内 GetImage 走同一条 X 连接，实测 30–50ms 量级。
 *
 * 前提：相机的 X server 没有 .Xauthority，认证为空（已确认 /root/.Xauthority 不存在）。
 * 如果以后开了访问控制，这里会握手失败，上层退回 xwd 路径即可。
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "x11_capture.h"

#define X_OP_GET_IMAGE 73
#define X_IMAGE_ZPIXMAP 2

static int read_all(int fd, void *buf, size_t len)
{
    unsigned char *p = (unsigned char *) buf;
    size_t want = len;

    while (len > 0) {
        ssize_t n = read(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            fprintf(stderr, "[x11] read failed after %u/%u bytes: %s\n",
                    (unsigned) (want - len), (unsigned) want, strerror(errno));
            return -1;
        }
        if (n == 0) {
            fprintf(stderr, "[x11] peer closed after %u/%u bytes\n",
                    (unsigned) (want - len), (unsigned) want);
            return -1;
        }
        p += n;
        len -= (size_t) n;
    }
    return 0;
}

static int write_all(int fd, const void *buf, size_t len)
{
    const unsigned char *p = (const unsigned char *) buf;

    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += n;
        len -= (size_t) n;
    }
    return 0;
}

static unsigned int u32le(const unsigned char *p)
{
    return (unsigned int) p[0] | ((unsigned int) p[1] << 8) |
           ((unsigned int) p[2] << 16) | ((unsigned int) p[3] << 24);
}

static unsigned int u16le(const unsigned char *p)
{
    return (unsigned int) p[0] | ((unsigned int) p[1] << 8);
}

/* 判断 reply 里 off 处是否像一个 screen 头（40 字节） */
static int screen_plausible(const unsigned char *reply, unsigned int total, unsigned int off)
{
    unsigned int w, h;
    unsigned char depth, ndepths;

    if (off + 40 > total) return 0;

    w = u16le(reply + off + 20);
    h = u16le(reply + off + 22);
    depth = reply[off + 38];
    ndepths = reply[off + 39];

    if (u32le(reply + off + 0) == 0) return 0;      /* root 不能为 0 */
    if (w < 16 || w > 4096 || h < 16 || h > 4096) return 0;
    if (depth < 1 || depth > 32) return 0;
    if (ndepths < 1 || ndepths > 16) return 0;
    return 1;
}

static int connect_display(const char *display)
{
    struct sockaddr_un addr;
    int fd;
    int num = 0;

    /* DISPLAY 形如 ":0" / ":0.0" / "unix:0"，取冒号后的显示号 */
    if (display != NULL) {
        const char *colon = strrchr(display, ':');
        if (colon != NULL) num = atoi(colon + 1);
    }

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "/tmp/.X11-unix/X%d", num);

    if (connect(fd, (struct sockaddr *) &addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int x11_open(struct x11_conn *c, const char *display)
{
    unsigned char req[16];
    unsigned char head[8];
    unsigned char *reply = NULL;
    unsigned int total, extra, vendor_len, num_screens, num_formats;
    unsigned int off, i;
    int fd;

    if (c == NULL) return -1;
    memset(c, 0, sizeof(*c));
    c->fd = -1;

    fd = connect_display(display);
    if (fd < 0) {
        fprintf(stderr, "[x11] connect failed (%s)\n", strerror(errno));
        return -1;
    }

    /* 握手：小端、协议 11.0、无认证 */
    memset(req, 0, sizeof(req));
    req[0] = 'l';                 /* LSBFirst */
    req[2] = 11; req[3] = 0;      /* major 11, minor 0 (小端 u16) */
    /* auth_name_len / auth_data_len 全 0 */

    if (write_all(fd, req, 12) != 0) {
        fprintf(stderr, "[x11] write setup failed: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    if (read_all(fd, head, sizeof(head)) != 0) { close(fd); return -1; }

    if (head[0] != 1) {
        fprintf(stderr, "[x11] setup rejected (status=%u)\n", head[0]);
        close(fd);
        return -1;
    }

    extra = u16le(head + 6) * 4;      /* 剩余字节数 */
    total = 8 + extra;
    reply = (unsigned char *) malloc(total);
    if (reply == NULL) {
        fprintf(stderr, "[x11] malloc %u failed\n", total);
        close(fd);
        return -1;
    }
    memcpy(reply, head, 8);
    if (extra > 0 && read_all(fd, reply + 8, extra) != 0) {
        free(reply); close(fd); return -1;
    }

    num_screens = reply[14];
    num_formats = reply[15];
    vendor_len = u16le(reply + 8);
    c->lsb_first = (reply[16] == 0);

    /*
     * 这台相机的 X server（X.Org 1.1x）回复头比标准多了十几个字节：
     * vendor_len 实际在 offset 24、vendor 在 40、screen 在 116，
     * 而标准是 8 / 26 / 116 之外的位置。所以不能只按标准偏移解析。
     *
     * 做法：先按标准偏移试；校验不过就在回复里扫描「像 screen 头」的 40 字节块。
     * screen 头判据：root!=0、宽高在 16..4096、depth 1..32、n_depths 1..16。
     */
    off = 26 + ((vendor_len + 3) & ~3u) + num_formats * 8;
    if (!screen_plausible(reply, total, off)) {
        unsigned int probe;
        int found = 0;
        for (probe = 8; probe + 40 <= total; probe++) {
            if (screen_plausible(reply, total, probe)) { off = probe; found = 1; break; }
        }
        if (!found) {
            fprintf(stderr, "[x11] cannot locate screen header (total=%u)\n", total);
            free(reply); close(fd); return -1;
        }
        fprintf(stderr, "[x11] nonstandard setup, screen found at %u\n", off);
    }

    c->root = u32le(reply + off + 0);
    c->width = (int) u16le(reply + off + 20);
    c->height = (int) u16le(reply + off + 22);
    c->depth = reply[off + 38];

    free(reply);

    c->fd = fd;
    c->bpp = 4;              /* 24/32 位深度都是每像素 4 字节 */

    fprintf(stderr, "[x11] connected root=0x%x %dx%d depth=%d order=%s\n",
            c->root, c->width, c->height, c->depth,
            c->lsb_first ? "lsb" : "msb");
    return 0;
}

void x11_close(struct x11_conn *c)
{
    if (c != NULL && c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
}

/*
 * 抓一帧根窗口。成功返回 0，*out 是 malloc 出来的 BGRA 数据（调用方 free）。
 * 注意：X11 不保证第 4 字节是 alpha —— 若根窗口是 24 位深度，那个字节会是 0，
 * 上层需要自己判断并回退。
 */
int x11_get_image(struct x11_conn *c, unsigned char **out, int *out_w, int *out_h)
{
    unsigned char req[20];
    unsigned char head[32];
    unsigned int data_len, w, h;
    unsigned char *buf;

    if (c == NULL || c->fd < 0 || out == NULL) return -1;

    w = (unsigned int) c->width;
    h = (unsigned int) c->height;

    memset(req, 0, sizeof(req));
    req[0] = X_OP_GET_IMAGE;
    req[1] = X_IMAGE_ZPIXMAP;
    req[2] = 5; req[3] = 0;                       /* length = 20/4 = 5 */
    req[4] = (unsigned char) (c->root & 0xff);
    req[5] = (unsigned char) ((c->root >> 8) & 0xff);
    req[6] = (unsigned char) ((c->root >> 16) & 0xff);
    req[7] = (unsigned char) ((c->root >> 24) & 0xff);
    /* x=0, y=0 */
    req[12] = (unsigned char) (w & 0xff);
    req[13] = (unsigned char) ((w >> 8) & 0xff);
    req[14] = (unsigned char) (h & 0xff);
    req[15] = (unsigned char) ((h >> 8) & 0xff);
    req[16] = 0xff; req[17] = 0xff; req[18] = 0xff; req[19] = 0xff;

    if (write_all(c->fd, req, sizeof(req)) != 0) return -1;
    if (read_all(c->fd, head, sizeof(head)) != 0) return -1;
    if (head[0] != 1) {
        fprintf(stderr, "[x11] GetImage failed (code=%u)\n", head[0]);
        return -1;
    }

    data_len = u32le(head + 4) * 4;
    if (data_len < (unsigned int) (w * h * 4)) {
        fprintf(stderr, "[x11] short image %u < %u\n", data_len, w * h * 4);
        return -1;
    }

    buf = (unsigned char *) malloc(data_len);
    if (buf == NULL) return -1;
    if (read_all(c->fd, buf, data_len) != 0) { free(buf); return -1; }

    *out = buf;
    *out_w = (int) w;
    *out_h = (int) h;
    return 0;
}
