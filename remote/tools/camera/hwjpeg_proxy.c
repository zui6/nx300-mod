/*
 * hwjpeg_proxy.c -- NX300 hardware-JPEG liveview MJPEG proxy
 *
 * 浏览器 <--multipart/x-mixed-replace-- 本程序
 *    - scale=1（网页取景默认）直接读 /dev/mem 三个视频缓冲，用 DRIMe4 硬件 JPEG
 *      (/dev/d4_jpeg + libudd jpeg_encoder) 编码，默认 q70 映射到 q70n（约 20~30 KB/帧）。
 *    - 默认仅走硬件路径：硬件初始化失败直接报错退出；硬件编码失败跳过本帧重试，
 *      绝不自动降级到软件 relay；scale!=1 返回 400。
 *    - 软件 relay 仅手动启用（--sw 或 NX_HW_SW=1）：走旧 mjpeg_proxy 链路，每帧
 *      loopback 请求 daemon 的 /api/v1/liveview/jpeg?q=..&scale=..（支持 scale!=1）。
 *
 * 安全要点（详见 docs/hwjpeg-proxy.md）：
 *   - /dev/mem 只读映射三个已知视频缓冲（800x480 NV12），其它内存一概不碰。
 *   - SMA 输入/输出缓冲固定分配，退出时 SMA_FREE_PHYS 回收；优先 --direct 零拷贝
 *     （bma_virt_to_phys 校验视频缓冲物理地址），失败回退 copy 到 SMA。
 *   - 每帧完整 jpeg_open/init/encoder/deInit/close，不长期占用 /dev/d4_jpeg/IRQ。
 *   - /dev/d4_jpeg 与相机拍照共用、内核无锁：每帧编码前检查 di-camera-app 的 fd
 *     是否打开 /dev/d4_jpeg，是则暂停本帧（不碰硬件）。仍不能消除毫秒级竞态。
 *
 * 用法（位置参数与旧 mjpeg_proxy 兼容）:
 *   hwjpeg_proxy <端口> [默认scale] [默认q] [fps] [daemon端口] [ui] [ui_ms]
 *   例: hwjpeg_proxy 8081 1 70 0 80
 * 额外选项:
 *   --table NAME   强制硬件量化表（q35n/q50n/q60n/q70n/q75n/q80n/q85n ...）
 *   --sw           手动启用软件 relay（不初始化硬件；仅此模式/环境变量可启用软件路径）
 *   --copy         禁用 --direct，走 /dev/mem -> SMA 拷贝
 *   --verbose      每帧日志
 *   --log PATH     日志同时追加写入 PATH（例如 /tmp/hwjpeg_proxy.log）
 *   --settle-ms N  整帧稳定判定窗口毫秒（默认 12；所有采样条带签名连续 N ms
 *                  不变才认为该缓冲这一帧写完）
 *   --sndbuf KB    客户端连接 SO_SNDBUF（默认 256，32..2048）
 *   --selftest     单帧自检：初始化硬件 -> 取一帧稳定视频 -> 硬件编码一次 -> 打印字节数/
 *                  耗时 -> 释放全部资源退出（不监听端口；--out PATH 可保存 JPEG）
 *   --out PATH     --selftest 时把编码出的 JPEG 写到 PATH
 *   --hw-timeout N libudd task[16] 信号量超时单位（默认 2000；内核换算 (N*20)/HZ，
 *                  HZ=200 时 2000 -> 每次等待 1s，一次编码最多两次等待）
 * 环境变量兜底: NX_PROXY_DAEMON_PORT / NX_PROXY_UI / NX_PROXY_UI_MS / NX_HW_SW=1 /
 *               NX_HW_LOG / NX_HW_TIMEOUT / NX_HW_SETTLE_MS
 *
 * 退出: SIGTERM/SIGINT 释放 SMA、关闭 fd、清空映射后退出。
 *
 * 快速移动画面割裂加固（2026-12-19）：
 *   - 旧取帧只看帧尾最后 8KB（24 个字）签名，静默 SETTLE_MS=12ms 就直接 direct
 *     DMA 编码该缓冲。相机写一帧是分段的（之前观测同一缓冲约 40ms 内签名变化
 *     4~5 次，且写入并非只体现在帧尾），快速移动时写入间隔可能超过 12ms，或
 *     尾部先稳定而头/中/色度还在写，半成品帧被硬件编码 -> 水平撕裂/新旧帧拼接。
 *   - 现签名覆盖整帧 8 个分散的 2KB 条带（头/中/尾含 UV，每条带均匀采 16 个
 *     32 位字，共 128 字/缓冲，避免非缓存大读），要求所有条带签名连续稳定
 *     SETTLE_MS（默认 12ms，--settle-ms 可调）才确认完整；3 个缓冲中只取最新
 *     一次变化且已确认完整的缓冲，宁可不发也不编码不稳定缓冲。连接汇总/日志
 *     输出稳定等待耗时、半成品重置次数、被丢弃旧帧数等统计。
 *
 * 首帧卡住排查记录（2026-12-19，对照已验证 D:\nx300work\out\hwjpeg-e2e\hw_mjpeg.c）：
 *   - 帧捕获 / 地址映射 / 编码 task / 量化表 / 发送逻辑与 hw_mjpeg.c 逐行一致，原版本
 *     唯一差异在初始化顺序（曾先 bma_open 再 SMA 分配、direct 模式只分配 OUT）以及
 *     task[16] 沿用了 20000（libudd 内两次 completion 等待各 10s，最坏阻塞 20s）。
 *     客户端已收到 HTTP 头但 10s 内无任何字节，且进程存活未断连，与“卡在硬件编码
 *     completion 等待（>10s）”的形态一致；若期间进程被强杀在 OPEN_IRQ 之后，内核
 *     d4_jpeg_release 不 free_irq，会连带把相机拍照链路卡死直到重启。
 *   - 现版本：初始化顺序/SMA 布局完全对齐 hw_mjpeg.c；task[16] 默认 2000（每次等待
 *     1s，编码失败/超时快速返回并记录，不自动软件 relay）；--verbose/--log 逐帧可观测；
 *     --selftest 先小步验证编码链。
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <dirent.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>

#include "qtables.h"

#define FRAME_W     800
#define FRAME_H     480
#define Y_SIZE      ((unsigned)(FRAME_W * FRAME_H))
#define FRAME_SIZE  ((unsigned)(FRAME_W * FRAME_H * 3 / 2))
#define MAP_LEN     (FRAME_SIZE + 4096u)

#define NUM_BUFS    3
static const unsigned int g_buf_addrs[NUM_BUFS] = {
    0xc6a14000u,
    0xc6db6000u,
    0xc7158000u,
};

#define IN_ALLOC_SIZE   577536u     /* ceil(576000 / 4096) * 4096 */
#define OUT_ALLOC_SIZE  (256u * 1024u)
#define OUT_CAP         ((OUT_ALLOC_SIZE >> 10) - 4u)   /* 252 KB */

#define REQ_MAX     2048
#define TX_CAP      OUT_ALLOC_SIZE

#define SMA_ALLOC               0xc0087305
#define SMA_FREE_PHYS           0xc0047307
#define SMA_GET_ALLOCATED_SIZE  0x80047308
#define SMA_CACHE_FLUSH         0xc0087309

/* 帧签名：整帧 8 个 2KB 条带（等距覆盖 Y/UV），每条带采样 16 个 32 位字 */
#define SIG_BANDS       8
#define SIG_BAND_BYTES  2048u
#define SIG_WORDS_BAND  16
#define SIG_WORDS       (SIG_BANDS * SIG_WORDS_BAND)   /* 128 字/缓冲 */
#define SETTLE_MS_DEF   12

struct sma_info { unsigned int addr; unsigned int size; };

extern int bma_open(void);
extern int bma_close(void);
extern unsigned int bma_virt_to_phys(unsigned int va);
extern int jpeg_open(void);
extern int jpeg_init(void);
extern int jpeg_encoder(uint32_t *task);
extern int jpeg_deInit(void);
extern int jpeg_close(void);

static volatile sig_atomic_t g_stop = 0;

