#ifndef X11_CAPTURE_H_INCLUDED
#define X11_CAPTURE_H_INCLUDED

/*
 * 极简 X11 客户端：只实现 GetImage，用来在进程内抓 UI 层。
 * 不走 libX11，直接说线协议（相机上没有 .Xauthority，握手无认证）。
 *
 * 抓屏一律按行流式读：整屏是 1.5MB，而相机空闲内存只有 5MB 左右，
 * 先攒一整块再处理会把系统拖进 OOM。所以每读一行之前先问调用方
 * 「这一行放哪」，直接读进调用方的缓冲，这里不保留任何像素缓冲。
 */

struct x11_conn {
    int fd;
    unsigned int root;
    int width;
    int height;
    int depth;
    int bpp;            /* 每像素字节数（只支持 4） */
    int lsb_first;      /* image-byte-order：1 = 内存里是 B,G,R,X */
    int bytes_per_line; /* 一行像素占多少字节（含 scanline pad） */
};

int x11_open(struct x11_conn *c, const char *display);
void x11_close(struct x11_conn *c);

/* 每读一行之前调用一次，返回这一行要读到哪里（至少 bytes_per_line 字节）。
 * 调用方自己决定行缓冲怎么摆（按块转置要攒几行再处理），这里不再有中间缓冲。
 * 返回 NULL 表示放弃这一帧，剩余数据仍会被读掉，连接保持同步。 */
typedef unsigned char *(*x11_row_fn)(void *user, int y);

int x11_get_image_rows(struct x11_conn *c, x11_row_fn fn, void *user);

#endif
