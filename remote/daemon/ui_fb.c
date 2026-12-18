/*
 * ui_fb.c —— 直接 mmap 相机 UI 帧缓冲 + 分块哈希（原型，不接入 daemon）
 *
 * 安全说明见 ui_fb.h。这里只映射两段已知安全的物理内存：
 *   1) 0x500b0000 起的 LCD 寄存器页（0x1000，只读）
 *   2) 从 0x500b0920 读出的 UI 窗口基址（严格校验后只读映射 480x800x4）
 * 绝不扫描其它 /dev/mem 区域。
 */

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#include "ui_fb.h"

#define UI_FB_DEV_MEM "/dev/mem"

/* 基址合理范围：文档已确认值 0xdf480000 / 0xdef00000 在 3.7GB 附近（DRIMe IV
 * 的 DDR 映射在 0x80000000 以上），所以不能按任务示例里 0x40000000 封顶；
 * 取 [0x10000000, 0xF0000000)，并要求 base + 1,536,000 不越过上界。 */
#define UI_FB_BASE_MIN 0x10000000u
#define UI_FB_BASE_MAX 0xF0000000u

static void set_err(char *err, size_t errlen, const char *fmt, ...)
{
    va_list ap;

    if (err == NULL || errlen == 0) return;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
}

static size_t page_size(void)
{
    long v = sysconf(_SC_PAGE_SIZE);
    return (v > 0) ? (size_t) v : 4096u;
}

/* 小端 32 位读取，不依赖对齐/宿主字节序 */
static uint32_t rd32le_v(const volatile uint8_t *p)
{
    return (uint32_t) p[0] | ((uint32_t) p[1] << 8) |
           ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
}

/* 只读映射 0x500b0000 寄存器页并 dump 0x900..0x93c，随即解除映射。 */
static int read_regs_page(struct ui_fb_regs *regs, char *err, size_t errlen)
{
    int fd;
    void *map;
    const volatile uint8_t *p;
    int i;

    fd = open(UI_FB_DEV_MEM, O_RDONLY);
    if (fd < 0) {
        set_err(err, errlen, "open(%s) failed: %s", UI_FB_DEV_MEM, strerror(errno));
        return UI_FB_ERR_OPEN;
    }
    map = mmap(NULL, UI_FB_REG_LEN, PROT_READ, MAP_SHARED, fd,
               (off_t) (uint64_t) UI_FB_REG_PHYS);
    if (map == MAP_FAILED) {
        set_err(err, errlen, "mmap(regs 0x%08x len 0x%x) failed: %s",
                UI_FB_REG_PHYS, UI_FB_REG_LEN, strerror(errno));
        close(fd);
        return UI_FB_ERR_MMAP;
    }

    p = (const volatile uint8_t *) map;
    for (i = 0; i < UI_FB_REG_DUMP_WORDS; i++) {
        const uint32_t off = UI_FB_REG_DUMP_OFF + (uint32_t) i * 4u;
        regs->dump[i] = rd32le_v(p + off);
    }

    munmap(map, UI_FB_REG_LEN);
    close(fd);
    return UI_FB_OK;
}

/* 基址校验：非 0、页对齐、在合理物理内存范围、窗口不越界、不与寄存器页重叠。 */
static int validate_base(uint32_t base, char *err, size_t errlen)
{
    uint64_t end = (uint64_t) base + (uint64_t) UI_FB_SIZE;

    if (base == 0) {
        set_err(err, errlen, "base register is 0");
        return UI_FB_ERR_BASE;
    }
    if ((base & 0xfffu) != 0) {
        set_err(err, errlen, "base 0x%08x is not page aligned", base);
        return UI_FB_ERR_BASE;
    }
    if (base < UI_FB_BASE_MIN || base >= UI_FB_BASE_MAX) {
        set_err(err, errlen, "base 0x%08x out of allowed range [0x%08x, 0x%08x)",
                base, UI_FB_BASE_MIN, UI_FB_BASE_MAX);
        return UI_FB_ERR_BASE;
    }
    if (end > (uint64_t) UI_FB_BASE_MAX) {
        set_err(err, errlen, "window 0x%08x + 0x%x runs past 0x%08x",
                base, UI_FB_SIZE, UI_FB_BASE_MAX);
        return UI_FB_ERR_BASE;
    }
    if (base < UI_FB_REG_PHYS + UI_FB_REG_LEN &&
        end > (uint64_t) UI_FB_REG_PHYS) {
        set_err(err, errlen, "window 0x%08x overlaps LCD register page", base);
        return UI_FB_ERR_BASE;
    }
    return UI_FB_OK;
}

