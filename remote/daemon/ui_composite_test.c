/*
 * ui_composite_test.c —— 独立验证「抓 UI -> 转 YUV -> 合成 -> 编码」整条链路。
 *
 * 和 daemon 里的路径完全一样（ui_overlay_prepare + jpeg_nv12_encode_ui），
 * 区别只有两点：
 *   1) 画面用一张黑帧代替传感器的 NV12，不碰 /dev/mem；
 *   2) 每一步都打印内存和时间，stderr 直接走 telnet，相机要是崩了也能看到走到哪一步。
 * 产物是一张 JPEG：黑底上叠着相机 UI，用来看通道顺序和 alpha 回退对不对。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "jpeg_nv12.h"
#include "ui_overlay.h"

#define FRAME_W 800
#define FRAME_H 480
/* 写到 RAM（tmpfs），验证阶段一律不碰 SD 卡。 */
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
    int pass;

    fprintf(stderr, "[t] start\n");
    meminfo("start");

    /* 连抓三次：第一次要建 X11 连接、malloc 缓存并首次写入（缺页），
     * 后两次才是 daemon 里稳态的耗时。 */
    for (pass = 0; pass < 3; pass++) {
        ui_overlay_invalidate();
        t0 = now_ms();
        if (ui_overlay_prepare(0) != 0) {
            fprintf(stderr, "[t] ui_overlay_prepare failed\n");
            return 1;
        }
        fprintf(stderr, "[t] pass %d: capture+convert ok in %lld ms\n", pass, now_ms() - t0);
    }
    meminfo("after-capture");

    nv12 = (unsigned char *) malloc(frame);
    if (nv12 == NULL) {
        fprintf(stderr, "[t] malloc frame failed\n");
        return 2;
    }
    memset(nv12, 16, (size_t) FRAME_W * FRAME_H);          /* Y=16 限量黑 */
    memset(nv12 + (size_t) FRAME_W * FRAME_H, 128, frame - (size_t) FRAME_W * FRAME_H);
    meminfo("after-frame");

    /* 走 daemon 的真实路径：铺平面 -> 把 UI 合进平面 -> 编码，一气呵成。 */
    t0 = now_ms();
    if (jpeg_nv12_encode_ui(nv12, FRAME_W, FRAME_H, 70, 0, &jpg, &len) != 0 || jpg == NULL) {
        fprintf(stderr, "[t] jpeg_nv12_encode_ui failed\n");
        return 3;
    }
    fprintf(stderr, "[t] fill+blend+encode ok: %lu bytes in %lld ms\n", len, now_ms() - t0);
    meminfo("after-encode");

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
