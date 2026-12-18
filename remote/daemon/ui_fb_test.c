/*
 * ui_fb_test.c —— 独立测试 ui_fb 原型模块（只读、不写任何文件）
 *
 * 做这些事：
 *   1) 只读 mmap 0x500b0000 寄存器页，打印 0x900..0x93c 原始值、基址/尺寸校验结果
 *   2) mmap UI 窗口（严格校验后），打印映射结果
 *   3) 分块哈希 init -> usleep(300ms) -> refresh，打印变化块数与两次耗时（us）
 *   4) 读块 0，打印前 8 个像素 RGBA
 *
 * 编译（见报告）：
 *   zig cc -target arm-linux-musleabi -mcpu=cortex_a9 -mfpu=neon \
 *          -mfloat-abi=softfp -static -O2 -Wall -Wextra -I . \
 *          -o ui_fb_test ui_fb_test.c ui_fb.c
 */

#define _DEFAULT_SOURCE

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include "ui_fb.h"

static long long now_us(void)
{
    struct timeval tv;

    if (gettimeofday(&tv, NULL) != 0) return 0;
    return (long long) tv.tv_sec * 1000000LL + (long long) tv.tv_usec;
}

static void on_alarm(int sig)
{
    static const char msg[] = "[test] timeout, abort\n";

    (void) sig;
    if (write(2, msg, sizeof(msg) - 1) < 0) { /* ignore */ }
    _exit(124);
}

static void print_regs(const struct ui_fb_regs *r)
{
    int i;

    printf("---- LCD registers (read-only mmap 0x%08x len 0x%x) ----\n",
           UI_FB_REG_PHYS, UI_FB_REG_LEN);
    for (i = 0; i < UI_FB_REG_DUMP_WORDS; i++) {
        const unsigned off = UI_FB_REG_DUMP_OFF + (unsigned) i * 4u;
        printf("  [0x500b%03x] = 0x%08x\n", off, r->dump[i]);
    }
    printf("  base_raw (0x500b0920) = 0x%08x\n", r->base_raw);
    printf("  word_924 (0x500b0924) = 0x%08x\n", r->word_924);
    printf("  size_a   (0x500b0928) = 0x%08x\n", r->size_a);
    printf("  size_b   (0x500b092c) = 0x%08x\n", r->size_b);
}