/*
 * 尺寸编码解析。
 *
 * 文档实测：0x500b0928 处 0x01de = 478 编码 480 宽，0x0320 = 800 是高度。
 * 寄存器排布存在几种可能（文档记录不一定完整），这里按 16 位半字枚举
 * 0x928 / 0x92c 的四个半字 (lo/hi)，只要存在一组「宽字段 + 高度字段」能
 * 对应到 480x800 就接受，并记录实际来源：
 *   - 宽字段原始值 478（文档 0x01de，视作 width-2 编码）、479（width-1）、
 *     480（width） 一律映射到 480；
 *   - 高度字段原始值 799（height-1）或 800（0x0320）映射到 800。
 * 其它任何值都判失败，不会将错就错去 mmap。
 */
struct size_field {
    const char *name;
    unsigned val;
};

static int width_from_raw(unsigned v)
{
    if (v == 478u || v == 479u || v == 480u) return UI_FB_WIDTH;
    return 0;
}

static int height_from_raw(unsigned v)
{
    if (v == 799u || v == 800u) return UI_FB_HEIGHT;
    return 0;
}

static int parse_size(const struct ui_fb_regs *regs,
                      int *width, int *height,
                      int *width_enc, int *height_enc,
                      char *encoding, size_t encoding_len,
                      char *err, size_t errlen)
{
    const uint32_t a = regs->size_a;
    const uint32_t b = regs->size_b;
    struct size_field f[4];
    int wi, hi;

    f[0].name = "0x928.lo"; f[0].val = a & 0xffffu;
    f[1].name = "0x928.hi"; f[1].val = (a >> 16) & 0xffffu;
    f[2].name = "0x92c.lo"; f[2].val = b & 0xffffu;
    f[3].name = "0x92c.hi"; f[3].val = (b >> 16) & 0xffffu;

    for (wi = 0; wi < 4; wi++) {
        const int w = width_from_raw(f[wi].val);
        if (!w) continue;
        for (hi = 0; hi < 4; hi++) {
            const int h = height_from_raw(f[hi].val);
            if (hi == wi || !h) continue;

            *width = w;
            *height = h;
            *width_enc = (int) f[wi].val;
            *height_enc = (int) f[hi].val;
            snprintf(encoding, encoding_len, "w=%s h=%s", f[wi].name, f[hi].name);
            return UI_FB_OK;
        }
    }

    set_err(err, errlen,
            "unexpected size registers: 0x928=0x%08x 0x92c=0x%08x "
            "(expected 480x800, raw width 478/479/480 and height 799/800)",
            a, b);
    return UI_FB_ERR_SIZE;
}

int ui_fb_probe(struct ui_fb_regs *regs, char *err, size_t errlen)
{
    int rc, w, h, we, he;
    char enc[32];

    if (regs == NULL) {
        set_err(err, errlen, "regs is NULL");
        return UI_FB_ERR_ARG;
    }
    memset(regs, 0, sizeof(*regs));

    rc = read_regs_page(regs, err, errlen);
    if (rc != UI_FB_OK) return rc;

    regs->base_raw = regs->dump[(UI_FB_REG_BASE_OFF - UI_FB_REG_DUMP_OFF) / 4];
    regs->word_924 = regs->dump[(0x924u - UI_FB_REG_DUMP_OFF) / 4];
    regs->size_a   = regs->dump[(UI_FB_REG_SIZE_OFF - UI_FB_REG_DUMP_OFF) / 4];
    regs->size_b   = regs->dump[(UI_FB_REG_SIZE2_OFF - UI_FB_REG_DUMP_OFF) / 4];

    rc = validate_base(regs->base_raw, err, errlen);
    if (rc != UI_FB_OK) return rc;

    memset(enc, 0, sizeof(enc));
    rc = parse_size(regs, &w, &h, &we, &he, enc, sizeof(enc), err, errlen);
    if (rc != UI_FB_OK) return rc;

    regs->base = regs->base_raw;
    regs->width = w;
    regs->height = h;
    regs->width_encoded = we;
    regs->height_encoded = he;
    snprintf(regs->encoding, sizeof(regs->encoding), "%s", enc);
    return UI_FB_OK;
}

