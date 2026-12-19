/*
 * nx-param-probe.c —— 相机侧只读探针（草稿，未部署、未在相机上运行）
 *
 * 仅使用 process_vm_readv 读取 di-camera-app 的候选地址；没有任何写操作，
 * 不 attach、不修改进程、不写文件系统。
 *
 * 用途：Phase 1 只读确认。先在相机上手动改一个参数（如 M 档 EV），
 * 改前/改后各跑一次并把输出存到 PC 上 diff：
 *
 *   ./nx-param-probe before > before.txt
 *   （相机上手动改 EV / 快门 / 光圈 / ISO）
 *   ./nx-param-probe after  > after.txt
 *   diff -u before.txt after.txt
 *
 * 编译示例（PC 上交叉编译，不在此轮执行）：
 *   zig cc -target arm-linux-musleabi -mcpu=cortex_a9 -O2 -static \
 *       -o nx-param-probe nx-param-probe.c
 *
 * 输出格式：每行 key=decimal (0xhex)，便于 diff 与人工比对。
 */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <sys/uio.h>

struct probe_item {
    const char *name;
    unsigned long addr;
    int width; /* 2 或 4 字节 */
};

static const struct probe_item ITEMS[] = {
    /* 曝光结构 0x4df5b0 起（params.c 读取范围） */
    { "tv16",             0x4df5b8UL, 4 },
    { "ae_lock",          0x4df5c0UL, 4 },
    { "ev_candidate",     0x4df5c8UL, 4 }, /* field index 4, set_ev */
    { "av_tv_sel",        0x4df5ccUL, 4 },
    { "shutter_den",      0x4df5dcUL, 2 },
    { "shutter_num",      0x4df5deUL, 2 },
    { "shutter_packed",   0x4df5dcUL, 4 },
    { "fno",              0x4df5e0UL, 4 },
    { "aperture10",       0x4df5e2UL, 2 },
    { "av16",             0x4df5e4UL, 4 },
    { "shutter_info",     0x4df5e8UL, 4 },
    { "flash",            0x4df5f0UL, 4 },
    /* ISO / 设置字段 */
    { "iso_idx",          0x4df648UL, 4 }, /* 整档索引 */
    { "iso_idx_third",    0x4df64cUL, 4 }, /* 1/3 档索引 */
    { "iso_step",         0x4df72cUL, 4 },
    { "mode_field_b2",    0x4df8c0UL, 4 }, /* index 0xb2 set_mode，值编码未确认 */
    { "ev_mirror_b3",     0x4df8ccUL, 4 }, /* index 0xb3 set_ev，镜像/状态未确认 */
    { "ev_global_338654", 0x338654UL, 4 }, /* set_ev 末尾写入的全局变量 */
    /* ISO 当前值结构 0x5c3880 起 */
    { "iso_actual",       0x5c3890UL, 4 },
    { "iso_max_actual",   0x5c3894UL, 4 },
};

static int read_mem(int pid, unsigned long addr, void *buf, size_t len)
{
#ifdef SYS_process_vm_readv
    struct iovec local, remote;
    local.iov_base = buf;
    local.iov_len = len;
    remote.iov_base = (void *) addr;
    remote.iov_len = len;
    return (int) syscall(SYS_process_vm_readv, pid, &local, 1, &remote, 1, 0);
#else
    (void) pid; (void) addr; (void) buf; (void) len;
    return -1;
#endif
}

static int find_camera_pid(void)
{
    DIR *d = opendir("/proc");
    struct dirent *e;

    if (d == NULL) return -1;
    while ((e = readdir(d)) != NULL) {
        char path[64], comm[32];
        FILE *f;
        int pid;

        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        pid = atoi(e->d_name);
        snprintf(path, sizeof(path), "/proc/%d/comm", pid);
        f = fopen(path, "r");
        if (f == NULL) continue;
        if (fgets(comm, sizeof(comm), f) != NULL) {
            comm[strcspn(comm, "\r\n")] = '\0';
            if (strcmp(comm, "di-camera-app-n") == 0 ||
                strcmp(comm, "di-camera-app") == 0) {
                fclose(f);
                closedir(d);
                return pid;
            }
        }
        fclose(f);
    }
    closedir(d);
    return -1;
}

static int read_dial_mode(void)
{
    FILE *f = fopen("/sys/devices/platform/d4keys-polled/mode", "r");
    char buf[32];
    int mode = -1;

    if (f == NULL) return -1;
    if (fgets(buf, sizeof(buf), f) != NULL) {
        char *end = NULL;
        long v = strtol(buf, &end, 10);
        if (end != buf) mode = (int) v;
    }
    fclose(f);
    return mode;
}

int main(int argc, char **argv)
{
    int pid, mode, i, ok = 1;
    const char *label = (argc > 1) ? argv[1] : "probe";

    pid = find_camera_pid();
    mode = read_dial_mode();
    printf("# %s pid=%d dial_mode=%d (9=M)\n", label, pid, mode);
    if (pid < 0) {
        fprintf(stderr, "di-camera-app not found\n");
        return 2;
    }
    for (i = 0; i < (int) (sizeof(ITEMS) / sizeof(ITEMS[0])); i++) {
        unsigned char raw[4] = { 0, 0, 0, 0 };
        unsigned int v = 0;
        int n;

        if (ITEMS[i].width == 2) {
            unsigned short v16;
            n = read_mem(pid, ITEMS[i].addr, raw, 2);
            if (n == 2) {
                v16 = (unsigned short) (raw[0] | (raw[1] << 8));
                printf("%-20s = %u (0x%04x)\n", ITEMS[i].name,
                       (unsigned) v16, (unsigned) v16);
            } else {
                printf("%-20s = READ_FAIL(%d)\n", ITEMS[i].name, n);
                ok = 0;
            }
        } else {
            n = read_mem(pid, ITEMS[i].addr, raw, 4);
            if (n == 4) {
                v = (unsigned int) raw[0] | ((unsigned int) raw[1] << 8) |
                    ((unsigned int) raw[2] << 16) | ((unsigned int) raw[3] << 24);
                printf("%-20s = %u (0x%08x)\n", ITEMS[i].name, v, v);
            } else {
                printf("%-20s = READ_FAIL(%d)\n", ITEMS[i].name, n);
                ok = 0;
            }
        }
    }
    return ok ? 0 : 1;
}
