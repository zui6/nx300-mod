/*
 * params_write.c —— M 档远程调参：受护栏写 di-camera-app 字段（草稿）
 *
 * 【状态：旧路线 B，已降级为后备/诊断，不再默认集成；首选 prefman 路线】
 *   - 首选：prefman_ctl.c/.h + api_server_prefman.c.patch（见 out/m-mode-prefman-design.md）。
 *   - 本文件保留用于 Phase 1 只读差分/诊断或对照实验；不与 prefman 补丁同时编译/启用。
 *   - 未集成进 daemon，未在相机上运行。
 *
 * 设计依据：
 *   - 读取方式与 params.c 相同：process_vm_readv，无需 ptrace attach。
 *   - 写入使用 process_vm_writev（与 readv 同一套权限检查；若 readv 可用，
 *     同 uid/root 下 writev 一般也可用；SYS_process_vm_writev 不可用时直接失败）。
 *   - 目标字段位于主程序非 PIE 的 .bss（0x4df5c0 - 0x4df900 字段表区域），
 *     写前必须确认该地址落在 /proc/<pid>/maps 的可写映射内。
 *
 * 硬护栏（任何一条不满足都拒绝，不做自动重试/批量写）：
 *   1. confirm == 1（必须显式确认，HTTP 层只接受 POST）
 *   2. 机型 NX300 + 固件 1.45
 *   3. 转盘必须处于 M 档：/sys/devices/platform/d4keys-polled/mode == 9
 *      （直接读 sysfs，不用 status.c 的缓存 s_mode）
 *   4. 字段必须在白名单内且该字段已“解锁”（默认全部未解锁）
 *   5. 值必须在白名单范围内；写前读到的原值也必须在合理范围内
 *   6. 最近 5 秒内没有快门/录像注入（降低与拍照/录像并发写的概率）
 *   7. /proc/<pid>/comm 是 di-camera-app(-n)，starttime 前后一致
 *   8. 目标地址位于可写映射；单次只写 width 字节（4 或 2）
 *   9. 写前再查一次模式/进程身份；写入后 20ms + 100ms 两次回读，
 *      并复查模式/进程身份；任何不一致立即回滚为原值并回报状态
 *  10. 两次写入之间至少间隔 500ms
 *
 * 重要：默认没有任何字段解锁。必须先做 Phase 1 只读差分确认：
 *   - EV 候选字段 0x4df5c8 的语义/编码未像快门/光圈那样经实验确认；
 *     离线反汇编显示 set_ev(int) 把参数钳制到 0..18，并且末尾写的是全局
 *     0x338654，而它读取 UI_Get_Value(4) 后钳制到 0..2。所以在只读探针
 *     确认“哪个地址随 EV 变化、值的编码是什么”之前，绝不要打开 EV 写入。
 *   - ISO 索引 0x4df648 / 0x4df64c、光圈 0x4df5e2 等只做了 Ghidra 语义推导，
 *     未做写入实验；且只写一份字段可能不触发相机内部刷新/DB 同步。
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <sys/uio.h>

#include "params.h"
#include "params_write.h"
#include "nx_model.h"
#include "util.h"

/* 只有完成 Phase 1 只读确认后才允许打开对应开关（默认全部为 0）。 */
#ifndef PARAMS_WRITE_ENABLE_EV
#define PARAMS_WRITE_ENABLE_EV 0
#endif
#ifndef PARAMS_WRITE_ENABLE_ISO_IDX
#define PARAMS_WRITE_ENABLE_ISO_IDX 0
#endif
#ifndef PARAMS_WRITE_ENABLE_ISO_IDX_THIRD
#define PARAMS_WRITE_ENABLE_ISO_IDX_THIRD 0
#endif
#ifndef PARAMS_WRITE_ENABLE_APERTURE
#define PARAMS_WRITE_ENABLE_APERTURE 0
#endif