int ui_fb_open(struct ui_fb *fb, char *err, size_t errlen)
{
    int rc, fd;
    size_t page, map_len;
    void *map, *rmap;

    if (fb == NULL) {
        set_err(err, errlen, "fb is NULL");
        return UI_FB_ERR_ARG;
    }
    memset(fb, 0, sizeof(*fb));

    rc = ui_fb_probe(&fb->regs, err, errlen);
    if (rc != UI_FB_OK) return rc;

    page = page_size();
    map_len = ((size_t) UI_FB_SIZE + page - 1u) / page * page;

    fd = open(UI_FB_DEV_MEM, O_RDONLY);
    if (fd < 0) {
        set_err(err, errlen, "open(%s) failed: %s", UI_FB_DEV_MEM, strerror(errno));
        return UI_FB_ERR_OPEN;
    }
    rmap = mmap(NULL, UI_FB_REG_LEN, PROT_READ, MAP_SHARED, fd,
                (off_t) (uint64_t) UI_FB_REG_PHYS);
    if (rmap == MAP_FAILED) {
        set_err(err, errlen, "mmap(regs 0x%08x) failed: %s",
                UI_FB_REG_PHYS, strerror(errno));
        close(fd);
        return UI_FB_ERR_MMAP;
    }
    map = mmap(NULL, map_len, PROT_READ, MAP_SHARED, fd,
               (off_t) (uint64_t) fb->regs.base);
    if (map == MAP_FAILED) {
        set_err(err, errlen, "mmap(fb 0x%08x len %lu) failed: %s",
                fb->regs.base, (unsigned long) map_len, strerror(errno));
        munmap(rmap, UI_FB_REG_LEN);
        close(fd);
        return UI_FB_ERR_MMAP;
    }
    close(fd);

    fb->reg_map = rmap;
    fb->reg_map_len = UI_FB_REG_LEN;
    fb->fb_map = map;
    fb->fb_map_len = map_len;
    fb->base_phys = fb->regs.base;
    fb->width = fb->regs.width;
    fb->height = fb->regs.height;
    fb->stride = fb->width * UI_FB_BPP;
    return UI_FB_OK;
}

int ui_fb_follow(struct ui_fb *fb, char *err, size_t errlen)
{
    uint32_t base;
    size_t page, map_len;
    void *map;
    int fd, rc;

    if (fb == NULL || fb->reg_map == NULL || fb->fb_map == NULL) {
        set_err(err, errlen, "ui_fb_follow: not open");
        return UI_FB_ERR_ARG;
    }
    base = rd32le_v((const volatile uint8_t *) fb->reg_map + UI_FB_REG_BASE_OFF);
    if (base == fb->base_phys) return 0;

    /* 显示控制器双缓冲：0xdf300000 / 0xdf480000 来回翻。两块的映射都留着，
     * 只切换指针；哈希基线不重置（基线是上一帧内容，换了缓冲也能按内容差分）。 */
    if (fb->alt_map != NULL && base == fb->alt_base) {
        void *tm = fb->fb_map;
        size_t tl = fb->fb_map_len;
        uint32_t tb = fb->base_phys;

        fb->fb_map = fb->alt_map;
        fb->fb_map_len = fb->alt_map_len;
        fb->base_phys = fb->alt_base;
        fb->alt_map = tm;
        fb->alt_map_len = tl;
        fb->alt_base = tb;
        return 1;
    }

    rc = validate_base(base, err, errlen);
    if (rc != UI_FB_OK) return rc;

    page = page_size();
    map_len = ((size_t) UI_FB_SIZE + page - 1u) / page * page;
    fd = open(UI_FB_DEV_MEM, O_RDONLY);
    if (fd < 0) {
        set_err(err, errlen, "open(%s) failed: %s", UI_FB_DEV_MEM, strerror(errno));
        return UI_FB_ERR_OPEN;
    }
    map = mmap(NULL, map_len, PROT_READ, MAP_SHARED, fd, (off_t) (uint64_t) base);
    close(fd);
    if (map == MAP_FAILED) {
        set_err(err, errlen, "mmap(new fb 0x%08x) failed: %s", base, strerror(errno));
        return UI_FB_ERR_MMAP;
    }

    /* 新地址：把当前映射降级为 alt（用于来回切），旧的 alt 释放 */
    if (fb->alt_map != NULL) {
        munmap(fb->alt_map, fb->alt_map_len);
    }
    fb->alt_map = fb->fb_map;
    fb->alt_map_len = fb->fb_map_len;
    fb->alt_base = fb->base_phys;
    fb->fb_map = map;
    fb->fb_map_len = map_len;
    fb->base_phys = base;
    return 1;
}

