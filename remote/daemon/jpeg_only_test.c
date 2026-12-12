/*
 * jpeg_only_test.c —— 只测 jpeg_nv12_encode，不碰 X11、不碰 UI 缓存。
 * 用来区分「内存不够」和「这份 libjpeg 构建本身有问题」。
 * 用法: jpeg_only_test [width height]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "jpeg_nv12.h"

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

    if (f == NULL) return;
    while (fgets(line, sizeof line, f) != NULL) {
        if (strncmp(line, "MemFree:", 8) == 0) fprintf(stderr, "[mem] %-14s %s", tag, line);
    }
    fclose(f);
}

int main(int argc, char **argv)
{
    int w = (argc > 1) ? atoi(argv[1]) : 800;
    int h = (argc > 2) ? atoi(argv[2]) : 480;
    unsigned char *nv12;
    unsigned char *jpg = NULL;
    unsigned long len = 0;
    const size_t frame = (size_t) w * h * 3 / 2;
    long long t0;
    int rc;

    fprintf(stderr, "[t] start %dx%d\n", w, h);
    meminfo("start");

    nv12 = (unsigned char *) malloc(frame);
    if (nv12 == NULL) {
        fprintf(stderr, "[t] malloc frame failed\n");
        return 2;
    }
    memset(nv12, 16, (size_t) w * h);
    memset(nv12 + (size_t) w * h, 128, frame - (size_t) w * h);
    meminfo("after-frame");

    t0 = now_ms();
    rc = jpeg_nv12_encode(nv12, w, h, 70, 1, 0, &jpg, &len);
    fprintf(stderr, "[t] encode rc=%d len=%lu in %lld ms\n", rc, len, now_ms() - t0);
    meminfo("after-encode");

    free(nv12);
    fprintf(stderr, "[t] done\n");
    return (rc == 0) ? 0 : 1;
}