/* ---- 配置 ---- */
static int g_default_scale = 3;
static int g_default_q = 70;
static int g_fps = 25;
static int g_pace_ms = 0;                /* 硬件路径取帧节拍（25fps -> 40ms），在 wait_new_frame 内节流 */
static int g_daemon_port = 80;
static int g_ui = 0;
static int g_ui_ms = 1000;
static int g_force_refresh = 1;
static int g_verbose = 0;
static int g_force_sw = 0;
static int g_allow_direct = 1;
static const struct qtab_set *g_force_table_qs = NULL;
static int g_hw_timeout = 2000;          /* libudd task[16]：2000 -> 每次等待 1s（HZ=200） */
static int g_settle_ms = SETTLE_MS_DEF;  /* 整帧稳定窗口，--settle-ms 可调 */
static int g_sndbuf_kb = 256;            /* 客户端连接 SO_SNDBUF，--sndbuf 可调（KB） */
static int g_selftest = 0;
static const char *g_out_path = NULL;
static const char *g_log_path = NULL;
static FILE *g_log_fp = NULL;
static double g_busy_log_t = 0.0;

/* ---- 硬件状态 ---- */
static int g_direct = 0;
static int g_sma_fd = -1;
static unsigned int g_sma_before = 0;
static unsigned int g_in_phys = 0, g_out_phys = 0;
static void *g_in_va = NULL, *g_out_va = NULL;
static int g_bma_opened = 0;
static int g_mem_fd = -1;
static uint8_t *g_bufs[NUM_BUFS];
static unsigned int g_sig_off[SIG_WORDS];
static uint8_t *g_tx = NULL;            /* cached send buffer */

static const struct qtab_set *g_cur_qt = NULL;
static uint32_t g_qt_y[16] __attribute__((aligned(8)));
static uint32_t g_qt_c[16] __attribute__((aligned(8)));
static uint32_t *g_qtp[4] __attribute__((aligned(8)));

/* ---- 相机进程 /dev/d4_jpeg 占用检测 ---- */
#define MAX_CAM_PIDS 8
static int g_cam_pids[MAX_CAM_PIDS];
static int g_cam_pid_count = 0;
static double g_cam_scan_t = 0.0;

/* ---------------- 小工具 ---------------- */

static double now_sec(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1000000.0;
}

static unsigned long now_us(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (unsigned long)tv.tv_sec * 1000000UL + (unsigned long)tv.tv_usec;
}

static void sleep_ms(int ms)
{
    struct timespec ts;
    if (ms < 0) ms = 0;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static int env_int(const char *name, int fallback)
{
    const char *v = getenv(name);
    if (v == NULL || *v == '\0') return fallback;
    return atoi(v);
}

static void log_msg(const char *fmt, ...)
{
    char buf[1024];
    int n;
    struct timeval tv;
    va_list ap;

    gettimeofday(&tv, NULL);
    n = snprintf(buf, sizeof(buf), "hwjpeg_proxy: [%lu.%03lu] ",
                 (unsigned long)tv.tv_sec, (unsigned long)(tv.tv_usec / 1000));
    if (n < 0) n = 0;
    if (n < (int)sizeof(buf)) {
        va_start(ap, fmt);
        vsnprintf(buf + n, sizeof(buf) - (size_t)n, fmt, ap);
        va_end(ap);
    }
    fprintf(stderr, "%s\n", buf);
    if (g_log_fp) {
        fprintf(g_log_fp, "%s\n", buf);
        fflush(g_log_fp);
    }
}

#define LOG(fmt, ...) log_msg(fmt, ##__VA_ARGS__)

static const struct qtab_set *find_qtab(const char *name)
{
    int i;
    if (name == NULL) return NULL;
    for (i = 0; i < QT_SETS_COUNT; i++)
        if (!strcmp(qt_sets[i].name, name)) return &qt_sets[i];
    return NULL;
}

/* q 参数 -> 硬件量化表（q=70 落到 q70n：约 20~30 KB/帧，50fps 下更省带宽） */
static const struct qtab_set *pick_qtab(int q)
{
    if (g_force_table_qs) return g_force_table_qs;
    if (q <= 42) return find_qtab("q35n");
    if (q <= 56) return find_qtab("q50n");
    if (q <= 68) return find_qtab("q60n");
    if (q <= 70) return find_qtab("q70n");
    if (q <= 78) return find_qtab("q75n");
    if (q <= 84) return find_qtab("q80n");
    return find_qtab("q85n");
}

/* 量化表拷进 8 字节对齐的 u32 数组（硬件寄存器 16 个 u32 = 64 字节，自然顺序） */
static void select_qtab(const struct qtab_set *qs)
{
    g_cur_qt = qs;
    memcpy(g_qt_y, qs->y, 64);
    memcpy(g_qt_c, qs->c, 64);
    g_qtp[0] = g_qt_y;
    g_qtp[1] = g_qt_c;
    g_qtp[2] = NULL;
    g_qtp[3] = NULL;
}

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void print_meminfo(const char *tag)
{
    FILE *f = fopen("/proc/meminfo", "r");
    char line[256];
    if (!f) return;
    fprintf(stderr, "hwjpeg_proxy: [mem %s]", tag);
    while (fgets(line, sizeof(line), f)) {
        if (!strncmp(line, "MemFree:", 8)) {
            size_t n = strlen(line);
            while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
            fprintf(stderr, " %s", line);
        }
    }
    fprintf(stderr, "\n");
    fclose(f);
}

/* ---------------- SMA / BMA ---------------- */

static unsigned int sma_allocated(void)
{
    unsigned int v = 0;
    if (g_sma_fd < 0) return 0;
    if (ioctl(g_sma_fd, SMA_GET_ALLOCATED_SIZE, &v) < 0) return 0;
    return v;
}

static unsigned int sma_alloc(unsigned int size, void **va_out)
{
    struct sma_info info;
    void *va;
    info.addr = 0;
    info.size = size;
    if (ioctl(g_sma_fd, SMA_ALLOC, &info) < 0 || info.addr == 0) {
        LOG("[sma] SMA_ALLOC(%u) failed errno=%d", size, errno);
        return 0;
    }
    /* 与已验证的 hw_mjpeg 同一映射约定：offset 传物理地址 */
    va = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED,
              g_sma_fd, (off_t)info.addr);
    if (va == MAP_FAILED) {
        unsigned int p = info.addr;
        LOG("[sma] mmap(phys=0x%08x,size=%u) failed errno=%d", info.addr, size, errno);
        ioctl(g_sma_fd, SMA_FREE_PHYS, &p);
        return 0;
    }
    *va_out = va;
    return info.addr;
}

static void sma_release(unsigned int phys, void **va, unsigned int size)
{
    if (*va) { munmap(*va, size); *va = NULL; }
    if (phys && g_sma_fd >= 0) {
        unsigned int p = phys;
        int r = ioctl(g_sma_fd, SMA_FREE_PHYS, &p);
        LOG("[sma] SMA_FREE_PHYS(0x%08x) -> %d", phys, r);
    }
}

static int cache_flush(unsigned int phys, unsigned int size)
{
    struct sma_info info;
    info.addr = phys;
    info.size = size;
    return ioctl(g_sma_fd, SMA_CACHE_FLUSH, &info);
}

static void cleanup_all(void)
{
    int i;
    for (i = 0; i < NUM_BUFS; i++) {
        if (g_bufs[i] && g_bufs[i] != MAP_FAILED) {
            munmap(g_bufs[i], MAP_LEN);
        }
        g_bufs[i] = NULL;
    }
    if (g_mem_fd >= 0) { close(g_mem_fd); g_mem_fd = -1; }
    sma_release(g_in_phys, &g_in_va, IN_ALLOC_SIZE);
    sma_release(g_out_phys, &g_out_va, OUT_ALLOC_SIZE);
    g_in_phys = g_out_phys = 0;
    if (g_bma_opened) { bma_close(); g_bma_opened = 0; }
    if (g_sma_fd >= 0) { close(g_sma_fd); g_sma_fd = -1; }
}

/* ---------------- /dev/mem 帧捕获 ---------------- */