void ui_fb_close(struct ui_fb *fb)
{
    if (fb == NULL) return;
    if (fb->fb_map != NULL && fb->fb_map != MAP_FAILED) {
        munmap(fb->fb_map, fb->fb_map_len);
    }
    if (fb->alt_map != NULL && fb->alt_map != MAP_FAILED) {
        munmap(fb->alt_map, fb->alt_map_len);
    }
    if (fb->reg_map != NULL && fb->reg_map != MAP_FAILED) {
        munmap(fb->reg_map, fb->reg_map_len);
    }
    fb->reg_map = NULL;
    fb->reg_map_len = 0;
    fb->fb_map = NULL;
    fb->fb_map_len = 0;
    fb->alt_map = NULL;
    fb->alt_map_len = 0;
    fb->alt_base = 0;
    fb->base_phys = 0;
    fb->has_prev = 0;
    fb->n_changed = 0;
}

/* ---- 分块哈希：32 位字混合（不再逐字节乘 FNV，实测快约 4~8 倍） ---- */

static uint32_t block_hash(const struct ui_fb *fb, int blk)
{
    const int bx = blk % UI_FB_COLS;
    const int by = blk / UI_FB_COLS;
    const volatile uint8_t *base = (const volatile uint8_t *) fb->fb_map +
                                   (size_t) by * UI_FB_BLK_H * (size_t) fb->stride +
                                   (size_t) bx * UI_FB_BLK_W * UI_FB_BPP;
    uint32_t rowbuf[UI_FB_BLK_W] __attribute__((aligned(16)));
    int r, c;

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    {
        uint32x4_t acc = vdupq_n_u32(0);
        uint32x4_t mix = vdupq_n_u32(0x9e3779b9u);
        uint32_t la[4], lb[4], h = 0x811c9dc5u;

        for (r = 0; r < UI_FB_BLK_H; r++) {
            /* volatile：X 可能同时在写这块物理内存，强制每次都真的从映射内存读 */
            const volatile uint8_t *src =
                (const volatile uint8_t *) (base + (size_t) r * (size_t) fb->stride);
            memcpy(rowbuf, (const void *) src, UI_FB_BLK_W * UI_FB_BPP);
            for (c = 0; c < UI_FB_BLK_W; c += 4) {
                uint32x4_t v = vld1q_u32(rowbuf + c);
                acc = vaddq_u32(acc, v);
                mix = veorq_u32(vorrq_u32(vshlq_n_u32(mix, 7),
                                          vshrq_n_u32(mix, 25)), v);
            }
        }
        vst1q_u32(la, acc);
        vst1q_u32(lb, mix);
        for (c = 0; c < 4; c++) {
            h = ((h + la[c]) * 16777619u) ^ lb[c];
        }
        return h;
    }
#else
    {
        uint32_t a = 0x811c9dc5u, b = 0x9e3779b9u;

        for (r = 0; r < UI_FB_BLK_H; r++) {
            const volatile uint8_t *src =
                (const volatile uint8_t *) (base + (size_t) r * (size_t) fb->stride);
            memcpy(rowbuf, (const void *) src, UI_FB_BLK_W * UI_FB_BPP);
            for (c = 0; c < UI_FB_BLK_W; c++) {
                const uint32_t w = rowbuf[c];
                a += w;
                b = ((b << 7) | (b >> 25)) ^ w;
            }
        }
        return a ^ (b * 2654435761u);
    }
#endif
}

int ui_fb_hash_init(struct ui_fb *fb)
{
    int i;

    if (fb == NULL || fb->fb_map == NULL) return UI_FB_ERR_ARG;

    for (i = 0; i < UI_FB_NUM_BLOCKS; i++) {
        fb->hashes[i] = block_hash(fb, i);
    }
    memset(fb->changed_bits, 0, sizeof(fb->changed_bits));
    memset(fb->changed_list, 0, sizeof(fb->changed_list));
    fb->n_changed = 0;
    fb->has_prev = 1;
    return UI_FB_OK;
}

int ui_fb_hash_refresh(struct ui_fb *fb)
{
    int i, n = 0;

    if (fb == NULL || fb->fb_map == NULL) return UI_FB_ERR_ARG;
    if (!fb->has_prev) {
        int rc = ui_fb_hash_init(fb);
        return (rc != UI_FB_OK) ? rc : 0;
    }

    memset(fb->changed_bits, 0, sizeof(fb->changed_bits));
    for (i = 0; i < UI_FB_NUM_BLOCKS; i++) {
        const uint32_t h = block_hash(fb, i);
        if (h != fb->hashes[i]) {
            fb->hashes[i] = h;
            fb->changed_bits[i >> 3] |= (uint8_t) (1u << (i & 7));
            fb->changed_list[n++] = (uint16_t) i;
        }
    }
    fb->n_changed = n;
    return n;
}