int main(void)
{
    struct ui_fb fb;
    struct ui_fb_regs regs;
    static uint8_t block0[UI_FB_BLK_W * UI_FB_BLK_H * UI_FB_BPP];
    char err[256];
    long long t0, t1, t_init, t_refresh;
    int rc, n, i;

    signal(SIGALRM, on_alarm);
    alarm(15);
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    printf("[test] ui_fb_test start (480x800 BGRA, %dx%d blocks of %dx%d = %d blocks)\n",
           UI_FB_COLS, UI_FB_ROWS, UI_FB_BLK_W, UI_FB_BLK_H, UI_FB_NUM_BLOCKS);

    /* 1) probe：读寄存器 + 校验（不映射窗口） */
    memset(err, 0, sizeof(err));
    rc = ui_fb_probe(&regs, err, sizeof(err));
    print_regs(&regs);
    if (rc != UI_FB_OK) {
        printf("[test] probe FAILED rc=%d: %s\n", rc, err[0] ? err : "(no detail)");
        printf("[test] base check: raw=0x%08x aligned=%s nonzero=%s\n",
               regs.base_raw,
               ((regs.base_raw & 0xfffu) == 0) ? "yes" : "no",
               (regs.base_raw != 0) ? "yes" : "no");
        printf("[test] done (fail)\n");
        return 2;
    }
    printf("[test] probe OK: base=0x%08x (page aligned), %dx%d "
           "(raw width=%d height=%d, fields: %s)\n",
           regs.base, regs.width, regs.height,
           regs.width_encoded, regs.height_encoded, regs.encoding);

    /* 2) open：再次 probe + 只读 mmap UI 窗口 */
    memset(err, 0, sizeof(err));
    rc = ui_fb_open(&fb, err, sizeof(err));
    if (rc != UI_FB_OK) {
        printf("[test] open FAILED rc=%d: %s\n", rc, err[0] ? err : "(no detail)");
        printf("[test] done (fail)\n");
        return 2;
    }
    printf("[test] open OK: phys=0x%08x vaddr=%p map_len=%lu (window=%d bytes, "
           "stride=%d, %dx%d)\n",
           fb.base_phys, fb.fb_map, (unsigned long) fb.fb_map_len,
           UI_FB_SIZE, fb.stride, fb.width, fb.height);

    /* 3) 分块哈希：init -> sleep -> refresh */
    t0 = now_us();
    rc = ui_fb_hash_init(&fb);
    t1 = now_us();
    t_init = t1 - t0;
    if (rc != UI_FB_OK) {
        printf("[test] hash_init FAILED rc=%d\n", rc);
        ui_fb_close(&fb);
        return 3;
    }
    printf("[test] hash_init OK: %d blocks in %lld us (word mix, %dx%d/block)\n",
           UI_FB_NUM_BLOCKS, t_init, UI_FB_BLK_W, UI_FB_BLK_H);

    usleep(300 * 1000); /* 300ms：期间 UI 可能不变 */

    t0 = now_us();
    n = ui_fb_hash_refresh(&fb);
    t1 = now_us();
    t_refresh = t1 - t0;
    if (n < 0) {
        printf("[test] hash_refresh FAILED rc=%d\n", n);
        ui_fb_close(&fb);
        return 3;
    }
    printf("[test] hash_refresh after 300ms: changed=%d blocks in %lld us\n",
           n, t_refresh);
    if (n > 0) {
        const uint16_t *list = ui_fb_changed_list(&fb);
        printf("[test] changed block list:");
        for (i = 0; i < n && i < 32; i++) printf(" %u", (unsigned) list[i]);
        if (n > 32) printf(" ...");
        printf("\n");
    }
    /* 连跑 20 次扫描，测稳定耗时（UI 一般不变，changed 应为 0） */
    {
        long long bmin = 0, bsum = 0, bmax = 0, b;
        int it, chg_sum = 0;
        for (it = 0; it < 20; it++) {
            t0 = now_us();
            n = ui_fb_hash_refresh(&fb);
            t1 = now_us();
            b = t1 - t0;
            if (it == 0 || b < bmin) bmin = b;
            if (b > bmax) bmax = b;
            bsum += b;
            if (n > 0) chg_sum += n;
        }
        printf("[test] bench 20 scans: min=%lld avg=%lld max=%lld us, changed_total=%d\n",
               bmin, bsum / 20, bmax, chg_sum);
    }
    printf("[test] bitmap:");
    {
        const uint8_t *bm = ui_fb_changed_bitmap(&fb);
        for (i = 0; i < UI_FB_BITMAP_BYTES; i++) printf(" %02x", (unsigned) bm[i]);
        printf("\n");
    }
    printf("[test] block0 hash=0x%08x (changed=%d)\n",
           ui_fb_block_hash(&fb, 0), ui_fb_block_changed(&fb, 0));

    /* 4) 读块 0 前 8 个像素（内存顺序 B,G,R,X） */
    memset(block0, 0, sizeof(block0));
    rc = ui_fb_read_block_bgra(&fb, 0, block0);
    if (rc != UI_FB_OK) {
        printf("[test] read_block_bgra(0) FAILED rc=%d\n", rc);
    } else {
        printf("[test] block0 first 8 pixels (x=0..7,y=0), RGBA decoded, raw B,G,R,X:\n");
        for (i = 0; i < 8; i++) {
            const uint8_t b = block0[i * 4 + 0];
            const uint8_t g = block0[i * 4 + 1];
            const uint8_t r = block0[i * 4 + 2];
            const uint8_t x = block0[i * 4 + 3];
            printf("  px%d: R=%3u G=%3u B=%3u X=%3u  raw=%02x %02x %02x %02x\n",
                   i, (unsigned) r, (unsigned) g, (unsigned) b, (unsigned) x,
                   (unsigned) b, (unsigned) g, (unsigned) r, (unsigned) x);
        }
        /* RGB 转换辅助抽查第一个像素 */
        {
            static uint8_t block0_rgb[UI_FB_BLK_W * UI_FB_BLK_H * 3];
            if (ui_fb_read_block_rgb(&fb, 0, block0_rgb) == UI_FB_OK) {
                printf("[test] block0 rgb px0: R=%u G=%u B=%u\n",
                       (unsigned) block0_rgb[0], (unsigned) block0_rgb[1],
                       (unsigned) block0_rgb[2]);
            }
        }
    }

    ui_fb_close(&fb);
    printf("[test] closed, mmap released\n");
    printf("[test] done (ok)\n");
    return 0;
}