#define PW_MIN_INTERVAL_MS   500
#define PW_CAPTURE_COOLDOWN_MS 5000
#define PW_DIAL_MODE_PATH    "/sys/devices/platform/d4keys-polled/mode"
#define PW_EXPECTED_DIAL_M   9

struct pw_candidate {
    const char *name;
    unsigned long addr;
    unsigned int width;
    int min;
    int max;
    int enabled;
    int writable_candidate;
    const char *note;
};

static struct pw_candidate s_candidates[] = {
    /* EV：field index 4。地址/编码必须先用只读探针确认。 */
    { "ev", 0x4df5c8UL, 4, 0, 18, PARAMS_WRITE_ENABLE_EV, 1,
      "candidate; set_ev clamps arg 0..18 and writes global 0x338654; probe first" },
    /* ISO 整档索引：0=AUTO,1=100,...9=25600（来自逆向文档） */
    { "iso_idx", 0x4df648UL, 4, 0, 9, PARAMS_WRITE_ENABLE_ISO_IDX, 1,
      "whole-stop index; may not refresh 0x4df64c / actual ISO" },
    /* ISO 1/3 档索引：0=AUTO,1=100,2=125,3=160,...；上限 25 来自 set_iso 的 cmp #0x19 */
    { "iso_idx_third", 0x4df64cUL, 4, 0, 25, PARAMS_WRITE_ENABLE_ISO_IDX_THIRD, 1,
      "1/3-stop index; encoding/upper bound must be verified by probe" },
    /* 光圈 x10：u16 且非 4 字节对齐，单写可能与 fno/av16 不一致 */
    { "aperture10", 0x4df5e2UL, 2, 10, 400, PARAMS_WRITE_ENABLE_APERTURE, 1,
      "u16 non-4-byte-aligned; inconsistent with fno/av16 risk; not recommended" },
    /* 只读诊断项（永不允许写入） */
    { "ev_diag_338654", 0x338654UL, 4, 0, 0, 0, 0,
      "diagnostic only; global written by set_ev at end" },
    { "iso_actual_5c3890", 0x5c3890UL, 4, 0, 0, 0, 0,
      "diagnostic only; actual ISO read by /api/v1/params" },
};

static long long s_last_capture_ms = 0;
static long long s_last_write_ms = 0;

static long pw_vm_read(int pid, unsigned long addr, void *buf, size_t len)
{
#ifdef SYS_process_vm_readv
    struct iovec local, remote;
    local.iov_base = buf;
    local.iov_len = len;
    remote.iov_base = (void *) addr;
    remote.iov_len = len;
    return syscall(SYS_process_vm_readv, pid, &local, 1, &remote, 1, 0);
#else
    (void) pid; (void) addr; (void) buf; (void) len;
    errno = ENOSYS;
    return -1;
#endif
}

static long pw_vm_write(int pid, unsigned long addr, const void *buf, size_t len)
{
#ifdef SYS_process_vm_writev
    struct iovec local, remote;
    local.iov_base = (void *) buf;
    local.iov_len = len;
    remote.iov_base = (void *) addr;
    remote.iov_len = len;
    return syscall(SYS_process_vm_writev, pid, &local, 1, &remote, 1, 0);
#else
    (void) pid; (void) addr; (void) buf; (void) len;
    errno = ENOSYS;
    return -1;
#endif
}

static int pw_fail(struct params_write_result *out, int status, const char *error)
{
    out->ok = 0;
    out->status = status;
    out->error = error;
    return -1;
}

static const struct pw_candidate *pw_lookup(const char *name)
{
    int i;

    if (name == NULL) return NULL;
    for (i = 0; i < (int) (sizeof(s_candidates) / sizeof(s_candidates[0])); i++) {
        if (strcmp(s_candidates[i].name, name) == 0) return &s_candidates[i];
    }
    return NULL;
}