static int video_map_open(void)
{
    int i;
    g_mem_fd = open("/dev/mem", O_RDONLY | O_SYNC);
    if (g_mem_fd < 0) {
        LOG("[video] open /dev/mem failed errno=%d", errno);
        return -1;
    }
    for (i = 0; i < NUM_BUFS; i++) {
        unsigned int off = g_buf_addrs[i] & ~4095u;
        void *p = mmap(NULL, MAP_LEN, PROT_READ, MAP_SHARED, g_mem_fd, (off_t)off);
        if (p == MAP_FAILED) {
            LOG("[video] mmap 0x%08x len=%u failed errno=%d",
                g_buf_addrs[i], MAP_LEN, errno);
            for (int j = 0; j < i; j++) { munmap(g_bufs[j], MAP_LEN); g_bufs[j] = NULL; }
            close(g_mem_fd);
            g_mem_fd = -1;
            return -1;
        }
        g_bufs[i] = (uint8_t *)p + (g_buf_addrs[i] - off);
    }
    /* 整帧等距 8 个 2KB 条带（头/中/尾，覆盖 Y 与 UV），每条带内均匀采 16 个字。
       旧版只看最后 8KB 帧尾（24 字），相机分段写帧时其它区域仍在写也会被当成
       完整帧编码，造成快速移动画面撕裂。 */
    {
        int b, j;
        unsigned int words_per_band = SIG_BAND_BYTES / 4u;
        for (b = 0; b < SIG_BANDS; b++) {
            unsigned int byte_off =
                (unsigned int)b * (FRAME_SIZE - SIG_BAND_BYTES) / (SIG_BANDS - 1);
            unsigned int base_word = (byte_off & ~3u) / 4u;
            for (j = 0; j < SIG_WORDS_BAND; j++) {
                unsigned int word = base_word +
                    (unsigned int)(j * (words_per_band - 1u)) / (SIG_WORDS_BAND - 1);
                g_sig_off[b * SIG_WORDS_BAND + j] = word;
            }
        }
    }
    LOG("[video] mapped %d buffers (len=%u) sig_bands=%d strip=%uB words=%d settle_ms=%d",
        NUM_BUFS, MAP_LEN, SIG_BANDS, SIG_BAND_BYTES, SIG_WORDS, g_settle_ms);
    return 0;
}

static unsigned int frame_sig(const uint8_t *p)
{
    const volatile uint32_t *q = (const volatile uint32_t *)p;
    unsigned int h = 0x811c9dc5u;
    int i;
    for (i = 0; i < SIG_WORDS; i++) {
        h ^= q[g_sig_off[i]];
        h *= 16777619u;
    }
    return h;
}