int ui_fb_changed_count(const struct ui_fb *fb)
{
    return (fb != NULL) ? fb->n_changed : 0;
}

int ui_fb_block_changed(const struct ui_fb *fb, int blk)
{
    if (fb == NULL || blk < 0 || blk >= UI_FB_NUM_BLOCKS) return 0;
    return (fb->changed_bits[blk >> 3] >> (blk & 7)) & 1;
}

const uint8_t *ui_fb_changed_bitmap(const struct ui_fb *fb)
{
    return (fb != NULL) ? fb->changed_bits : NULL;
}

const uint16_t *ui_fb_changed_list(const struct ui_fb *fb)
{
    return (fb != NULL) ? fb->changed_list : NULL;
}

uint32_t ui_fb_block_hash(const struct ui_fb *fb, int blk)
{
    if (fb == NULL || blk < 0 || blk >= UI_FB_NUM_BLOCKS) return 0;
    return fb->hashes[blk];
}

/* ---- 像素读取辅助：内存顺序 B,G,R,X ---- */

int ui_fb_read_row_bgra(const struct ui_fb *fb, int y, int x, int w, uint8_t *dst)
{
    const volatile uint8_t *src;

    if (fb == NULL || fb->fb_map == NULL || dst == NULL) return UI_FB_ERR_ARG;
    if (y < 0 || y >= fb->height || x < 0 || w <= 0 || x + w > fb->width) {
        return UI_FB_ERR_ARG;
    }
    src = (const volatile uint8_t *) fb->fb_map +
          (size_t) y * (size_t) fb->stride + (size_t) x * UI_FB_BPP;
    memcpy(dst, (const void *) src, (size_t) w * UI_FB_BPP);
    return UI_FB_OK;
}

int ui_fb_read_block_bgra(const struct ui_fb *fb, int blk, uint8_t *dst)
{
    int bx, by, r;

    if (fb == NULL || fb->fb_map == NULL || dst == NULL) return UI_FB_ERR_ARG;
    if (blk < 0 || blk >= UI_FB_NUM_BLOCKS) return UI_FB_ERR_ARG;

    bx = blk % UI_FB_COLS;
    by = blk / UI_FB_COLS;
    for (r = 0; r < UI_FB_BLK_H; r++) {
        const volatile uint8_t *src =
            (const volatile uint8_t *) fb->fb_map +
            (size_t) (by * UI_FB_BLK_H + r) * (size_t) fb->stride +
            (size_t) bx * UI_FB_BLK_W * UI_FB_BPP;
        memcpy(dst + (size_t) r * UI_FB_BLK_W * UI_FB_BPP,
               (const void *) src, UI_FB_BLK_W * UI_FB_BPP);
    }
    return UI_FB_OK;
}

int ui_fb_read_block_rgb(const struct ui_fb *fb, int blk, uint8_t *dst)
{
    uint8_t rowbuf[UI_FB_BLK_W * UI_FB_BPP];
    int bx, by, r, x;
    int rc;

    if (fb == NULL || fb->fb_map == NULL || dst == NULL) return UI_FB_ERR_ARG;
    if (blk < 0 || blk >= UI_FB_NUM_BLOCKS) return UI_FB_ERR_ARG;

    bx = blk % UI_FB_COLS;
    by = blk / UI_FB_COLS;
    for (r = 0; r < UI_FB_BLK_H; r++) {
        uint8_t *drow = dst + (size_t) r * UI_FB_BLK_W * 3;
        rc = ui_fb_read_row_bgra(fb, by * UI_FB_BLK_H + r,
                                 bx * UI_FB_BLK_W, UI_FB_BLK_W, rowbuf);
        if (rc != UI_FB_OK) return rc;
        for (x = 0; x < UI_FB_BLK_W; x++) {
            const uint8_t *p = rowbuf + x * UI_FB_BPP; /* B,G,R,X */
            drow[x * 3 + 0] = p[2]; /* R */
            drow[x * 3 + 1] = p[1]; /* G */
            drow[x * 3 + 2] = p[0]; /* B */
        }
    }
    return UI_FB_OK;
}
