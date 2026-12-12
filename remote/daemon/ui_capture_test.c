/*
 * ui_capture_test.c -- 单次 X11 抓屏 + 内存观测，用来隔离「抓屏实现」与「内存峰值」。
 *
 * 只做：x11_open -> x11_get_image_rows（按行流式，行缓冲由这里提供）-> 打印尺寸/耗时/
 * 首像素/校验和 -> x11_close，每一步前后打印 /proc/meminfo 的 MemFree。
 *
 * 缓冲只有 3 行（首行 + 奇偶行各一），不攒整屏。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "x11_capture.h"

#define ROW_MAX 1920

static unsigned char s_first[ROW_MAX];     /* 第 0 行 */
static unsigned char s_rowbuf[2][ROW_MAX]; /* 其余行，奇偶各一 */
static int s_rows = 0;

static unsigned char *on_row(void *user, int y)
{
    (void) user;
    s_rows++;
    if (y == 0) return s_first;
    return s_rowbuf[y & 1];
}

static long long now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long) tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static void meminfo(const char *tag)
{
    FILE *f = fopen("/proc/meminfo", "r");
    char line[256];

    if (f == NULL) {
        fprintf(stderr, "[mem] %s: cannot open /proc/meminfo\n", tag);
        return;
    }
    while (fgets(line, sizeof line, f) != NULL) {
        if (strncmp(line, "MemFree:", 8) == 0) {
            fprintf(stderr, "[mem] %-14s %s", tag, line);
        }
    }
    fclose(f);
}

int main(void)
{
    struct x11_conn c;
    unsigned long long sum = 0;
    long long t0, t1;
    int i;

    fprintf(stderr, "[test] start\n");
    meminfo("before");

    if (x11_open(&c, getenv("DISPLAY")) != 0) {
        fprintf(stderr, "[test] x11_open failed\n");
        return 1;
    }
    fprintf(stderr, "[test] connected root=0x%x %dx%d depth=%d bpp=%d line=%d lsb=%d\n",
            c.root, c.width, c.height, c.depth, c.bpp, c.bytes_per_line, c.lsb_first);
    if (c.bytes_per_line > ROW_MAX) {
        fprintf(stderr, "[test] line too long (%d)\n", c.bytes_per_line);
        x11_close(&c);
        return 3;
    }
    meminfo("after-open");

    t0 = now_ms();
    if (x11_get_image_rows(&c, on_row, NULL) != 0) {
        fprintf(stderr, "[test] x11_get_image_rows failed\n");
        x11_close(&c);
        return 2;
    }
    t1 = now_ms();

    for (i = 0; i < c.bytes_per_line; i++) {
        sum += (unsigned long long) s_first[i] + s_rowbuf[0][i] + s_rowbuf[1][i];
    }
    fprintf(stderr, "[test] captured %d rows in %lld ms, px0=%02x %02x %02x %02x sum=%llu\n",
            s_rows, t1 - t0, s_first[0], s_first[1], s_first[2], s_first[3], sum);
    meminfo("after-capture");

    x11_close(&c);
    meminfo("after-close");

    fprintf(stderr, "[test] done\n");
    return 0;
}
