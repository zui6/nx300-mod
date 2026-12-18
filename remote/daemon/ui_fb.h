#ifndef UI_FB_H_INCLUDED
#define UI_FB_H_INCLUDED

/*
 * ui_fb —— 直接 mmap 相机 UI 帧缓冲（原型模块，尚未接入 daemon）
 *
 * 背景（见 nx300-params-reverse-engineering.md「显示层备忘」）：
 *   LCD 控制器 drime4_lcd 寄存器在 0x500b0000；其中 0x500b0920 是 UI 窗口
 *   物理基址（示例 0xdf480000），0x500b0928 起是尺寸编码。UI 层是
 *   480x800 BGRA（内存顺序 B,G,R,X），stride 1920。每次开机基址可能变，
 *   所以运行时从寄存器现读，绝不 mmap 任意地址。
 *
 * 安全约束：
 *   - 只通过 /dev/mem mmap 两段：0x500b0000 起的 0x1000 寄存器页，以及
 *     从寄存器读出并严格校验后的 UI 窗口（480x800x4 = 1,536,000 字节）。
 *   - 两段都是 PROT_READ | MAP_SHARED，不写任何像素/寄存器。
 *   - 不额外分配 1.5MB 整屏副本：直接读映射内存；只有哈希基线数组
 *     (1500 * 4B)、变化位图 (188B)、变化块列表 (1500 * 2B) 和一块 64B 的小栈缓冲。
 *   - 读块按行 memcpy 到 320B 小缓冲再哈希，避免大 memcpy 峰值。
 *
 * 线程安全：无全局状态（除 libc），同一 struct ui_fb 不要并发使用。
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- LCD 寄存器页 ---- */
#define UI_FB_REG_PHYS        0x500b0000u  /* drime4_lcd 寄存器页起始 */
#define UI_FB_REG_LEN         0x1000u      /* 已知安全读取范围 */
#define UI_FB_REG_BASE_OFF    0x920u       /* UI 窗口物理基址 */
#define UI_FB_REG_SIZE_OFF    0x928u       /* 尺寸编码（第一字） */
#define UI_FB_REG_SIZE2_OFF   0x92cu       /* 尺寸编码（第二字，可能不用） */
#define UI_FB_REG_DUMP_OFF    0x900u       /* 诊断用 dump 起点 */
#define UI_FB_REG_DUMP_WORDS  16           /* dump 0x900..0x93c */

/* ---- UI 帧缓冲布局 ---- */
#define UI_FB_WIDTH           480
#define UI_FB_HEIGHT          800
#define UI_FB_BPP             4            /* 每像素 4 字节：B,G,R,X */
#define UI_FB_STRIDE          (UI_FB_WIDTH * UI_FB_BPP)     /* 1920 */
#define UI_FB_SIZE            (UI_FB_HEIGHT * UI_FB_STRIDE) /* 1,536,000 */

/* ---- 分块：16x16 像素 -> 30 列 x 50 行 = 1500 块（增量更新粒度） ---- */
#define UI_FB_BLK_W           16
#define UI_FB_BLK_H           16
#define UI_FB_BLK_BYTES       (UI_FB_BLK_W * UI_FB_BLK_H * UI_FB_BPP) /* 1024 */
#define UI_FB_COLS            (UI_FB_WIDTH / UI_FB_BLK_W)   /* 30 */
#define UI_FB_ROWS            (UI_FB_HEIGHT / UI_FB_BLK_H)  /* 50 */
#define UI_FB_NUM_BLOCKS      (UI_FB_COLS * UI_FB_ROWS)     /* 1500 */
#define UI_FB_BITMAP_BYTES    ((UI_FB_NUM_BLOCKS + 7) / 8)  /* 188 */

/* ---- 返回码 ---- */
enum {
    UI_FB_OK       = 0,
    UI_FB_ERR_ARG  = -1,   /* 参数/状态不合法 */
    UI_FB_ERR_OPEN = -2,   /* 打开 /dev/mem 失败 */
    UI_FB_ERR_MMAP = -3,   /* mmap 失败 */
    UI_FB_ERR_BASE = -4,   /* 基址寄存器校验失败 */
    UI_FB_ERR_SIZE = -5    /* 尺寸寄存器校验失败 */
};