/* uncached /dev/mem -> SMA 的 576000 字节拷贝（仅在非 direct 模式使用） */
static void copy_frame(uint8_t *dst, const uint8_t *src)
{
    const uint32_t *s = (const uint32_t *)src;
    uint32_t *d = (uint32_t *)dst;
    int n = (int)(FRAME_SIZE / 32u);
    __asm__ volatile(
        "1:\n\t"
        "ldmia %0!, {r2-r9}\n\t"
        "stmia %1!, {r2-r9}\n\t"
        "subs %2, %2, #1\n\t"
        "bne 1b\n\t"
        : "+r"(s), "+r"(d), "+r"(n)
        :
        : "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "cc", "memory");
}

/* 帧完成判定：对每个缓冲，整帧多条带签名首次变化后开始稳定计时；等待期间
   签名再次变化说明相机还在分段写入，重置计时并累计 cap_reset_total；连续
   g_settle_ms 毫秒不变才标记 ready。多个缓冲都 ready 时取最新一次变化
   （cap_last_ms 最大）的缓冲，丢弃更旧的；超时不返回任何缓冲（绝不编码半成品）。 */
static unsigned int cap_sig[NUM_BUFS];
static unsigned long cap_first_ms[NUM_BUFS];   /* 本轮变化首次被看到的时间 */
static unsigned long cap_last_ms[NUM_BUFS];    /* 本轮变化最后一次被看到的时间 */
static unsigned char cap_ready[NUM_BUFS];
static int cap_initialized = 0;
static unsigned long g_next_frame_ms = 0;   /* 下一帧允许返回的时间（取帧节拍，持续轮询不断流） */

/* 取帧统计（累计值；连接汇总用连接起始快照做差） */
static unsigned long cap_ok_total;        /* 确认完整并返回的帧数 */
static unsigned long cap_reset_total;     /* 稳定等待期间签名再次变化次数（写入分段迹象） */
static unsigned long cap_skip_total;      /* 多个缓冲就绪时被丢弃的旧帧数 */
static unsigned long cap_timeout_total;   /* wait_new_frame 超时次数 */
static unsigned long cap_last_wait_ms;    /* 最近一次 wait_new_frame 耗时 */
static unsigned long cap_last_latency_ms; /* 最近返回帧：首见变化 -> 确认完整耗时 */

static void capture_reset(void)
{
    int i;
    for (i = 0; i < NUM_BUFS; i++) {
        cap_sig[i] = 0;
        cap_first_ms[i] = 0;
        cap_last_ms[i] = 0;
        cap_ready[i] = 0;
    }
    cap_initialized = 0;
    g_next_frame_ms = 0;
}

static int wait_new_frame(int timeout_ms)
{
    unsigned long start_ms = now_us() / 1000UL;
    unsigned long deadline = start_ms + (unsigned long)timeout_ms;
    int i;
    if (!cap_initialized) {
        for (i = 0; i < NUM_BUFS; i++) cap_sig[i] = frame_sig(g_bufs[i]);
        cap_initialized = 1;
    }
    for (;;) {
        unsigned long now_ms = now_us() / 1000UL;
        int best = -1;
        unsigned long best_last = 0;
        for (i = 0; i < NUM_BUFS; i++) {
            unsigned int s = frame_sig(g_bufs[i]);
            if (s != cap_sig[i]) {
                if (cap_ready[i]) {
                    /* 已确认完整的帧在等发送节拍时又被下一次写入覆盖：
                       算新一帧开始，不计入半成品重置 */
                    cap_ready[i] = 0;
                    cap_first_ms[i] = now_ms;
                } else if (cap_last_ms[i] == 0) {
                    cap_first_ms[i] = now_ms;
                } else {
                    cap_reset_total++;       /* 半成品还在写：重新开始稳定等待 */
                }
                cap_sig[i] = s;
                cap_last_ms[i] = now_ms;
            }
        }
        for (i = 0; i < NUM_BUFS; i++) {
            if (!cap_ready[i] && cap_last_ms[i] != 0 &&
                now_ms >= cap_last_ms[i] + (unsigned long)g_settle_ms) {
                cap_ready[i] = 1;
            }
            if (cap_ready[i]) {
                if (best < 0 || cap_last_ms[i] > best_last) {
                    best = i;
                    best_last = cap_last_ms[i];
                }
            }
        }
        if (best >= 0) {
            /* 发送节拍：未到时间继续轮询（签名持续跟踪，可改用期间更新的完整帧），
               避免在主循环里 sleep 导致稳定计时从“下次唤醒”才开始而掉帧。 */
            if (g_pace_ms > 0 && now_ms < g_next_frame_ms) {
                if (g_stop) return -1;
                sleep_ms(1);
                continue;
            }
            unsigned long lat = now_ms >= cap_first_ms[best] ?
                                now_ms - cap_first_ms[best] : 0;
            for (i = 0; i < NUM_BUFS; i++) {
                if (cap_ready[i] && cap_last_ms[i] <= best_last) {
                    if (i != best) cap_skip_total++;
                    cap_ready[i] = 0;
                    cap_last_ms[i] = 0;
                    cap_first_ms[i] = 0;
                }
            }
            cap_ok_total++;
            cap_last_latency_ms = lat;
            cap_last_wait_ms = now_ms - start_ms;
            if (g_pace_ms > 0) {
                /* 固定节拍网格：以“上次计划时刻 + pace”为下一允许时刻，
                   避免每次都对 now_ms 取整导致逐帧漂移、实际帧率低于设定值。 */
                g_next_frame_ms += (unsigned long)g_pace_ms;
                if (g_next_frame_ms <= now_ms)
                    g_next_frame_ms = now_ms + (unsigned long)g_pace_ms;
            }
            return best;
        }
        if (g_stop || now_ms >= deadline) {
            cap_timeout_total++;
            cap_last_wait_ms = now_ms - start_ms;
            return -1;
        }
        sleep_ms(1);
    }
}

/* ---------------- 相机占用 /dev/d4_jpeg 检测 ---------------- */

static int all_digits(const char *s, size_t maxlen)
{
    size_t n = 0;
    if (!s || !*s) return 0;
    while (s[n]) {
        if (s[n] < '0' || s[n] > '9') return 0;
        n++;
        if (n > maxlen) return 0;
    }
    return 1;
}

static int pid_is_camera(int pid)
{
    char path[48], comm[64];
    FILE *f;
    size_t n;
    snprintf(path, sizeof(path), "/proc/%d/comm", pid);
    f = fopen(path, "r");
    if (!f) return 0;
    if (!fgets(comm, sizeof(comm), f)) { fclose(f); return 0; }
    fclose(f);
    n = strlen(comm);
    while (n && (comm[n - 1] == '\n' || comm[n - 1] == '\r')) comm[--n] = 0;
    return strstr(comm, "di-camera-app") != NULL;
}

static void scan_camera_pids(void)
{
    DIR *d = opendir("/proc");
    struct dirent *de;
    g_cam_pid_count = 0;
    g_cam_scan_t = now_sec();
    if (!d) return;
    while ((de = readdir(d)) != NULL) {
        if (!all_digits(de->d_name, 7)) continue;
        if (!pid_is_camera(atoi(de->d_name))) continue;
        if (g_cam_pid_count < MAX_CAM_PIDS)
            g_cam_pids[g_cam_pid_count++] = atoi(de->d_name);
    }
    closedir(d);
}

/* 相机进程（di-camera-app*）任一 fd 指向 /dev/d4_jpeg 即认为拍照/编码占用。
   只读 /proc/<pid>/fd，开销约几十次 readlink/帧。 */
static int camera_busy(void)
{
    int i;
    double now = now_sec();
    if (g_cam_pid_count == 0 || now - g_cam_scan_t >= 5.0) scan_camera_pids();
    for (i = 0; i < g_cam_pid_count; i++) {
        char dirp[48];
        DIR *d;
        struct dirent *de;
        int pid = g_cam_pids[i];
        snprintf(dirp, sizeof(dirp), "/proc/%d/fd", pid);
        d = opendir(dirp);
        if (!d) continue;
        while ((de = readdir(d)) != NULL) {
            char lp[64], target[128];
            ssize_t k;
            if (!all_digits(de->d_name, 9)) continue;
            snprintf(lp, sizeof(lp), "/proc/%d/fd/%d", pid, atoi(de->d_name));
            k = readlink(lp, target, sizeof(target) - 1);
            if (k <= 0) continue;
            target[k] = 0;
            if (!strcmp(target, "/dev/d4_jpeg")) {
                closedir(d);
                return 1;
            }
        }
        closedir(d);
    }
    return 0;
}

/* ---------------- 硬件 JPEG 编码 ---------------- */

struct enc_result {
    int len;
    int rc_open, rc_init, rc_enc, rc_deinit, rc_close;
    unsigned int err;
    unsigned long copy_us;
    unsigned long flush_us;
    unsigned long enc_us;
};

/* 完整 open/init/encode/deInit/close 周期，每帧结束即释放 IRQ 与 fd */
static int hw_encode_va(uint32_t y_va, uint32_t uv_va, struct enc_result *res)
{
    uint32_t task[20];
    uint8_t *jpg = (uint8_t *)g_out_va;
    unsigned long t0, t1;
    int n;

    memset(res, 0, sizeof(*res));
    res->len = -1;

    memset(task, 0, sizeof(task));
    task[0]  = 0;                               /* 4:2:0 */
    task[1]  = 1;                               /* two-group: Y + interleaved CbCr */
    task[2]  = 1;                               /* derived: odd = base + delta */
    task[3]  = (uint32_t)(uintptr_t)g_qtp;      /* qtab[4] pointer array */
    task[4]  = FRAME_W;
    task[5]  = FRAME_H;
    task[6]  = 0;                               /* out len written back */
    task[7]  = y_va;                            /* Y base */
    task[8]  = y_va + FRAME_W;
    task[9]  = uv_va;                           /* UV base */
    task[10] = uv_va + FRAME_W;
    task[11] = 0;
    task[12] = 0;
    task[13] = FRAME_W;                         /* Y stride */
    task[14] = FRAME_W;                         /* C stride */
    task[15] = (uint32_t)(uintptr_t)g_out_va;   /* output buffer */
    /* libudd 把 task[16] 传给 JPEG_IOCTL_SEMAPHORE，内核等待 (timeOut*20)/HZ；
       默认 g_hw_timeout=2000 -> HZ=200 时每次 1s、一次编码最多两次等待（--hw-timeout 可调）。
       这样硬件没给 completion 时最多阻塞约 2s 就返回错误并完整 deInit/close（释放 IRQ），
       不会像 20000 那样单线程卡 10~20s、把客户端晾到读超时。 */
    task[16] = (uint32_t)g_hw_timeout;          /* semaphore timeout (bounded) */
    task[17] = OUT_CAP;                         /* (out_bytes>>10)-4 */
    task[18] = 0;                               /* err code (libudd writes) */
    task[19] = 0;

    t0 = now_us();
    res->rc_open = jpeg_open();
    if (res->rc_open < 0) {
        res->enc_us = now_us() - t0;
        return -1;
    }
    res->rc_init = jpeg_init();
    if (res->rc_init == 0) {
        res->rc_enc = jpeg_encoder(task);
    } else {
        res->rc_enc = -999;
    }
    res->rc_deinit = jpeg_deInit();
    res->rc_close = jpeg_close();
    t1 = now_us();
    res->enc_us = t1 - t0;
    res->len = (int)task[6];
    res->err = task[18];

    if (res->rc_init != 0 || res->rc_enc != 0) return -1;
    if (res->len <= 1 || res->len > (int)OUT_ALLOC_SIZE) return -1;
    n = res->len;
    if (jpg[0] != 0xff || jpg[1] != 0xd8) return -1;
    if (jpg[n - 2] != 0xff || jpg[n - 1] != 0xd9) return -1;
    return 0;
}

static int hw_encode_frame(int buf_idx, struct enc_result *res)
{
    const uint8_t *src = g_bufs[buf_idx];
    unsigned long t0, t1, t2;
    int rc;

    if (g_direct) {
        return hw_encode_va((uint32_t)(uintptr_t)src,
                            (uint32_t)((uintptr_t)src + Y_SIZE), res);
    }
    t0 = now_us();
    copy_frame((uint8_t *)g_in_va, src);
    t1 = now_us();
    cache_flush(g_in_phys, IN_ALLOC_SIZE);
    t2 = now_us();
    rc = hw_encode_va((uint32_t)(uintptr_t)g_in_va,
                      (uint32_t)((uintptr_t)g_in_va + Y_SIZE), res);
    res->copy_us = t1 - t0;
    res->flush_us = t2 - t1;
    return rc;
}

/* 初始化硬件路径；任何一步失败都清理已占资源并返回 -1（调用方报错退出，不自动降级）。
   顺序/布局与已验证的 hw_mjpeg.c 完全一致：video_map -> /dev/d4_sma -> alloc IN -> alloc OUT
   -> bma_open -> 校验 in/out VA->PA -> (可选)校验 direct 视频缓冲 VA->PA。 */
static int hw_init(void)
{
    int i, rc;
    unsigned int pa;

    if (video_map_open() != 0) { cleanup_all(); return -1; }

    g_sma_fd = open("/dev/d4_sma", O_RDWR | O_SYNC);
    if (g_sma_fd < 0) {
        LOG("[init] open /dev/d4_sma failed errno=%d", errno);
        cleanup_all();
        return -1;
    }
    g_sma_before = sma_allocated();
    LOG("[sma] allocated before = %u (0x%08x)", g_sma_before, g_sma_before);

    g_in_phys = sma_alloc(IN_ALLOC_SIZE, &g_in_va);
    if (!g_in_phys) { LOG("[init] IN SMA alloc failed"); cleanup_all(); return -1; }
    g_out_phys = sma_alloc(OUT_ALLOC_SIZE, &g_out_va);
    if (!g_out_phys) { LOG("[init] OUT SMA alloc failed"); cleanup_all(); return -1; }
    LOG("[sma] in  phys=0x%08x va=%p size=%u", g_in_phys, g_in_va, IN_ALLOC_SIZE);
    LOG("[sma] out phys=0x%08x va=%p size=%u cap=%u", g_out_phys, g_out_va,
        OUT_ALLOC_SIZE, OUT_CAP);

    rc = bma_open();
    g_bma_opened = (rc >= 0);
    LOG("[bma] bma_open rc=%d", rc);
    if (!g_bma_opened) { cleanup_all(); return -1; }

    pa = bma_virt_to_phys((unsigned int)(uintptr_t)g_in_va);
    LOG("[bma] in  Y  va->pa=0x%08x expect=0x%08x", pa, g_in_phys);
    if (pa != g_in_phys) { LOG("[bma] ABORT: in Y mismatch"); cleanup_all(); return -1; }
    pa = bma_virt_to_phys((unsigned int)((uintptr_t)g_in_va + Y_SIZE));
    LOG("[bma] in UV  va->pa=0x%08x expect=0x%08x", pa, g_in_phys + Y_SIZE);
    if (pa != g_in_phys + Y_SIZE) { LOG("[bma] ABORT: in UV mismatch"); cleanup_all(); return -1; }
    pa = bma_virt_to_phys((unsigned int)(uintptr_t)g_out_va);
    LOG("[bma] out    va->pa=0x%08x expect=0x%08x", pa, g_out_phys);
    if (pa != g_out_phys) { LOG("[bma] ABORT: out mismatch"); cleanup_all(); return -1; }

    /* 优先零拷贝：校验 /dev/mem 三个缓冲的 VA -> 物理地址；不匹配则回退 copy 模式 */
    g_direct = 0;
    if (g_allow_direct) {
        g_direct = 1;
        for (i = 0; i < NUM_BUFS; i++) {
            unsigned int py = bma_virt_to_phys((unsigned int)(uintptr_t)g_bufs[i]);
            unsigned int pu = bma_virt_to_phys((unsigned int)((uintptr_t)g_bufs[i] + Y_SIZE));
            LOG("[bma] direct buf%d Y=0x%08x(exp 0x%08x) UV=0x%08x(exp 0x%08x)",
                i, py, g_buf_addrs[i], pu, g_buf_addrs[i] + Y_SIZE);
            if (py != g_buf_addrs[i] || pu != g_buf_addrs[i] + Y_SIZE) {
                LOG("[bma] direct buf%d mismatch -> use copy", i);
                g_direct = 0;
                break;
            }
        }
    }
    if (g_direct) LOG("[bma] direct mode OK (3 video buffers translated)");
    else LOG("[bma] copy mode: /dev/mem -> SMA");

    LOG("[sma] allocated after init = %u", sma_allocated());
    return 0;
}

/* ---------------- 软件转发（仅 --sw / NX_HW_SW=1 手动启用，和旧 mjpeg_proxy 一致） ---------------- */

static char *find_ci(char *hay, const char *needle)
{
    size_t nlen = strlen(needle);
    char *p;
    for (p = hay; *p; p++) {
        size_t i;
        for (i = 0; i < nlen; i++) {
            char a = p[i], b = needle[i];
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
            if (!a || a != b) break;
        }
        if (i == nlen) return p;
    }
    return NULL;
}

static int connect_daemon(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    struct timeval tv = { 2, 0 };

    if (fd < 0) return -1;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short) g_daemon_port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* 向 daemon 取一帧软件 JPEG；成功返回字节数，失败返回负数 */
static int fetch_sw_jpeg(int scale, int quality, unsigned char *buf, int cap)
{
    int fd = connect_daemon();
    char req[256];
    char hdr[1024];
    int n, hlen = 0, clen = -1, got = 0, found = 0;

    if (fd < 0) return -1;

    if (g_ui) {
        n = snprintf(req, sizeof(req),
                     "GET /api/v1/liveview/uijpeg?q=%d&scale=%d&ui_ms=%d%s HTTP/1.1\r\n"
                     "Host: 127.0.0.1\r\nConnection: close\r\n\r\n",
                     quality, scale, g_ui_ms,
                     g_force_refresh ? "&refresh=1" : "");
        g_force_refresh = 0;
    } else {
        n = snprintf(req, sizeof(req),
                     "GET /api/v1/liveview/jpeg?q=%d&scale=%d HTTP/1.1\r\n"
                     "Host: 127.0.0.1\r\nConnection: close\r\n\r\n",
                     quality, scale);
    }
    if (n < 0 || n >= (int)sizeof(req)) { close(fd); return -2; }
    if (send(fd, req, (size_t)n, 0) != n) { close(fd); return -2; }

    while (hlen < (int)sizeof(hdr) - 1) {
        int r = recv(fd, hdr + hlen, sizeof(hdr) - 1 - hlen, 0);
        if (r <= 0) { close(fd); return -3; }
        hlen += r;
        hdr[hlen] = '\0';
        if (strstr(hdr, "\r\n\r\n")) { found = 1; break; }
    }

    {
        char *body, *p;
        int off, have;
        if (!found) { close(fd); return -4; }
        if (!strstr(hdr, "200")) { close(fd); return -5; }
        p = find_ci(hdr, "Content-Length:");
        if (p) clen = atoi(p + 15);
        if (clen <= 0 || clen > cap) { close(fd); return -6; }
        body = strstr(hdr, "\r\n\r\n");
        if (body == NULL) { close(fd); return -7; }
        off = (int)(body - hdr) + 4;
        have = hlen - off;
        if (have > 0) {
            if (have > clen) have = clen;
            memcpy(buf, hdr + off, (size_t)have);
            got = have;
        }
    }

    while (got < clen) {
        int r = recv(fd, buf + got, (size_t)(clen - got), 0);
        if (r <= 0) { close(fd); return -8; }
        got += r;
    }

    close(fd);
    return got;
}

/* ---------------- HTTP 服务 ---------------- */

static int listen_on(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int on = 1;
    struct sockaddr_in a;

    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((unsigned short)port);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0) { close(fd); return -1; }
    if (listen(fd, 4) < 0) { close(fd); return -1; }
    return fd;
}

