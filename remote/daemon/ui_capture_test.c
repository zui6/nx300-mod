/*
 * ui_capture_test.c -- 单次 X11 抓屏 + 内存观测，用来隔离「抓屏实现」与「内存峰值」。
 *
 * 只做：x11_open -> x11_get_image_rows（按行流式，不留整屏缓冲）-> 打印尺寸/耗时/
 * 首个像素/校验和 -> x11_close，每一步前后打印 /proc/meminfo 的 MemFree / MemAvailable。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "x11_capture.h"

static int s_rows = 0;
static int s_bpl = 0;
static unsigned char s_px0[4];
static unsigned long long s_sum = 0;

static int on_row(void *user, const unsigned char *row, int y)
{
    (void) user;
    if (y == 0) memcpy(s_px0, row, 4);
    s_rows++;
    s_sum += (unsigned long long) row[0] + row[s_bpl / 2] + row[s_bpl - 1];
    return 0;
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
        if (strncmp(line, "MemFree:", 8) == 0 ||
            strncmp(line, "MemAvailable:", 13) == 0) {
            fprintf(stderr, "[mem] %-14s %s", tag, line);
        }
    }
    fclose(f);
}

int main(void)
{
    struct x11_conn c;
    long long t0, t1;

    fprintf(stderr, "[test] start\n");
    meminfo("before");

    if (x11_open(&c, getenv("DISPLAY")) != 0) {
        fprintf(stderr, "[test] x11_open failed\n");
        return 1;
    }
    fprintf(stderr, "[test] connected root=0x%x %dx%d depth=%d bpp=%d line=%d lsb=%d\n",
            c.root, c.width, c.height, c.depth, c.bpp, c.bytes_per_line, c.lsb_first);
    meminfo("after-open");

    t0 = now_ms();
    s_bpl = c.bytes_per_line;
    if (x11_get_image_rows(&c, on_row, NULL) != 0) {
        fprintf(stderr, "[test] x11_get_image_rows failed\n");
        x11_close(&c);
        return 2;
    }
    t1 = now_ms();

    fprintf(stderr, "[test] captured %d rows in %lld ms, px0=%02x %02x %02x %02x sum=%llu\n",
            s_rows, t1 - t0, s_px0[0], s_px0[1], s_px0[2], s_px0[3], s_sum);
    meminfo("after-capture");

    x11_close(&c);
    meminfo("after-close");

    fprintf(stderr, "[test] done\n");
    return 0;
}