static int pw_read_small(const char *path, char *buf, size_t cap)
{
    int fd;
    ssize_t n;

    if (cap == 0) return -1;
    fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    n = read(fd, buf, cap - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';
    return (int) n;
}

static int pw_dial_mode(int *mode_out)
{
    char buf[32];
    char *end = NULL;
    long v;

    if (pw_read_small(PW_DIAL_MODE_PATH, buf, sizeof(buf)) < 0) return -1;
    errno = 0;
    v = strtol(buf, &end, 10);
    if (end == buf || errno != 0) return -1;
    *mode_out = (int) v;
    return 0;
}

static int pw_pid_is_camera(int pid)
{
    char path[64], comm[32];

    if (pid <= 0) return 0;
    snprintf(path, sizeof(path), "/proc/%d/comm", pid);
    if (pw_read_small(path, comm, sizeof(comm)) < 0) return 0;
    comm[strcspn(comm, "\r\n")] = '\0';
    return strcmp(comm, "di-camera-app-n") == 0 ||
           strcmp(comm, "di-camera-app") == 0;
}

/* /proc/<pid>/stat 第 22 字段 starttime，用于识别 pid 复用/进程重启 */
static int pw_pid_starttime(int pid, unsigned long long *out)
{
    char path[64], buf[1024];
    char *p, *tok;
    int field;
    ssize_t n;
    int fd;

    if (pid <= 0) return -1;
    snprintf(path, sizeof(path), "/proc/%d/stat", pid);
    fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';

    p = strrchr(buf, ')');
    if (p == NULL) return -1;
    p++;
    field = 3; /* ')' 后面第一个 token 是第 3 字段 state */
    while (*p != '\0') {
        char *end = NULL;
        unsigned long long v;

        while (*p == ' ') p++;
        if (*p == '\0') break;
        tok = p;
        while (*p != '\0' && *p != ' ') p++;
        if (*p != '\0') { *p = '\0'; p++; }
        if (field == 22) {
            errno = 0;
            v = strtoull(tok, &end, 10);
            if (end == tok || errno != 0) return -1;
            *out = v;
            return 0;
        }
        field++;
    }
    return -1;
}

/* 返回 1 = 有可写映射覆盖 [addr, addr+len)，0 = 没有，-1 = 读 maps 失败 */
static int pw_maps_writable(int pid, unsigned long addr, unsigned int len)
{
    char path[64], line[512];
    FILE *f;

    if (pid <= 0) return -1;
    snprintf(path, sizeof(path), "/proc/%d/maps", pid);
    f = fopen(path, "r");
    if (f == NULL) return -1;
    while (fgets(line, sizeof(line), f) != NULL) {
        unsigned long start = 0, end = 0;
        char perms[8] = { 0 };
        if (sscanf(line, "%lx-%lx %7s", &start, &end, perms) != 3) continue;
        if (perms[0] == '\0' || perms[1] != 'w') continue;
        if (addr >= start && addr + len <= end) {
            fclose(f);
            return 1;
        }
    }
    fclose(f);
    return 0;
}

static int pw_read_raw(int pid, unsigned long addr, unsigned int width,
                       unsigned int *out)
{
    unsigned char raw[4] = { 0, 0, 0, 0 };
    int n;

    if (width != 2 && width != 4) return -1;
    n = (int) pw_vm_read(pid, addr, raw, width);
    if (n != (int) width) return -1;
    if (width == 2) {
        *out = (unsigned int) raw[0] | ((unsigned int) raw[1] << 8);
    } else {
        *out = (unsigned int) raw[0] | ((unsigned int) raw[1] << 8) |
               ((unsigned int) raw[2] << 16) | ((unsigned int) raw[3] << 24);
    }
    return 0;
}

static int pw_write_raw(int pid, unsigned long addr, unsigned int width,
                        unsigned int value)
{
    unsigned char raw[4];
    long n;

    if (width != 2 && width != 4) return -1;
    raw[0] = (unsigned char) value;
    raw[1] = (unsigned char) (value >> 8);
    if (width == 4) {
        raw[2] = (unsigned char) (value >> 16);
        raw[3] = (unsigned char) (value >> 24);
    }
    errno = 0;
    n = pw_vm_write(pid, addr, raw, width);
    return n == (long) width ? 0 : -1;
}

void params_write_note_input(const char *command)
{
    if (command == NULL) return;
    if (strstr(command, "S1") != NULL ||
        strstr(command, "S2") != NULL ||
        strstr(command, "Super_L") != NULL ||
        strstr(command, "Super_R") != NULL ||
        strstr(command, "XF86WebCam") != NULL) {
        s_last_capture_ms = get_current_time();
    }
}

int params_write_set(const char *field, int value, int confirm,
                     struct params_write_result *out)
{
    const struct pw_candidate *c;
    long long now = get_current_time();
    int pid = -1;
    int mode = -1;
    unsigned long long st_before = 0, st_mid = 0, st_after = 0;
    unsigned int before_u = 0, after1 = 0, after2 = 0, rb = 0;

    if (out == NULL) return -1;
    memset(out, 0, sizeof(*out));
    out->field = field;
    out->requested = value;
    out->pid = -1;
    out->addr = 0;

    if (!confirm) return pw_fail(out, 403, "confirmation required: pass confirm=1");

    if (get_nx_model() != NX_MODEL_NX300) {
        return pw_fail(out, 403, "only NX300 is supported by this draft");
    }
    if (get_nx_model_version() == NULL ||
        strstr(get_nx_model_version(), "1.45") == NULL) {
        return pw_fail(out, 403, "only NX300 firmware 1.45 is supported");
    }

    c = pw_lookup(field);
    if (c == NULL) return pw_fail(out, 400, "unknown field");
    out->addr = c->addr;
    out->before = 0;
    out->after = 0;
    if (!c->writable_candidate) {
        return pw_fail(out, 403, "diagnostic field is read-only");
    }
    if (!c->enabled) {
        return pw_fail(out, 403,
                       "field is disabled: confirm address/encoding with read-only probe first "
                       "and enable its compile-time switch");
    }
    if (value < c->min || value > c->max) {
        return pw_fail(out, 400, "value outside allowed whitelist range");
    }

    if (pw_dial_mode(&mode) != 0 || mode != PW_EXPECTED_DIAL_M) {
        return pw_fail(out, 403, "camera dial is not in M mode (sysfs mode != 9)");
    }
    if (s_last_capture_ms > 0 &&
        now - s_last_capture_ms < PW_CAPTURE_COOLDOWN_MS) {
        return pw_fail(out, 409, "recent shutter/record input; wait 5s before writing");
    }
    if (s_last_write_ms > 0 && now - s_last_write_ms < PW_MIN_INTERVAL_MS) {
        return pw_fail(out, 409, "rate limited: wait at least 500ms between writes");
    }

    pid = params_find_pid();
    out->pid = pid;
    if (pid <= 0) return pw_fail(out, 503, "di-camera-app process not found");
    if (!pw_pid_is_camera(pid)) {
        return pw_fail(out, 503, "cached pid is no longer di-camera-app");
    }
    if (pw_pid_starttime(pid, &st_before) != 0) {
        return pw_fail(out, 503, "cannot read camera process starttime");
    }
    if (pw_maps_writable(pid, c->addr, c->width) != 1) {
        return pw_fail(out, 503, "target address is not in a writable mapping");
    }
    if (pw_read_raw(pid, c->addr, c->width, &before_u) != 0) {
        return pw_fail(out, 503, "read-before failed");
    }
    out->before = (int) before_u;
    if ((int) before_u < c->min || (int) before_u > c->max) {
        return pw_fail(out, 409,
                       "read-before value outside expected range; refusing write");
    }
    if ((int) before_u == value) {
        out->after = out->before;
        out->verified = 1;
        out->ok = 1;
        out->status = 200;
        out->error = NULL;
        return 0;
    }

    /* 写前最后一次复查身份/模式，缩小 TOCTOU 窗口 */
    if (pw_dial_mode(&mode) != 0 || mode != PW_EXPECTED_DIAL_M) {
        return pw_fail(out, 403, "mode changed before write");
    }
    if (pw_pid_starttime(pid, &st_mid) != 0 || st_mid != st_before ||
        !pw_pid_is_camera(pid)) {
        return pw_fail(out, 409, "camera process identity changed before write");
    }

    if (pw_write_raw(pid, c->addr, c->width, (unsigned int) value) != 0) {
        return pw_fail(out, 500, "process_vm_writev failed");
    }
    s_last_write_ms = now;
    out->rollback_needed = 1;

    usleep(20000);
    if (pw_read_raw(pid, c->addr, c->width, &after1) != 0) after1 = 0xffffffffu;
    usleep(100000);
    if (pw_read_raw(pid, c->addr, c->width, &after2) != 0) after2 = 0xffffffffu;
    out->after = (after2 == 0xffffffffu) ? -1 : (int) after2;

    if (after1 == (unsigned int) value && after2 == (unsigned int) value &&
        pw_dial_mode(&mode) == 0 && mode == PW_EXPECTED_DIAL_M &&
        pw_pid_starttime(pid, &st_after) == 0 && st_after == st_before &&
        pw_pid_is_camera(pid)) {
        out->verified = 1;
        out->ok = 1;
        out->status = 200;
        out->error = NULL;
        return 0;
    }

    /* 校验失败：单次尝试回滚到原值（不循环重试） */
    if (pw_pid_is_camera(pid) && pw_dial_mode(&mode) == 0) {
        if (pw_write_raw(pid, c->addr, c->width, before_u) == 0) {
            usleep(20000);
            if (pw_read_raw(pid, c->addr, c->width, &rb) == 0 &&
                rb == before_u) {
                out->rolled_back = 1;
            }
        }
    }
    if (!out->rolled_back) {
        return pw_fail(out, 502,
                       "readback mismatch and rollback failed; camera may be modified; reboot to restore");
    }
    return pw_fail(out, 502, "readback mismatch; rolled back to original value");
}

int params_write_candidates_json(char *buf, size_t cap)
{
    int pid = params_find_pid();
    int mode = -1;
    int i, used;

    if (buf == NULL || cap < 256) return -1;
    (void) pw_dial_mode(&mode);
    used = snprintf(buf, cap,
                    "{\"mode\":%d,\"pid\":%d,\"read_only\":true,\"items\":[",
                    mode, pid);
    if (used < 0) return -1;

    for (i = 0; i < (int) (sizeof(s_candidates) / sizeof(s_candidates[0])); i++) {
        const struct pw_candidate *c = &s_candidates[i];
        unsigned int v = 0;
        int have = (pid > 0 && pw_read_raw(pid, c->addr, c->width, &v) == 0);
        int n;

        if (used >= (int) cap - 200) break;
        n = snprintf(buf + used, cap - (size_t) used,
                     "%s{\"field\":\"%s\",\"addr\":%lu,\"width\":%u,"
                     "\"min\":%d,\"max\":%d,\"enabled\":%s,",
                     i ? "," : "", c->name, c->addr, c->width,
                     c->min, c->max, c->enabled ? "true" : "false");
        if (n < 0 || used + n >= (int) cap) break;
        used += n;
        if (have) {
            n = snprintf(buf + used, cap - (size_t) used, "\"value\":%d,",
                         (int) v);
        } else {
            n = snprintf(buf + used, cap - (size_t) used, "\"value\":null,");
        }
        if (n < 0 || used + n >= (int) cap) break;
        used += n;
        n = snprintf(buf + used, cap - (size_t) used, "\"note\":\"%s\"}",
                     c->note);
        if (n < 0 || used + n >= (int) cap) break;
        used += n;
    }
    if (used >= (int) cap - 4) return -1;
    snprintf(buf + used, cap - (size_t) used, "]}");
    return 0;
}
