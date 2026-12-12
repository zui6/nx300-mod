#ifndef X11_CAPTURE_H_INCLUDED
#define X11_CAPTURE_H_INCLUDED

/*
 * 极简 X11 客户端：只实现 GetImage，用来在进程内抓 UI 层。
 * 不走 libX11，直接说线协议（相机上没有 .Xauthority，握手无认证）。
 */

struct x11_conn {
    int fd;
    unsigned int root;
    int width;
    int height;
    int depth;
    int bpp;
    int lsb_first;
};

int x11_open(struct x11_conn *c, const char *display);
void x11_close(struct x11_conn *c);

/* 成功返回 0；*out 为 malloc 的 BGRA 缓冲，调用方 free */
int x11_get_image(struct x11_conn *c, unsigned char **out, int *out_w, int *out_h);

#endif
