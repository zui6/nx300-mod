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
 * 为什么不整屏读进一块缓冲：
 *   相机空闲内存只有 5MB，1.5MB 的整屏缓冲加上合成用的缓存会顶到 OOM。
 *   这里按行读、逐行回调，峰值只有两行（< 4KB）。
 *
 * 前提：相机的 X server 没有 .Xauthority，认证为空（已确认 /root/.Xauthority 不存在）。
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

/* 把剩下的 len 字节读掉丢掉，保持这条连接上的请求/回复对齐 */
static int drain(int fd, unsigned int len)
{
    unsigned char junk[512];

    while (len > 0) {
        const size_t n = (len > sizeof(junk)) ? sizeof(junk) : (size_t) len;
        if (read_all(fd, junk, n) != 0) return -1;
        len -= (unsigned int) n;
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
    unsigned int total, extra, vendor_len, num_formats;
    unsigned int fmt_off, off, i;
    int bits = 0, pad_bits, fd;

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

    /*
     * setup reply 的字段位置（含前面 8 字节的头）：
     *   24 vendor 长度 | 26 最大请求长度 | 28 screen 数 | 29 format 数
     *   30 image-byte-order | 33 scanline-pad | 40 vendor 串
     *   然后是 format 列表（每个 8 字节），再往后才是 screen 列表。
     */
    if (total < 40) {
        fprintf(stderr, "[x11] setup too short (%u)\n", total);
        free(reply); close(fd); return -1;
    }
    vendor_len = u16le(reply + 24);
    num_formats = reply[29];
    c->lsb_first = (reply[30] == 0);
    pad_bits = reply[33];
    fmt_off = 40 + ((vendor_len + 3) & ~3u);

    off = fmt_off + num_formats * 8;
    if (!screen_plausible(reply, total, off)) {
        /* 标准位置对不上就在回复里扫一个「像 screen 头」的 40 字节块。
         * 判据：root!=0、宽高在 16..4096、depth 1..32、n_depths 1..16。 */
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

    /* format 列表里找这个 depth 的每像素位数和行填充 */
    if (fmt_off + num_formats * 8 <= total) {
        for (i = 0; i < num_formats; i++) {
            const unsigned char *f = reply + fmt_off + i * 8;
            if (f[0] == c->depth) { bits = f[1]; pad_bits = f[2]; break; }
        }
    }
    if (bits == 0) bits = (c->depth >= 24) ? 32 : 16;   /* 格式表不可信时按常见值 */
    if (pad_bits < 8) pad_bits = 32;

    free(reply);

    if (bits != 32) {
        fprintf(stderr, "[x11] unsupported bits-per-pixel %d (depth %d)\n", bits, c->depth);
        close(fd);
        return -1;
    }
    /* 每行按 scanline-pad（位）对齐 */
    c->bpp = 4;
    {
        const unsigned int row_bits = (unsigned int) c->width * 32u;
        const unsigned int pad = (unsigned int) pad_bits;
        c->bytes_per_line = (int) (((row_bits + pad - 1u) / pad) * (pad / 8u));
    }

    c->fd = fd;

    fprintf(stderr, "[x11] connected root=0x%x %dx%d depth=%d order=%s line=%d\n",
            c->root, c->width, c->height, c->depth,
            c->lsb_first ? "lsb(b,g,r,x)" : "msb(r,g,b,x)", c->bytes_per_line);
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
 * 抓一帧根窗口，逐行交给 fn。
 * 行缓冲只有两行（奇偶行各一个），回调返回非 0 时剩下的数据读掉丢弃，
 * 这样连接还能继续用下一次请求。
 */
int x11_get_image_rows(struct x11_conn *c, x11_row_fn fn, void *user)
{
    unsigned char req[20];
    unsigned char head[32];
    unsigned char *buf = NULL;
    unsigned int data_len, consumed, y, h, bpl;
    int aborted = 0;

    if (c == NULL || c->fd < 0 || fn == NULL) return -1;
    if (c->bpp != 4 || c->bytes_per_line < c->width * 4) return -1;

    h = (unsigned int) c->height;
    bpl = (unsigned int) c->bytes_per_line;

    memset(req, 0, sizeof(req));
    req[0] = X_OP_GET_IMAGE;
    req[1] = X_IMAGE_ZPIXMAP;
    req[2] = 5; req[3] = 0;                       /* length = 20/4 = 5 */
    req[4] = (unsigned char) (c->root & 0xff);
    req[5] = (unsigned char) ((c->root >> 8) & 0xff);
    req[6] = (unsigned char) ((c->root >> 16) & 0xff);
    req[7] = (unsigned char) ((c->root >> 24) & 0xff);
    /* x=0, y=0 */
    req[12] = (unsigned char) (c->width & 0xff);
    req[13] = (unsigned char) ((c->width >> 8) & 0xff);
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
    if (data_len < bpl * h) {
        fprintf(stderr, "[x11] short image %u < %u\n", data_len, bpl * h);
        return -1;
    }

    buf = (unsigned char *) malloc(2u * (size_t) bpl);
    if (buf == NULL) return -1;

    consumed = 0;
    for (y = 0; y < h; y++) {
        unsigned char *row = buf + (size_t) (y & 1u) * bpl;
        if (read_all(c->fd, row, bpl) != 0) { free(buf); return -1; }
        consumed += bpl;
        if (!aborted && fn(user, row, (int) y) != 0) aborted = 1;
    }

    free(buf);

    if (data_len > consumed && drain(c->fd, data_len - consumed) != 0) return -1;
    return aborted ? -1 : 0;
}