static int send_all(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        ssize_t n = send(fd, p, len, 0);
        if (n < 0) {
            if (errno == EINTR) {
                if (g_stop) return -1;
                continue;
            }
            return -1;
        }
        if (n == 0) return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static void send_http_error(int fd, const char *status, const char *body)
{
    char hdr[256];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.0 %s\r\nContent-Type: text/plain\r\n"
                     "Content-Length: %d\r\nConnection: close\r\n\r\n",
                     status, (int)strlen(body));
    if (n < 0 || n >= (int)sizeof(hdr)) return;
    if (send_all(fd, hdr, (size_t)n) != 0) return;
    send_all(fd, body, strlen(body));
}

static int client_alive(int fd)
{
    char c;
    ssize_t r = recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT);
    if (r == 0) return 0;
    if (r < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 1;
        return 0;
    }
    return 1;
}

/* 解析 GET /?scale=..&q=..[&table=..]；返回 1 收到请求，0 为空闲连接/超时。
   循环收直到请求头结束（\r\n\r\n）或数据末尾是 \n，避免 GET 被 TCP 拆包时丢参数/直接拒绝。 */
static int parse_request(int fd, int *scale, int *quality, const struct qtab_set **qs)
{
    char req[REQ_MAX];
    int n, total = 0;
    char *p;
    struct timeval tv = { 0, 150000 };   /* 每段 150ms：真实请求 1~2 段即可收完 */

    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    while (total < (int)sizeof(req) - 1) {
        n = recv(fd, req + total, sizeof(req) - 1 - (size_t)total, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        total += n;
        req[total] = '\0';
        if (strstr(req, "\r\n\r\n") != NULL) break;
        if (req[total - 1] == '\n') break;
    }
    if (total <= 0) return 0;

    p = strstr(req, "scale=");
    if (p) {
        int v = atoi(p + 6);
        if (v >= 1 && v <= 4) *scale = v;
    }
    p = strstr(req, "q=");
    if (p) {
        int v = atoi(p + 2);
        if (v >= 10 && v <= 95) *quality = v;
    }
    p = strstr(req, "table=");
    if (p) {
        char name[32];
        size_t k = 0;
        p += 6;
        while (*p && *p != '&' && *p != ' ' && *p != '\r' && *p != '\n' &&
               k + 1 < sizeof(name)) {
            name[k++] = *p++;
        }
        name[k] = 0;
        if (k > 0) {
            const struct qtab_set *t = find_qtab(name);
            if (t) *qs = t;
        }
    }
    return 1;
}

/* multipart 一帧：--frame 头 + JPEG + \r\n 一次 writev 发出，partial-write 循环 */
static int send_frame(int fd, const uint8_t *jpg, int len)
{
    char part[128];
    char tail[2] = "\r\n";
    int n = snprintf(part, sizeof(part),
                     "--frame\r\nContent-Type: image/jpeg\r\n"
                     "Content-Length: %d\r\n\r\n", len);
    struct iovec iov[3];
    int idx = 0;
    size_t off = 0;

    iov[0].iov_base = part;                 iov[0].iov_len = (size_t)n;
    iov[1].iov_base = (void *)(uintptr_t)jpg; iov[1].iov_len = (size_t)len;
    iov[2].iov_base = tail;                 iov[2].iov_len = 2;

    while (idx < 3) {
        ssize_t k;
        if (off > 0) {
            iov[idx].iov_base = (char *)iov[idx].iov_base + off;
            iov[idx].iov_len -= off;
            off = 0;
        }
        k = writev(fd, &iov[idx], 3 - idx);
        if (k <= 0) {
            if (k < 0 && errno == EINTR && !g_stop) continue;
            return -1;
        }
        off = (size_t)k;
        while (idx < 3 && off >= iov[idx].iov_len) {
            off -= iov[idx].iov_len;
            idx++;
        }
    }
    return 0;
}

/* ---------------- 单连接推流状态 ---------------- */

struct conn_state {
    int fd;
    int scale, q;
    const struct qtab_set *qt;
    int busy_logged;
    unsigned long frames, hw_frames, sw_frames, err_frames;
    unsigned long long sum_bytes;
    unsigned long long sum_enc, sum_copy, sum_send;
    unsigned long long sum_cap_wait_ms, sum_cap_lat_ms;
    unsigned long cap_reset0, cap_skip0, cap_timeout0;
    unsigned long conn_start_ms;
    unsigned long last_log_ms;
};

/* 注意：本工具链/相机 glibc 组合下把 double 传进可变参数 printf 会把后续参数读错
   （实测 wall/fps/kb_s 输出乱码），这里全部用整数毫秒/定点数格式化。 */
static void conn_log_summary(struct conn_state *c, const char *why)
{
    unsigned long now_ms = now_us() / 1000UL;
    unsigned long wall_ms = now_ms >= c->conn_start_ms ? now_ms - c->conn_start_ms : 0;
    unsigned long fps_x100 = wall_ms ?
        (unsigned long)(((unsigned long long)c->frames * 100000ULL) / wall_ms) : 0;
    unsigned long avg_bytes = c->frames ? (unsigned long)(c->sum_bytes / c->frames) : 0;
    unsigned long kb_s = wall_ms ?
        (unsigned long)((c->sum_bytes * 1000ULL) / ((unsigned long long)1024 * wall_ms)) : 0;
    unsigned long avg_enc = c->frames ? (unsigned long)(c->sum_enc / c->frames) : 0;
    unsigned long avg_copy = c->frames ? (unsigned long)(c->sum_copy / c->frames) : 0;
    unsigned long avg_send = c->frames ? (unsigned long)(c->sum_send / c->frames) : 0;
    unsigned long avg_cap_wait = c->frames ? (unsigned long)(c->sum_cap_wait_ms / c->frames) : 0;
    unsigned long avg_cap_lat = c->frames ? (unsigned long)(c->sum_cap_lat_ms / c->frames) : 0;
    unsigned long cap_reset = cap_reset_total - c->cap_reset0;
    unsigned long cap_skip = cap_skip_total - c->cap_skip0;
    unsigned long cap_to = cap_timeout_total - c->cap_timeout0;

    LOG("conn end (%s): scale=%d q=%d table=%s frames=%lu (hw=%lu sw=%lu err=%lu) "
        "wall=%lu.%03lus fps=%lu.%02lu avg_bytes=%lu kb_s=%lu avg_enc_us=%lu avg_copy_us=%lu avg_send_us=%lu "
        "cap_wait_ms=%lu cap_lat_ms=%lu cap_reset=%lu cap_skip=%lu cap_to=%lu settle_ms=%d",
        why, c->scale, c->q, c->qt ? c->qt->name : "-",
        c->frames, c->hw_frames, c->sw_frames, c->err_frames,
        wall_ms / 1000UL, wall_ms % 1000UL,
        fps_x100 / 100UL, fps_x100 % 100UL,
        avg_bytes, kb_s, avg_enc, avg_copy, avg_send,
        avg_cap_wait, avg_cap_lat, cap_reset, cap_skip, cap_to, g_settle_ms);
}

/* 相机正在用 /dev/d4_jpeg：暂停本帧（不碰硬件设备），返回 1 表示应跳过 */
static int pause_if_camera_busy(struct conn_state *c)
{
    if (!camera_busy()) {
        if (c->busy_logged) {
            c->busy_logged = 0;
            LOG("camera released /dev/d4_jpeg, resuming");
        }
        return 0;
    }
    if (!c->busy_logged) {
        c->busy_logged = 1;
        LOG("camera using /dev/d4_jpeg (photo?), pausing stream (pid=%d)",
            g_cam_pid_count > 0 ? g_cam_pids[0] : -1);
    } else if (g_verbose && now_sec() - g_busy_log_t >= 2.0) {
        g_busy_log_t = now_sec();
        LOG("camera still using /dev/d4_jpeg (pid=%d), stream paused",
            g_cam_pid_count > 0 ? g_cam_pids[0] : -1);
    }
    sleep_ms(10);
    return 1;
}

/* 产生并发送一帧。返回 0 已发一帧，1 本帧跳过，-1 客户端断开。
   默认只走硬件；只有手动 --sw / NX_HW_SW=1 才走软件 relay，绝不在运行时自动切换。 */
static int frame_step(struct conn_state *c)
{
    struct enc_result er;

    if (!g_force_sw) {
        int idx = wait_new_frame(500);
        if (idx < 0) {
            if (!client_alive(c->fd)) { conn_log_summary(c, "client gone idle"); return -1; }
            return 1;
        }
        /* 编码前再确认相机没有在用 /dev/d4_jpeg */
        if (pause_if_camera_busy(c)) return 1;
        if (hw_encode_frame(idx, &er) == 0) {
            unsigned long t0;
            long send_us;
            int rc;
            memcpy(g_tx, g_out_va, (size_t)er.len);
            t0 = now_us();
            rc = send_frame(c->fd, g_tx, er.len);
            send_us = (long)(now_us() - t0);
            if (rc != 0) { conn_log_summary(c, "client gone"); return -1; }
            c->frames++;
            c->hw_frames++;
            c->sum_bytes += (unsigned long long)er.len;
            c->sum_enc += er.enc_us;
            c->sum_copy += er.copy_us;
            c->sum_send += (unsigned long long)send_us;
            c->sum_cap_wait_ms += cap_last_wait_ms;
            c->sum_cap_lat_ms += cap_last_latency_ms;
            if (g_verbose)
                LOG("frame n=%lu hw buf=%d table=%s bytes=%d copy_us=%lu flush_us=%lu enc_us=%lu send_us=%ld "
                    "wait_ms=%lu cap_lat_ms=%lu",
                    c->frames, idx, c->qt ? c->qt->name : "?",
                    er.len, er.copy_us, er.flush_us, er.enc_us, send_us,
                    cap_last_wait_ms, cap_last_latency_ms);
            return 0;
        }
        /* 编码失败：完整 close 已由 hw_encode_va 完成；跳过本帧重试硬件，不自动转软件 relay。
           单次编码已被 g_hw_timeout 限制在约 2s 内（不会无限阻塞）；失败日志做速率限制。 */
        c->err_frames++;
        if (c->err_frames <= 10 || (c->err_frames % 100) == 0) {
            LOG("hw encode FAIL #%lu table=%s open=%d init=%d enc=%d deinit=%d close=%d len=%d err=0x%x "
                "enc_us=%lu (software relay disabled, retrying hardware)",
                c->err_frames, c->qt ? c->qt->name : "?", er.rc_open, er.rc_init, er.rc_enc,
                er.rc_deinit, er.rc_close, er.len, er.err, er.enc_us);
        }
        return 1;
    }

    /* 手动 --sw 软件转发：每帧避让相机拍照后向 daemon 取一帧 */
    if (pause_if_camera_busy(c)) return 1;
    {
        unsigned long t0 = now_us();
        int len = fetch_sw_jpeg(c->scale, c->q, g_tx, TX_CAP);
        if (len <= 0) {
            if (!client_alive(c->fd)) { conn_log_summary(c, "client gone"); return -1; }
            if ((c->err_frames++ % 20) == 0)
                LOG("sw fetch failed code=%d", len);
            sleep_ms(5);
            return 1;
        }
        if (send_frame(c->fd, g_tx, len) != 0) {
            conn_log_summary(c, "client gone");
            return -1;
        }
        c->frames++;
        c->sw_frames++;
        c->sum_bytes += (unsigned long long)len;
        c->sum_enc += now_us() - t0;
        if (g_verbose)
            LOG("frame n=%lu sw scale=%d q=%d bytes=%d", c->frames, c->scale, c->q, len);
    }
    return 0;
}

/* 退出前打印释放后的 SMA 分配量，确认没有泄漏 */
static void report_sma_after(void)
{
    int tfd = open("/dev/d4_sma", O_RDWR);
    if (tfd >= 0) {
        unsigned int v = 0;
        if (ioctl(tfd, SMA_GET_ALLOCATED_SIZE, &v) == 0)
            LOG("[sma] allocated after = %u (0x%08x) delta=%d",
                v, v, (int)(v - g_sma_before));
        close(tfd);
    }
}

/* 单帧自检：不监听端口，只验证“硬件初始化 -> 等一帧新视频 -> 硬件编码一次 -> 校验 JPEG
   -> （可选）落盘”，全部资源在 main 中 cleanup_all 释放。 */
static int run_selftest(void)
{
    struct enc_result er;
    const struct qtab_set *qs;
    int idx, waited = 0;
    unsigned long t0, t1;

    if (g_force_sw) {
        LOG("[selftest] --sw / NX_HW_SW set: hardware path disabled, nothing to test");
        return 2;
    }
    qs = g_force_table_qs ? g_force_table_qs : pick_qtab(g_default_q);
    if (qs == NULL) { LOG("[selftest] no qtab for q=%d", g_default_q); return 2; }
    LOG("[selftest] init ok: direct=%d table=%s hw_timeout=%d settle_ms=%d sig_bands=%d sig_words=%d",
        g_direct, qs->name, g_hw_timeout, g_settle_ms, SIG_BANDS, SIG_WORDS);

    while (camera_busy()) {
        if (waited == 0) LOG("[selftest] camera holds /dev/d4_jpeg, waiting up to 2000ms");
        if (waited >= 2000) { LOG("[selftest] FAIL: camera still busy, not touching hw"); return 3; }
        sleep_ms(50);
        waited += 50;
    }

    select_qtab(qs);
    capture_reset();
    t0 = now_us();
    idx = wait_new_frame(1500);
    t1 = now_us();
    if (idx < 0) { LOG("[selftest] FAIL: no new frame within 1500ms"); return 4; }
    LOG("[selftest] got new frame buf=%d after %lu us", idx, t1 - t0);

    if (camera_busy()) { LOG("[selftest] FAIL: camera started using /dev/d4_jpeg, abort"); return 3; }
    t0 = now_us();
    if (hw_encode_frame(idx, &er) != 0) {
        t1 = now_us();
        LOG("[selftest] FAIL: encode open=%d init=%d enc=%d deinit=%d close=%d len=%d err=0x%x total_us=%lu",
            er.rc_open, er.rc_init, er.rc_enc, er.rc_deinit, er.rc_close,
            er.len, er.err, t1 - t0);
        return 5;
    }
    t1 = now_us();
    LOG("[selftest] PASS: table=%s buf=%d bytes=%d total_us=%lu copy_us=%lu flush_us=%lu enc_us=%lu err=0x%x rc=(%d,%d,%d,%d,%d)",
        qs->name, idx, er.len, t1 - t0, er.copy_us, er.flush_us, er.enc_us, er.err,
        er.rc_open, er.rc_init, er.rc_enc, er.rc_deinit, er.rc_close);

    if (g_out_path && *g_out_path) {
        FILE *f = fopen(g_out_path, "wb");
        if (!f) { LOG("[selftest] open %s failed errno=%d", g_out_path, errno); return 6; }
        if (fwrite(g_out_va, 1, (size_t)er.len, f) != (size_t)er.len) {
            LOG("[selftest] write %s failed errno=%d", g_out_path, errno);
            fclose(f);
            return 6;
        }
        fclose(f);
        LOG("[selftest] wrote %s (%d bytes)", g_out_path, er.len);
    }
    return 0;
}

/* ---------------- main ---------------- */

int main(int argc, char **argv)
{
    int port = 8081;
    int ls, client = -1;
    int pos[8], npos = 0;
    int i;
    double interval, next_t;
    struct conn_state cs;

    setvbuf(stderr, NULL, _IONBF, 0);

    g_daemon_port = env_int("NX_PROXY_DAEMON_PORT", 80);
    g_ui = env_int("NX_PROXY_UI", 0);
    g_ui_ms = env_int("NX_PROXY_UI_MS", 1000);
    {
        const char *t = getenv("NX_HW_TABLE");
        if (t && *t) g_force_table_qs = find_qtab(t);
        if (env_int("NX_HW_NO_DIRECT", 0)) g_allow_direct = 0;
        if (env_int("NX_HW_SW", 0)) g_force_sw = 1;
        if (env_int("NX_HW_VERBOSE", 0)) g_verbose = 1;
        if (env_int("NX_HW_TIMEOUT", 0) > 0) g_hw_timeout = env_int("NX_HW_TIMEOUT", g_hw_timeout);
        if (env_int("NX_HW_SETTLE_MS", 0) > 0) g_settle_ms = env_int("NX_HW_SETTLE_MS", g_settle_ms);
        g_log_path = getenv("NX_HW_LOG");
    }

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--table") && i + 1 < argc) {
            g_force_table_qs = find_qtab(argv[++i]);
            if (!g_force_table_qs) {
                LOG("unknown table %s", argv[i]);
                return 2;
            }
        } else if (!strcmp(argv[i], "--sw")) {
            g_force_sw = 1;
        } else if (!strcmp(argv[i], "--copy")) {
            g_allow_direct = 0;
        } else if (!strcmp(argv[i], "--verbose")) {
            g_verbose = 1;
        } else if (!strcmp(argv[i], "--log") && i + 1 < argc) {
            g_log_path = argv[++i];
        } else if (!strcmp(argv[i], "--selftest")) {
            g_selftest = 1;
        } else if (!strcmp(argv[i], "--out") && i + 1 < argc) {
            g_out_path = argv[++i];
        } else if (!strcmp(argv[i], "--hw-timeout") && i + 1 < argc) {
            g_hw_timeout = atoi(argv[++i]);
            if (g_hw_timeout < 200) g_hw_timeout = 200;
        } else if (!strcmp(argv[i], "--settle-ms") && i + 1 < argc) {
            g_settle_ms = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--sndbuf") && i + 1 < argc) {
            g_sndbuf_kb = atoi(argv[++i]);
        } else if (argv[i][0] == '-' && argv[i][1] == '-') {
            LOG("usage: %s <port> [default_scale] [default_q] [fps] [daemon_port] [ui] [ui_ms] "
                "[--table NAME] [--sw] [--copy] [--verbose] [--log PATH] [--settle-ms N] "
                "[--sndbuf KB] [--selftest [--out PATH]] [--hw-timeout N]", argv[0]);
            return 2;
        } else if (npos < 8) {
            pos[npos++] = atoi(argv[i]);
        }
    }
    if (g_hw_timeout < 200) g_hw_timeout = 200;
    if (g_settle_ms < 0) g_settle_ms = 0;
    if (g_settle_ms > 200) g_settle_ms = 200;
    if (g_sndbuf_kb < 32) g_sndbuf_kb = 32;
    if (g_sndbuf_kb > 2048) g_sndbuf_kb = 2048;
    if (g_log_path && *g_log_path) {
        g_log_fp = fopen(g_log_path, "a");
        if (!g_log_fp) LOG("warning: cannot open log file %s errno=%d", g_log_path, errno);
    }
    if (npos > 0) port = pos[0];
    if (npos > 1) g_default_scale = pos[1];
    if (npos > 2) g_default_q = pos[2];
    if (npos > 3) g_fps = pos[3];
    if (npos > 4) g_daemon_port = pos[4];
    if (npos > 5) g_ui = pos[5];
    if (npos > 6) g_ui_ms = pos[6];

    if (port < 1 || port > 65535) port = 8081;
    if (g_default_scale < 1) g_default_scale = 1;
    if (g_default_scale > 4) g_default_scale = 4;
    if (g_default_q < 10) g_default_q = 10;
    if (g_default_q > 95) g_default_q = 95;
    if (g_fps < 0) g_fps = 0;
    g_pace_ms = g_fps > 0 ? (1000 + g_fps / 2) / g_fps : 0;
    if (g_fps > 0 && g_pace_ms < 1) g_pace_ms = 1;
    if (g_daemon_port < 1 || g_daemon_port > 65535) g_daemon_port = 80;
    g_ui = g_ui ? 1 : 0;
    if (g_ui_ms < 150) g_ui_ms = 150;

    /* 客户端断开时 send() 触发 SIGPIPE，忽略之；SIGTERM/SIGINT 优雅退出 */
    signal(SIGPIPE, SIG_IGN);
    signal(SIGHUP, SIG_IGN);
    {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_signal;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;        /* 不设 SA_RESTART，打断 accept()/recv() */
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);
    }

    g_tx = (uint8_t *)malloc(TX_CAP);
    if (g_tx == NULL) {
        LOG("malloc tx buffer failed");
        return 1;
    }

    print_meminfo("start");
    if (g_selftest) {
        int rc;
        if (g_force_sw) {
            LOG("[selftest] --sw / NX_HW_SW set: hardware path disabled, nothing to test");
            free(g_tx);
            if (g_log_fp) fclose(g_log_fp);
            return 2;
        }
        if (hw_init() != 0) {
            LOG("[selftest] FAIL: hw_init failed");
            cleanup_all();
            print_meminfo("end");
            free(g_tx);
            if (g_log_fp) fclose(g_log_fp);
            return 1;
        }
        rc = run_selftest();
        cleanup_all();
        report_sma_after();
        print_meminfo("end");
        free(g_tx);
        LOG("[selftest] exit rc=%d", rc);
        if (g_log_fp) fclose(g_log_fp);
        return rc;
    }

    if (!g_force_sw) {
        if (hw_init() != 0) {
            LOG("[init] hardware path init failed; software relay is NOT auto-enabled "
                "(restart with --sw or NX_HW_SW=1 to manually enable software relay)");
            cleanup_all();
            free(g_tx);
            if (g_log_fp) fclose(g_log_fp);
            return 1;
        }
    } else {
        LOG("[init] --sw / NX_HW_SW: software relay manually enabled, hardware path disabled");
    }

    ls = listen_on(port);
    if (ls < 0) {
        LOG("listen %d failed errno=%d", port, errno);
        cleanup_all();
        report_sma_after();
        free(g_tx);
        if (g_log_fp) fclose(g_log_fp);
        return 1;
    }
    LOG(":%d default scale=%d q=%d fps=%d daemon=%d ui=%d mode=%s direct=%d hw_timeout=%d "
        "settle_ms=%d sig_bands=%d sig_words=%d pace_ms=%d sndbuf_kb=%d",
        port, g_default_scale, g_default_q, g_fps, g_daemon_port, g_ui,
        g_force_sw ? "software-relay(manual --sw)" : "hardware", g_direct, g_hw_timeout,
        g_settle_ms, SIG_BANDS, SIG_WORDS, g_pace_ms, g_sndbuf_kb);

    interval = g_fps > 0 ? 1.0 / g_fps : 0.0;
    next_t = now_sec();

    for (;;) {
        static const char hdr[] =
            "HTTP/1.1 200 OK\r\n"
            "Connection: close\r\n"
            "Cache-Control: no-store, no-cache, must-revalidate, max-age=0\r\n"
            "Pragma: no-cache\r\n"
            "Access-Control-Allow-Origin: *\r\n"
            "Content-Type: multipart/x-mixed-replace; boundary=frame\r\n\r\n";

        if (g_stop) break;

        /* 单观看端：已有连接时不再 accept，后来者留在监听队列，当前断开后再接 */
        if (client < 0) {
            int fd = accept(ls, NULL, NULL);
            /* 64KB 只够 1.7 帧，WiFi 抖动时 writev 阻塞会打断取帧轮询、
               随后稳定计时被迫重新开始而丢帧；256KB 吸收抖动减少 send 阻塞。 */
            int on = 1, sz = g_sndbuf_kb * 1024;
            int s, q;
            const struct qtab_set *qs = NULL;
            if (fd < 0) {
                if (errno == EINTR) continue;
                if (g_stop) break;
                sleep_ms(20);
                continue;
            }
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
            setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sz, sizeof(sz));

            s = g_default_scale;
            q = g_default_q;
            if (!parse_request(fd, &s, &q, &qs)) { close(fd); continue; }

            memset(&cs, 0, sizeof(cs));
            cs.fd = fd;
            cs.scale = s;
            cs.q = q;
            if (!g_force_sw) {
                if (s != 1) {
                    send_http_error(fd, "400 Bad Request",
                        "scale must be 1 in hardware mode; start hardware proxy with --sw "
                        "(or NX_HW_SW=1) to manually enable software relay\n");
                    close(fd);
                    continue;
                }
                if (qs == NULL) qs = pick_qtab(q);
                if (qs == NULL) {
                    send_http_error(fd, "400 Bad Request", "unsupported q / quantization table\n");
                    close(fd);
                    continue;
                }
                cs.qt = qs;
                select_qtab(qs);
            }
            if (send_all(fd, hdr, sizeof(hdr) - 1) != 0) {
                close(fd);
                continue;
            }
            {
                struct timeval tv = { 0, 500000 };   /* 0.5s：卡住的客户端尽快丢弃 */
                setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            }
            client = fd;
            cs.conn_start_ms = now_us() / 1000UL;
            cs.last_log_ms = cs.conn_start_ms;
            cs.cap_reset0 = cap_reset_total;
            cs.cap_skip0 = cap_skip_total;
            cs.cap_timeout0 = cap_timeout_total;
            g_force_refresh = 1;
            capture_reset();
            next_t = 0;
            LOG("client connected: scale=%d q=%d mode=%s table=%s",
                s, q, g_force_sw ? "software-relay(manual --sw)" : "hardware",
                cs.qt ? cs.qt->name : "-");
        }

        /* 硬件路径的 fps 节拍放在 wait_new_frame 内：等待节拍时仍持续采样签名，
           稳定计时不会因主循环 sleep 晚醒而虚增延迟（旧做法 25fps 节拍 + 25ms
           settle 会掉到 22.x fps）。软件 relay 仍用这里的外部节拍。 */
        if (g_force_sw && interval > 0) {
            double t = now_sec();
            if (t < next_t) {
                int wait_ms = (int)((next_t - t) * 1000.0);
                if (wait_ms > 10) wait_ms = 10;
                if (wait_ms < 1) wait_ms = 1;
                sleep_ms(wait_ms);
                continue;
            }
            next_t = now_sec() + interval;
        }

        {
            int r = frame_step(&cs);
            if (r < 0) {
                close(client);
                client = -1;
                continue;
            }
            if (r == 0) {
                unsigned long now_ms = now_us() / 1000UL;
                if (now_ms - cs.last_log_ms >= 5000UL) {
                    cs.last_log_ms = now_ms;
                    conn_log_summary(&cs, "progress");
                }
            }
        }
    }

    if (client >= 0) { close(client); client = -1; }
    if (ls >= 0) close(ls);

    LOG("[exit] stop=%d", (int)g_stop);
    cleanup_all();
    report_sma_after();
    print_meminfo("end");
    free(g_tx);
    if (g_log_fp) { fclose(g_log_fp); g_log_fp = NULL; }
    return 0;
}
