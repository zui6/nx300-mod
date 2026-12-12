/*
 * ui_composite_test.c —— 独立验证「抓 UI -> 转 YUV -> 合成 -> 编码」整条链路。
 *
 * 和 daemon 里的路径完全一样（ui_overlay + jpeg_nv12），区别只有两点：
 *   1) 画面用一张黑帧代替传感器的 NV12，不碰 /dev/mem；
 *   2) 每一步都打印内存，日志重定向到卡上，相机要是重启了还能看到死在哪一步。
 * 产物是一张 JPEG：黑底上叠着相机 UI，用来看通道顺序和 alpha 回退对不对。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include "jpeg_nv12.h"
#include "ui_overlay.h"

#define FRAME_W 800
#define FRAME_H 480
/* 写到 RAM（tmpfs）。这台相机往 SD 卡写东西会重启，验证阶段一律不碰卡。 */
#define OUT_PATH "/tmp/ui_test.jpg"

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
        if (strncmp(line, "MemFree:", 8) == 0 ||
            strncmp(line, "MemAvailable:", 13) == 0) {
            fprintf(stderr, "[mem] %-14s %s", tag, line);
        }
    }
    fclose(f);
}

int main(void)
{
    unsigned char *nv12 = NULL;
    unsigned char *jpg = NULL;
    unsigned long len = 0;
    const size_t frame = (size_t) FRAME_W * FRAME_H * 3 / 2;
    long long t0, t1;
    FILE *f;

    fprintf(stderr, "[t] start\n");
    meminfo("start");

    t0 = now_ms();
    if (ui_overlay_prepare(0) != 0) {
        fprintf(stderr, "[t] ui_overlay_prepare failed\n");
        return 1;
    }
    fprintf(stderr, "[t] capture+convert ok in %lld ms\n", now_ms() - t0);
    meminfo("after-capture");

    nv12 = (unsigned char *) malloc(frame);
    if (nv12 == NULL) {
        fprintf(stderr, "[t] malloc frame failed\n");
        return 2;
    }
    memset(nv12, 16, (size_t) FRAME_W * FRAME_H);          /* Y=16 限量黑 */
    memset(nv12 + (size_t) FRAME_W * FRAME_H, 128, frame - (size_t) FRAME_W * FRAME_H);
    meminfo("after-frame");

    t0 = now_ms();
    ui_overlay_blend(nv12, FRAME_W, FRAME_H);
    fprintf(stderr, "[t] blend ok in %lld ms\n", now_ms() - t0);
    meminfo("after-blend");

    /* 合成完就把 UI 缓存放掉，编码时少占 0.96MB。
     * daemon 里缓存要留着复用，但这里先验证链路本身。 */
    ui_overlay_release();
    meminfo("after-release");

    t0 = now_ms();
    if (jpeg_nv12_encode(nv12, FRAME_W, FRAME_H, 70, 1, 0, &jpg, &len) != 0 || jpg == NULL) {
        fprintf(stderr, "[t] jpeg encode failed\n");
        return 3;
    }
    fprintf(stderr, "[t] jpeg %lu bytes in %lld ms\n", len, now_ms() - t0);
    meminfo("after-jpeg");

    f = fopen(OUT_PATH, "wb");
    if (f == NULL) {
        fprintf(stderr, "[t] cannot open %s\n", OUT_PATH);
        return 4;
    }
    fwrite(jpg, 1, len, f);
    fclose(f);
    fprintf(stderr, "[t] wrote %s\n", OUT_PATH);
    meminfo("done");

    free(nv12);
    ui_overlay_release();
    fprintf(stderr, "[t] done\n");
    return 0;
}
