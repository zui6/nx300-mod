/* ui_alpha_probe.c —— 判断 UI framebuffer 第 4 字节是否是真实 alpha（只读） */
#include <stdio.h>
#include <string.h>
#include "ui_fb.h"

int main(void)
{
    struct ui_fb fb;
    char err[160];
    int rc, x, y;
    unsigned long total = 0, a0 = 0, a255 = 0, semi = 0, semi_unpremul = 0, shown = 0;
    unsigned long a0_rgbnz = 0, a0_sum = 0, a255_sum = 0;

    rc = ui_fb_open(&fb, err, sizeof(err));
    if (rc != UI_FB_OK) { printf("open failed: %s\n", err); return 1; }
    for (y = 0; y < fb.height; y++) {
        const unsigned char *row = (const unsigned char *) fb.fb_map +
                                   (size_t) y * (size_t) fb.stride;
        for (x = 0; x < fb.width; x++) {
            const unsigned char b = row[x * 4 + 0];
            const unsigned char g = row[x * 4 + 1];
            const unsigned char r = row[x * 4 + 2];
            const unsigned char a = row[x * 4 + 3];
            const unsigned mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
            total++;
            if (a == 0) {
                a0++;
                if (r || g || b) a0_rgbnz++;
                a0_sum += r + g + b;
            }
            else if (a == 255) { a255++; a255_sum += r + g + b; }
            else {
                semi++;
                if (mx > a) semi_unpremul++;
                if (shown < 12 && (x % 37 == 0)) {
                    printf("  semi px (%d,%d) B=%u G=%u R=%u A=%u max=%u\n",
                           x, y, b, g, r, a, mx);
                    shown++;
                }
            }
        }
    }
    printf("total=%lu a0=%lu a255=%lu semi=%lu semi_with_max_gt_a=%lu\n",
           total, a0, a255, semi, semi_unpremul);
    printf("a0_rgb_nonzero=%lu a0_avg_rgb_sum=%lu a255_avg_rgb_sum=%lu\n",
           a0_rgbnz, a0 ? a0_sum / a0 : 0, a255 ? a255_sum / a255 : 0);
    ui_fb_close(&fb);
    return 0;
}