/* 寄存器原始值与解析结果。probe 失败时 raw 字段仍会尽量填好，方便上机诊断。 */
struct ui_fb_regs {
    uint32_t dump[UI_FB_REG_DUMP_WORDS]; /* 0x900..0x93c 小端 32 位字 */
    uint32_t base_raw;      /* 0x920 原始值 */
    uint32_t word_924;      /* 0x924 原始值（诊断） */
    uint32_t size_a;        /* 0x928 原始值 */
    uint32_t size_b;        /* 0x92c 原始值 */
    uint32_t base;          /* 校验通过的窗口物理基址 */
    int width;              /* 校验通过后为 480 */
    int height;             /* 校验通过后为 800 */
    int width_encoded;      /* 寄存器里实际读到的宽度字段（如 478） */
    int height_encoded;     /* 寄存器里实际读到的高度字段（如 800） */
    char encoding[32];      /* 尺寸字段来源说明，如 "w=0x928.hi h=0x92c.lo" */
};

struct ui_fb {
    struct ui_fb_regs regs;
    void *reg_map;          /* 常驻的 LCD 寄存器页映射（用于跟随窗口基址变化） */
    size_t reg_map_len;     /* 0x1000 */
    void *fb_map;           /* 当前显示中的 UI 窗口只读映射（非 NULL 表示已打开） */
    size_t fb_map_len;      /* 映射长度（页对齐） */
    void *alt_map;          /* 双缓冲的另一块窗口映射（切换时互换，省得反复 mmap） */
    size_t alt_map_len;
    uint32_t alt_base;
    uint32_t base_phys;     /* 实际映射的物理基址 */
    int width;
    int height;
    int stride;
    uint32_t hashes[UI_FB_NUM_BLOCKS];              /* 1500 * 4B 基线哈希 */
    uint8_t changed_bits[UI_FB_BITMAP_BYTES];       /* 1500 bit 位图 */
    uint16_t changed_list[UI_FB_NUM_BLOCKS];        /* 变化块索引列表 */
    int n_changed;                                  /* 最近一次 refresh 的变化块数 */
    int has_prev;                                   /* 是否已有基线 */
};

/*
 * 只读映射寄存器页，读取并严格校验基址/尺寸。不映射 UI 窗口。
 * 返回 UI_FB_OK 或负错误码；err 里写可读原因（可为 NULL）。
 */
int ui_fb_probe(struct ui_fb_regs *regs, char *err, size_t errlen);

/*
 * 打开 UI 帧缓冲：probe + 校验 + 只读 mmap 窗口（480x800x4，按页取整）。
 * 任一步失败都会清理并返回负错误码；失败时 fb->regs 的原始寄存器值仍可用。
 */
int ui_fb_open(struct ui_fb *fb, char *err, size_t errlen);

/*
 * 检查 0x500b0920 的窗口基址是否变了（显示控制器/ X 会换缓冲，实测见过
 * 0xdf300000 与 0xdf480000 来回切）。变了就校验新基址、重新 mmap 并重置
 * 哈希基线。返回 1=换了缓冲（调用方应整屏重转），0=未变，<0=出错。
 */
int ui_fb_follow(struct ui_fb *fb, char *err, size_t errlen);

/* 解除映射并清空状态。可重复调用。 */
void ui_fb_close(struct ui_fb *fb);

/*
 * 分块哈希（每块 16x16 像素 = 16 行 x 64 字节，32 位字混合）。
 *   ui_fb_hash_init:    计算 1500 块基线哈希，变化计数清零。
 *   ui_fb_hash_refresh: 重算并与基线比较，更新基线；返回变化块数（>=0）
 *                       或负错误码。变化块索引见 changed_list/位图。
 */
int ui_fb_hash_init(struct ui_fb *fb);
int ui_fb_hash_refresh(struct ui_fb *fb);

int ui_fb_changed_count(const struct ui_fb *fb);
int ui_fb_block_changed(const struct ui_fb *fb, int blk);
const uint8_t *ui_fb_changed_bitmap(const struct ui_fb *fb);
const uint16_t *ui_fb_changed_list(const struct ui_fb *fb);
uint32_t ui_fb_block_hash(const struct ui_fb *fb, int blk);

/*
 * 读像素辅助（直接从映射内存读，不复制整屏）：
 *   ui_fb_read_row_bgra:   读某一行片段，dst 为 w*4 字节，内存顺序 B,G,R,X。
 *   ui_fb_read_block_bgra: 读整块到 dst（80*40*4 = 12800 字节），行主序 B,G,R,X。
 *   ui_fb_read_block_rgb:  读整块并转成 RGB888 到 dst（80*40*3 = 9600 字节）。
 * 坐标/块号越界返回 UI_FB_ERR_ARG。
 */
int ui_fb_read_row_bgra(const struct ui_fb *fb, int y, int x, int w, uint8_t *dst);
int ui_fb_read_block_bgra(const struct ui_fb *fb, int blk, uint8_t *dst);
int ui_fb_read_block_rgb(const struct ui_fb *fb, int blk, uint8_t *dst);

#ifdef __cplusplus
}
#endif

#endif /* UI_FB_H_INCLUDED */
