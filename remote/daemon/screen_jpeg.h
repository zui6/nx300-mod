#ifndef SCREEN_JPEG_H_INCLUDED
#define SCREEN_JPEG_H_INCLUDED

int screen_capture_jpeg(int quality, int rot, unsigned char **out, unsigned long *out_len);
int screen_capture_rgb(int rot, unsigned char **out, int *out_w, int *out_h);

/* 同上，但多保留一个 alpha 字节（RGBA，premultiplied）。UI 合成用。 */
int screen_capture_rgba(int rot, unsigned char **out, int *out_w, int *out_h);

int screen_capture_band(int quality, int y0, int y1, unsigned char **out, unsigned long *out_len);

#endif