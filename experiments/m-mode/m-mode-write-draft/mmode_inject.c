/*
 * mmode_inject.c - NX300 1.45 M-mode write-path injector DRAFT (ptrace, ARM EABI5)
 *
 * STATUS: DRAFT ONLY. Not run on any camera. Requires explicit --confirm.
 * Default invocation is a read-only dry-run plan (no ptrace attach at all).
 *
 * What it does (Plan A', see D:/nx300work/out/m-mode-write-path.md):
 *   Attaches only to the chosen thread (default: main thread TID == PID, which
 *   normally runs the UI/ISAF event loop), saves its registers + scratch stack,
 *   writes the two authoritative ISO fields directly, then calls the app's own
 *   official helpers in-process on that thread:
 *       UI_Set_DB_Value_Capture_Menu(0x10, whole_idx)  -> prefman app1 0x64
 *       UI_Set_DB_Value_Capture_Menu(0x12, third_idx)  -> prefman app1 0x6c
 *       UI_Set_Exceptional_Value_And_Dim_On_Item_Change(0x1a) -> UI caches/OSD aux
 *       UI_Set_Attributes(0x1a, whole_idx) -> mm_camera_set_usr_attributes(handle,4,ISO)
 *                                            + post-ISO attribute updater 0x1b8bd0
 *       UI_Set_Attributes(0x1b, third_idx) -> same ISO value, redundant safety
 *   Then restores the thread registers/stack, detaches, waits 400ms, reads back
 *   fields + prefman + actual ISO (0x5c3890). On mismatch it attempts ONE
 *   rollback to the saved original values and reports the result.
 *
 * Hard guards (refuse to write unless all pass):
 *   - process is di-camera-app(-n), starttime unchanged across checks
 *   - physical dial mode (sysfs d4keys-polled/mode) == 9 (M)
 *   - firmware fingerprint: entry instruction words at the 3 called functions match 1.45
 *   - iso_whole_idx / iso_third_idx / actual ISO pair consistent and in range
 *   - target ISO is a whole-stop value present in both tables, differs from current
 *   - only ISO path enabled in this draft (AV/TV/EV left as documented TODO)
 *   - --confirm required for any attach/write
 *   - never calls prefman save / prefman.sh / st key
 *
 * Build (PC, zig cc):
 *   zig cc -target arm-linux-musleabi -mcpu=cortex_a9 -O2 -static \
 *       -o mmode_inject mmode_inject.c
 * Deploy to /tmp/mmode_inject (tmpfs) on camera.
 *
 * Usage:
 *   ./mmode_inject                       # dry-run plan (read-only, no ptrace)
 *   ./mmode_inject --iso 1600            # still dry-run
 *   ./mmode_inject --iso 1600 --confirm  # UNTESTED write path; needs owner approval
 *   ./mmode_inject --rollback /tmp/nx300_mmode_backup.txt --confirm
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef __NR_process_vm_readv
#define __NR_process_vm_readv 376
#endif
#ifndef __NR_process_vm_writev
#define __NR_process_vm_writev 377
#endif
#ifndef PTRACE_GETREGSET
#define PTRACE_GETREGSET 0x4204
#endif
#ifndef PTRACE_SETREGSET
#define PTRACE_SETREGSET 0x4205
#endif
#ifndef PTRACE_GETREGS
#define PTRACE_GETREGS 12
#endif
#ifndef PTRACE_SETREGS
#define PTRACE_SETREGS 13
#endif

#define NT_PRSTATUS 1
#define ARM_REG_R0 0
#define ARM_REG_SP 13
#define ARM_REG_LR 14
#define ARM_REG_PC 15
#define ARM_REG_CPSR 16
#define ARM_NREGS 18
#define CPSR_T_BIT 0x20u

/* stock 1.45 addresses (non-PIE ET_EXEC) */
#define ADDR_FIELD_ISO_WHOLE   0x4df648UL
#define ADDR_FIELD_ISO_THIRD   0x4df64cUL
#define ADDR_ISO_ACTUAL        0x5c3890UL
#define ADDR_ISO_MAX           0x5c3894UL
#define ADDR_MODE_3F0          0x4dfbacUL
#define ADDR_ISO_STEP          0x4df72cUL
#define ADDR_EV_INDEX          0x4df5c4UL
#define ADDR_AV16              0x4df5e4UL
#define ADDR_TV16_USER         0x4df5e8UL
#define ADDR_TV16_ACTUAL       0x4df5b8UL
#define FUNC_UI_SET_DB_CAPTURE 0x159584UL
#define FUNC_UI_SET_ATTR       0x1b3ff0UL
#define FUNC_UI_SET_EXCEPT     0x16dbd8UL
/* expected first words (little-endian "push {fp, lr}..." = 0xe92d4800) */
#define WORD_PUSH_FP_LR        0xe92d4800UL
#define DIAL_MODE_PATH "/sys/devices/platform/d4keys-polled/mode"
#define BACKUP_PATH "/tmp/nx300_mmode_backup.txt"
#define PREFMAN_BIN "/usr/bin/prefman"

struct arm_regs {
    uint32_t r[ARM_NREGS];
};

static const int ISO_WHOLE[10] = {0, 100, 200, 400, 800, 1600, 3200, 6400, 12800, 25600};
static const int ISO_THIRD[26] = {0, 100, 125, 160, 200, 250, 320, 400, 500, 640,
                                  800, 1000, 1250, 1600, 2000, 2500, 3200, 4000, 5000, 6400,
                                  8000, 10000, 12800, 16000, 20000, 25600};

/* ------------------------------------------------------------------------- */
static int vm_read(int pid, unsigned long addr, void *buf, size_t len)
{
    struct iovec l, r;
    l.iov_base = buf; l.iov_len = len;
    r.iov_base = (void *)addr; r.iov_len = len;
    return (int)syscall(__NR_process_vm_readv, pid, &l, 1, &r, 1, 0);
}

static int vm_write(int pid, unsigned long addr, const void *buf, size_t len)
{
    struct iovec l, r;
    l.iov_base = (void *)buf; l.iov_len = len;
    r.iov_base = (void *)addr; r.iov_len = len;
    return (int)syscall(__NR_process_vm_writev, pid, &l, 1, &r, 1, 0);
}

static int read_u32(int pid, unsigned long addr, uint32_t *out)
{
    uint32_t v = 0;
    if (vm_read(pid, addr, &v, 4) != 4) return -1;
    *out = v;
    return 0;
}

static int write_u32(int pid, unsigned long addr, uint32_t v)
{
    if (vm_write(pid, addr, &v, 4) != 4) return -1;
    return 0;
}

static int pid_is_camera(int pid)
{
    char path[64], comm[32];
    FILE *f;
    if (pid <= 0) return 0;
    snprintf(path, sizeof(path), "/proc/%d/comm", pid);
    f = fopen(path, "r");
    if (!f) return 0;
    if (!fgets(comm, sizeof(comm), f)) { fclose(f); return 0; }
    fclose(f);
    comm[strcspn(comm, "\r\n")] = 0;
    return strcmp(comm, "di-camera-app-n") == 0 || strcmp(comm, "di-camera-app") == 0;
}

static int find_camera_pid(void)
{
    DIR *d = opendir("/proc");
    struct dirent *e;
    if (!d) return -1;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        int pid = atoi(e->d_name);
        if (pid_is_camera(pid)) { closedir(d); return pid; }
    }
    closedir(d);
    return -1;
}

static int pid_starttime(int pid, unsigned long long *out)
{
    char path[64], buf[1024];
    FILE *f;
    char *p;
    int field;
    if (pid <= 0) return -1;
    snprintf(path, sizeof(path), "/proc/%d/stat", pid);
    f = fopen(path, "r");
    if (!f) return -1;
    if (!fgets(buf, sizeof(buf), f)) { fclose(f); return -1; }
    fclose(f);
    p = strrchr(buf, ')');
    if (!p) return -1;
    p++;
    field = 3;
    while (*p) {
        char *tok, *end = NULL;
        unsigned long long v;
        while (*p == ' ') p++;
        if (!*p) break;
        tok = p;
        while (*p && *p != ' ') p++;
        if (*p) *p++ = 0;
        if (field == 22) {
            errno = 0;
            v = strtoull(tok, &end, 10);
            if (end == tok || errno) return -1;
            *out = v;
            return 0;
        }
        field++;
    }
    return -1;
}

static int dial_mode(void)
{
    char buf[32] = {0};
    int fd = open(DIAL_MODE_PATH, O_RDONLY);
    int n = (fd >= 0) ? (int)read(fd, buf, sizeof(buf) - 1) : -1;
    if (fd >= 0) close(fd);
    if (n <= 0) return -1;
    return atoi(buf);
}

static int pref_get_long(int off, int *out)
{
    char cmd[128], buf[512];
    FILE *f;
    snprintf(cmd, sizeof(cmd), PREFMAN_BIN " get 1 0x%x l 2>/dev/null", off);
    f = popen(cmd, "r");
    if (!f) return -1;
    while (fgets(buf, sizeof(buf), f)) {
        char *p = strstr(buf, "value");
        if (p) {
            char *eq = strchr(p, '=');
            if (eq) {
                int v = atoi(eq + 1);
                *out = v;
                /* drain remaining */
                while (fgets(buf, sizeof(buf), f)) { }
                pclose(f);
                return 0;
            }
        }
    }
    pclose(f);
    return -1;
}

static int whole_index(int iso)
{
    int i;
    for (i = 0; i < 10; i++) if (ISO_WHOLE[i] == iso) return i;
    return -1;
}

static int third_index(int iso)
{
    int i;
    for (i = 0; i < 26; i++) if (ISO_THIRD[i] == iso) return i;
    return -1;
}

/* find mapping containing addr; returns 0 and start/end when found */
static int map_lookup(int pid, unsigned long addr, unsigned long *start,
                      unsigned long *end, int *writable, int *executable)
{
    char path[64], line[512];
    FILE *f;
    snprintf(path, sizeof(path), "/proc/%d/maps", pid);
    f = fopen(path, "r");
    if (!f) return -1;
    while (fgets(line, sizeof(line), f)) {
        unsigned long s = 0, e = 0;
        char perms[8] = {0};
        if (sscanf(line, "%lx-%lx %7s", &s, &e, perms) != 3) continue;
        if (addr >= s && addr < e) {
            *start = s; *end = e;
            if (writable) *writable = (perms[1] == 'w');
            if (executable) *executable = (perms[2] == 'x');
            fclose(f);
            return 0;
        }
    }
    fclose(f);
    return -1;
}

/* ------------------------------------------------------------------------- */
/* ptrace helpers */
static int get_regs(pid_t tid, struct arm_regs *r)
{
    struct iovec iov;
    memset(r, 0, sizeof(*r));
    iov.iov_base = r; iov.iov_len = sizeof(*r);
    if (ptrace(PTRACE_GETREGSET, tid, (void *)(long)NT_PRSTATUS, &iov) == 0 &&
        iov.iov_len == sizeof(*r)) return 0;
    errno = 0;
    if (ptrace(PTRACE_GETREGS, tid, NULL, r) == 0) return 0;
    return -1;
}

static int set_regs(pid_t tid, const struct arm_regs *r)
{
    struct iovec iov;
    iov.iov_base = (void *)r; iov.iov_len = sizeof(*r);
    if (ptrace(PTRACE_SETREGSET, tid, (void *)(long)NT_PRSTATUS, &iov) == 0) return 0;
    errno = 0;
    if (ptrace(PTRACE_SETREGS, tid, NULL, (void *)r) == 0) return 0;
    return -1;
}

static int wait_stopped(pid_t tid, int timeout_ms, int *status)
{
    int waited = 0;
    while (waited < timeout_ms) {
        pid_t p = waitpid(tid, status, WNOHANG);
        if (p == tid) return 0;
        if (p == -1) return -1;
        usleep(2000);
        waited += 2;
    }
    return -2; /* timeout */
}

struct inject_ctx {
    int pid;
    pid_t tid;
    struct arm_regs saved;
    unsigned long sp_new;
    unsigned long scratch_lo, scratch_len;
    unsigned char *scratch_copy;
    int attached;
    int stuck;
    int timeout_ms;
};

static int inject_call(struct inject_ctx *c, unsigned long func,
                       uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3,
                       uint32_t *ret)
{
    struct arm_regs r = c->saved;
    int st = 0, events = 0;
    r.r[ARM_REG_R0] = a0;
    r.r[1] = a1;
    r.r[2] = a2;
    r.r[3] = a3;
    r.r[ARM_REG_SP] = (uint32_t)c->sp_new;
    r.r[ARM_REG_LR] = 0; /* unmapped return sentinel -> SIGSEGV */
    r.r[ARM_REG_PC] = (uint32_t)func;
    r.r[ARM_REG_CPSR] &= ~CPSR_T_BIT; /* ARM state */
    if (set_regs(c->tid, &r) != 0) {
        fprintf(stderr, "inject: SETREGS failed: %s\n", strerror(errno));
        return -1;
    }
    if (ptrace(PTRACE_CONT, c->tid, NULL, NULL) != 0) {
        fprintf(stderr, "inject: PTRACE_CONT failed: %s\n", strerror(errno));
        return -1;
    }
    for (;;) {
        int w = wait_stopped(c->tid, c->timeout_ms, &st);
        if (w == -2) {
            fprintf(stderr, "inject: TIMEOUT calling %#lx (thread still running, do not reuse)\n", func);
            c->stuck = 1;
            return -2;
        }
        if (w != 0) {
            fprintf(stderr, "inject: waitpid failed: %s\n", strerror(errno));
            return -1;
        }
        if (WIFEXITED(st) || WIFSIGNALED(st)) {
            fprintf(stderr, "inject: target died while calling %#lx\n", func);
            return -1;
        }
        if (!WIFSTOPPED(st)) continue;
        {
            int sig = WSTOPSIG(st);
            struct arm_regs cur;
            if (get_regs(c->tid, &cur) != 0) {
                fprintf(stderr, "inject: GETREGS after stop failed\n");
                return -1;
            }
            if (sig == SIGSEGV && cur.r[ARM_REG_PC] < 0x1000u) {
                /* returned to LR=0 */
                if (ret) *ret = cur.r[ARM_REG_R0];
                /* thread is stopped at sentinel; caller will reset regs */
                return 0;
            }
            if (sig == SIGSEGV || sig == SIGBUS || sig == SIGABRT || sig == SIGILL) {
                fprintf(stderr,
                        "inject: fatal signal %d inside %#lx (pc=%#x lr=%#x r0=%#x r1=%#x)\n",
                        sig, func, cur.r[ARM_REG_PC], cur.r[ARM_REG_LR],
                        cur.r[ARM_REG_R0], cur.r[1]);
                return -1;
            }
            if (++events > 8) {
                fprintf(stderr, "inject: too many signal stops calling %#lx\n", func);
                return -1;
            }
            /* forward async signal (SIGSTOP suppressed) and keep waiting */
            if (sig == SIGSTOP) {
                if (ptrace(PTRACE_CONT, c->tid, NULL, NULL) != 0) return -1;
            } else {
                if (ptrace(PTRACE_CONT, c->tid, NULL, (void *)(long)sig) != 0) return -1;
            }
        }
    }
}

static void ctx_detach_restore(struct inject_ctx *c)
{
    if (!c->attached) return;
    if (c->stuck) {
        fprintf(stderr, "inject: thread stuck; leaving it to tracer-exit detach (camera may need reboot)\n");
        return;
    }
    if (c->scratch_copy && c->scratch_len) {
        if (vm_write(c->pid, c->scratch_lo, c->scratch_copy, c->scratch_len) !=
            (int)c->scratch_len) {
            size_t i;
            fprintf(stderr, "inject: warning: scratch stack restore via process_vm_writev failed, trying POKEDATA\n");
            for (i = 0; i + 4 <= c->scratch_len; i += 4) {
                uint32_t w;
                memcpy(&w, c->scratch_copy + i, 4);
                ptrace(PTRACE_POKEDATA, c->tid, (void *)(c->scratch_lo + i), (void *)(long)w);
            }
        }
    }
    if (set_regs(c->tid, &c->saved) != 0)
        fprintf(stderr, "inject: warning: SETREGS restore failed: %s\n", strerror(errno));
    if (ptrace(PTRACE_DETACH, c->tid, NULL, NULL) != 0)
        fprintf(stderr, "inject: warning: DETACH failed: %s\n", strerror(errno));
    c->attached = 0;
}

static int ctx_attach(struct inject_ctx *c)
{
    int st = 0, w;
    unsigned long s = 0, e = 0, sp, lo, hi;
    int wr = 0, ex = 0;
    char tpath[64];

    snprintf(tpath, sizeof(tpath), "/proc/%d/task/%d", c->pid, (int)c->tid);
    if (access(tpath, F_OK) != 0) {
        fprintf(stderr, "inject: tid %d not found\n", (int)c->tid);
        return -1;
    }
    if (ptrace(PTRACE_ATTACH, c->tid, NULL, NULL) != 0) {
        fprintf(stderr, "inject: PTRACE_ATTACH tid %d failed: %s\n", (int)c->tid, strerror(errno));
        return -1;
    }
    w = wait_stopped(c->tid, 1500, &st);
    if (w != 0) {
        fprintf(stderr, "inject: attach wait failed (%d)\n", w);
        return -1;
    }
    c->attached = 1;
    if (get_regs(c->tid, &c->saved) != 0) {
        fprintf(stderr, "inject: GETREGS failed: %s\n", strerror(errno));
        ctx_detach_restore(c);
        return -1;
    }
    sp = c->saved.r[ARM_REG_SP];
    if (map_lookup(c->pid, sp, &s, &e, &wr, &ex) != 0 || !wr) {
        fprintf(stderr, "inject: cannot find writable stack mapping for SP=%#lx\n", sp);
        ctx_detach_restore(c);
        return -1;
    }
    /* choose scratch region 0x6000 below SP if it fits above stack_start+0x2000 */
    if (sp > s + 0x8000UL) c->sp_new = (sp - 0x6000UL) & ~7UL;
    else if (sp > s + 0x3000UL) c->sp_new = (sp - 0x2000UL) & ~7UL;
    else {
        fprintf(stderr, "inject: stack too small (sp=%#lx map=%#lx-%#lx)\n", sp, s, e);
        ctx_detach_restore(c);
        return -1;
    }
    /* save 0x2000 bytes below sp_new */
    lo = c->sp_new - 0x2000UL;
    hi = c->sp_new;
    if (lo < s) lo = s;
    c->scratch_lo = lo;
    c->scratch_len = hi - lo;
    c->scratch_copy = (unsigned char *)malloc(c->scratch_len);
    if (!c->scratch_copy ||
        vm_read(c->pid, c->scratch_lo, c->scratch_copy, c->scratch_len) !=
            (int)c->scratch_len) {
        fprintf(stderr, "inject: cannot snapshot scratch stack %#lx+%#lx\n",
                c->scratch_lo, c->scratch_len);
        ctx_detach_restore(c);
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
static int check_func_word(int pid, unsigned long addr, unsigned long *got)
{
    uint32_t w = 0;
    if (read_u32(pid, addr, &w) != 0) return -1;
    *got = w;
    return 0;
}

static int do_sequence(int pid, int tid, int whole, int third, int timeout_ms, int do_ptrace)
{
    struct inject_ctx c;
    uint32_t ret = 0;
    int rc = 0;

    memset(&c, 0, sizeof(c));
    c.pid = pid;
    c.tid = (pid_t)(tid > 0 ? tid : pid);
    c.timeout_ms = timeout_ms;

    if (!do_ptrace) {
        printf("# DRY-RUN (no ptrace attach): planned sequence for ISO whole=%d third=%d\n",
               whole, third);
        printf("  write32 0x%lx = %d\n", ADDR_FIELD_ISO_WHOLE, whole);
        printf("  write32 0x%lx = %d\n", ADDR_FIELD_ISO_THIRD, third);
        printf("  call 0x%lx(0x10, %d)   # UI_Set_DB_Value_Capture_Menu -> prefman 0x64\n",
               FUNC_UI_SET_DB_CAPTURE, whole);
        printf("  call 0x%lx(0x12, %d)   # UI_Set_DB_Value_Capture_Menu -> prefman 0x6c\n",
               FUNC_UI_SET_DB_CAPTURE, third);
        printf("  call 0x%lx(0x1a, 0)    # UI_Set_Exceptional_Value_And_Dim_On_Item_Change\n",
               FUNC_UI_SET_EXCEPT);
        printf("  call 0x%lx(0x1a, %d)   # UI_Set_Attributes -> mm_camera_set_usr_attributes(handle,4,%d)\n",
               FUNC_UI_SET_ATTR, whole, ISO_WHOLE[whole]);
        printf("  call 0x%lx(0x1b, %d)   # UI_Set_Attributes (same ISO value, safety)\n",
               FUNC_UI_SET_ATTR, third);
        return 0;
    }

    if (ctx_attach(&c) != 0) return -1;
    printf("# attached tid=%d sp=%#lx scratch=%#lx+%#lx\n",
           (int)c.tid, (unsigned long)c.saved.r[ARM_REG_SP], c.scratch_lo, c.scratch_len);

    /* 1) direct field writes (authoritative UI values) */
    if (write_u32(pid, ADDR_FIELD_ISO_WHOLE, (uint32_t)whole) != 0 ||
        write_u32(pid, ADDR_FIELD_ISO_THIRD, (uint32_t)third) != 0) {
        fprintf(stderr, "inject: field write failed: %s\n", strerror(errno));
        ctx_detach_restore(&c);
        return -1;
    }
    /* 2) force prefman DB offsets regardless of UI_Get_Value(0x3f0) mapping */
    if (inject_call(&c, FUNC_UI_SET_DB_CAPTURE, 0x10, (uint32_t)whole, 0, 0, &ret) != 0) { rc = -1; goto out; }
    printf("# call UI_Set_DB_Value_Capture_Menu(0x10,%d) ret=%#x\n", whole, ret);
    if (inject_call(&c, FUNC_UI_SET_DB_CAPTURE, 0x12, (uint32_t)third, 0, 0, &ret) != 0) { rc = -1; goto out; }
    printf("# call UI_Set_DB_Value_Capture_Menu(0x12,%d) ret=%#x\n", third, ret);
    /* 3) refresh UI caches/OSD aux (ISO branch) */
    if (inject_call(&c, FUNC_UI_SET_EXCEPT, 0x1a, 0, 0, 0, &ret) != 0) { rc = -1; goto out; }
    printf("# call UI_Set_Exceptional_Value_And_Dim_On_Item_Change(0x1a) ret=%#x\n", ret);
    /* 4) apply to camera: mm_camera_set_usr_attributes + post-ISO attrs */
    if (inject_call(&c, FUNC_UI_SET_ATTR, 0x1a, (uint32_t)whole, 0, 0, &ret) != 0) { rc = -1; goto out; }
    printf("# call UI_Set_Attributes(0x1a,%d) ret=%#x\n", whole, ret);
    if (inject_call(&c, FUNC_UI_SET_ATTR, 0x1b, (uint32_t)third, 0, 0, &ret) != 0) { rc = -1; goto out; }
    printf("# call UI_Set_Attributes(0x1b,%d) ret=%#x\n", third, ret);

out:
    ctx_detach_restore(&c);
    free(c.scratch_copy);
    c.scratch_copy = NULL;
    return rc;
}

static void write_backup(int pid, unsigned long long st,
                         uint32_t iso_w, uint32_t iso_t, int pref_w, int pref_t)
{
    FILE *f = fopen(BACKUP_PATH, "w");
    if (!f) {
        fprintf(stderr, "backup: cannot write %s: %s\n", BACKUP_PATH, strerror(errno));
        return;
    }
    fprintf(f, "# NX300 mmode_inject backup\n");
    fprintf(f, "pid=%d\nstarttime=%llu\niso_whole=%u\niso_third=%u\npref64=%d\npref6c=%d\n",
            pid, st, iso_w, iso_t, pref_w, pref_t);
    fclose(f);
    printf("# backup saved to %s\n", BACKUP_PATH);
}

static int read_backup(const char *path, int *whole, int *third)
{
    FILE *f = fopen(path, "r");
    char line[256];
    int w = -1, t = -1;
    if (!f) return -1;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "iso_whole=", 10) == 0) w = atoi(line + 10);
        else if (strncmp(line, "iso_third=", 10) == 0) t = atoi(line + 10);
    }
    fclose(f);
    if (w < 0 || t < 0) return -1;
    *whole = w; *third = t;
    return 0;
}

static int do_peek(int pid, int tid)
{
    struct inject_ctx c;
    memset(&c, 0, sizeof(c));
    c.pid = pid;
    c.tid = (pid_t)(tid > 0 ? tid : pid);
    if (ctx_attach(&c) != 0) return -1;
    printf("# PEEK tid=%d (attach + GETREGS + detach, no writes)\n", (int)c.tid);
    printf("  r0=%#x r1=%#x r2=%#x r3=%#x\n", c.saved.r[0], c.saved.r[1], c.saved.r[2], c.saved.r[3]);
    printf("  r4=%#x r5=%#x r6=%#x r7=%#x\n", c.saved.r[4], c.saved.r[5], c.saved.r[6], c.saved.r[7]);
    printf("  sp=%#x lr=%#x pc=%#x cpsr=%#x\n", c.saved.r[ARM_REG_SP], c.saved.r[ARM_REG_LR],
           c.saved.r[ARM_REG_PC], c.saved.r[ARM_REG_CPSR]);
    printf("  pc_in_range: ui_text(0x70000..0x210000)=%s  libc(%#x)=%s\n",
           (c.saved.r[ARM_REG_PC] >= 0x70000 && c.saved.r[ARM_REG_PC] < 0x210000) ? "yes" : "no",
           c.saved.r[ARM_REG_PC], "n/a");
    printf("  scratch_sp_plan=%#lx\n", c.sp_new);
    ctx_detach_restore(&c);
    free(c.scratch_copy);
    return 0;
}

int main(int argc, char **argv)
{
    int pid = -1, iso = -1, confirm = 0, timeout_ms = 3000, rollback = 0;
    int tid_opt = -1, peek = 0;
    const char *backup_file = BACKUP_PATH;
    int i;
    unsigned long long st0 = 0, st1 = 0, st2 = 0;
    uint32_t iso_w = 0, iso_t = 0, actual = 0, actual_max = 0, mode3 = 0, step = 0;
    uint32_t av = 0, tv = 0, ev = 0, tv_act = 0;
    int pref_w = -1, pref_t = -1;
    int target_w = -1, target_t = -1, dm;
    unsigned long w0 = 0, w1 = 0, w2 = 0;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--pid") == 0 && i + 1 < argc) pid = atoi(argv[++i]);
        else if (strcmp(argv[i], "--tid") == 0 && i + 1 < argc) tid_opt = atoi(argv[++i]);
        else if (strcmp(argv[i], "--peek") == 0) peek = 1;
        else if (strcmp(argv[i], "--iso") == 0 && i + 1 < argc) iso = atoi(argv[++i]);
        else if (strcmp(argv[i], "--confirm") == 0) confirm = 1;
        else if (strcmp(argv[i], "--dry-run") == 0) confirm = 0;
        else if (strcmp(argv[i], "--timeout-ms") == 0 && i + 1 < argc) timeout_ms = atoi(argv[++i]);
        else if (strcmp(argv[i], "--rollback") == 0) {
            rollback = 1;
            if (i + 1 < argc && argv[i + 1][0] != '-') backup_file = argv[++i];
        } else {
            fprintf(stderr, "unknown arg: %s\n", argv[i]);
            return 2;
        }
    }

    if (pid <= 0) pid = find_camera_pid();
    if (pid <= 0 || !pid_is_camera(pid)) {
        fprintf(stderr, "ERROR: di-camera-app(-n) not found\n");
        return 1;
    }
    printf("# pid=%d\n", pid);
    if (pid_starttime(pid, &st0) != 0) {
        fprintf(stderr, "ERROR: cannot read starttime\n");
        return 1;
    }
    dm = dial_mode();
    printf("# starttime=%llu dial_mode=%d (expect 9=M)\n", st0, dm);

    /* read-only baseline */
    if (read_u32(pid, ADDR_FIELD_ISO_WHOLE, &iso_w) ||
        read_u32(pid, ADDR_FIELD_ISO_THIRD, &iso_t) ||
        read_u32(pid, ADDR_ISO_ACTUAL, &actual) ||
        read_u32(pid, ADDR_ISO_MAX, &actual_max) ||
        read_u32(pid, ADDR_MODE_3F0, &mode3) ||
        read_u32(pid, ADDR_ISO_STEP, &step) ||
        read_u32(pid, ADDR_AV16, &av) ||
        read_u32(pid, ADDR_TV16_USER, &tv) ||
        read_u32(pid, ADDR_EV_INDEX, &ev) ||
        read_u32(pid, ADDR_TV16_ACTUAL, &tv_act)) {
        fprintf(stderr, "ERROR: baseline read failed: %s\n", strerror(errno));
        return 1;
    }
    (void)pref_get_long(0x64, &pref_w);
    (void)pref_get_long(0x6c, &pref_t);
    printf("# baseline: iso_whole=%u iso_third=%u actual_iso=%u iso_max=%u mode_3f0=%u iso_step=%u\n",
           iso_w, iso_t, actual, actual_max, mode3, step);
    printf("# baseline: pref64=%d pref6c=%d av16=%u tv16_user=%u tv16_actual=%u ev_idx=%u\n",
           pref_w, pref_t, av, tv, tv_act, ev);
    printf("# mapping: mode_3f0=%u -> %s (ISO db 0x10/0x12 vs fallback 0x11/0x13)\n",
           mode3, ((mode3 >= 2 && mode3 <= 6) || mode3 == 0x1c) ? "normal" : "fallback(this tool forces 0x10/0x12)");

    if (peek) {
        if (!confirm) {
            printf("# --peek requires --confirm (it briefly attaches a thread read-only); rerun with --peek --confirm\n");
            return 0;
        }
        return do_peek(pid, tid_opt) == 0 ? 0 : 1;
    }

    if (rollback) {
        int ow = -1, ot = -1;
        if (read_backup(backup_file, &ow, &ot) != 0) {
            fprintf(stderr, "ERROR: cannot parse backup %s\n", backup_file);
            return 1;
        }
        target_w = ow; target_t = ot;
        iso = (ow < 10) ? ISO_WHOLE[ow] : -1;
        printf("# ROLLBACK target from %s: whole=%d third=%d iso=%d\n", backup_file, ow, ot, iso);
    } else {
        if (iso <= 0) {
            printf("# no --iso given: read-only dry-run only (no attach)\n");
            do_sequence(pid, tid_opt, (int)iso_w, (int)iso_t, timeout_ms, 0);
            return 0;
        }
        target_w = whole_index(iso);
        target_t = third_index(iso);
        if (target_w < 0 || target_t < 0) {
            fprintf(stderr, "ERROR: ISO %d not in whole/third table (whole-stop values only)\n", iso);
            return 1;
        }
    }

    /* guards */
    if (iso_w >= 10 || iso_t >= 26 || ISO_WHOLE[iso_w] != ISO_THIRD[iso_t]) {
        fprintf(stderr, "ERROR: baseline ISO pair inconsistent (whole=%u -> %d, third=%u -> %d); refusing\n",
                iso_w, iso_w < 10 ? ISO_WHOLE[iso_w] : -1,
                iso_t, iso_t < 26 ? ISO_THIRD[iso_t] : -1);
        return 1;
    }
    if (actual > 51200 || actual < 50) {
        fprintf(stderr, "ERROR: actual ISO out of range (%u); refusing\n", actual);
        return 1;
    }
    if (target_w == (int)iso_w && target_t == (int)iso_t && (int)iso_w < 10 && ISO_WHOLE[iso_w] == iso) {
        printf("# target ISO %d already active (whole=%d third=%d); nothing to do\n", iso, target_w, target_t);
        return 0;
    }
    if (iso > (int)actual_max && actual_max >= 50) {
        fprintf(stderr, "ERROR: ISO %d above iso_max %u; refusing\n", iso, actual_max);
        return 1;
    }
    if (dm != 9) {
        fprintf(stderr, "ERROR: dial mode=%d != 9 (M); refusing\n", dm);
        return 1;
    }
    if (check_func_word(pid, FUNC_UI_SET_DB_CAPTURE, &w0) || w0 != WORD_PUSH_FP_LR ||
        check_func_word(pid, FUNC_UI_SET_ATTR, &w1) || w1 != WORD_PUSH_FP_LR ||
        check_func_word(pid, FUNC_UI_SET_EXCEPT, &w2) || w2 != WORD_PUSH_FP_LR) {
        fprintf(stderr, "ERROR: function fingerprint mismatch: %#lx %#lx %#lx (expect %#lx); firmware != 1.45?\n",
                w0, w1, w2, (unsigned long)WORD_PUSH_FP_LR);
        return 1;
    }
    {
        unsigned long s, e; int ex = 0, wr = 0;
        if (map_lookup(pid, FUNC_UI_SET_ATTR, &s, &e, &wr, &ex) != 0 || !ex) {
            fprintf(stderr, "ERROR: UI_Set_Attributes address not in executable mapping\n");
            return 1;
        }
    }

    printf("# PLAN: ISO %u -> %d (whole %u -> %d, third %u -> %d)\n",
           actual, iso, iso_w, target_w, iso_t, target_t);
    if (!confirm) {
        do_sequence(pid, tid_opt, target_w, target_t, timeout_ms, 0);
        printf("# dry-run only; re-run with --confirm to actually inject (UNTESTED on hardware)\n");
        return 0;
    }

    /* confirm-time rechecks */
    if (pid_starttime(pid, &st1) != 0 || st1 != st0 || !pid_is_camera(pid) || dial_mode() != 9) {
        fprintf(stderr, "ERROR: state changed before write; aborting\n");
        return 1;
    }

    write_backup(pid, st0, iso_w, iso_t, pref_w, pref_t);

    if (do_sequence(pid, tid_opt, target_w, target_t, timeout_ms, 1) != 0) {
        fprintf(stderr, "ERROR: injection sequence failed; attempting rollback\n");
        (void)do_sequence(pid, tid_opt, (int)iso_w, (int)iso_t, timeout_ms, 1);
        return 1;
    }
    usleep(400000);

    /* verify read-only */
    {
        uint32_t nw = 0, nt = 0, na = 0, nmode = 0;
        int npw = -1, npt = -1;
        int ok = 0;
        (void)read_u32(pid, ADDR_FIELD_ISO_WHOLE, &nw);
        (void)read_u32(pid, ADDR_FIELD_ISO_THIRD, &nt);
        (void)read_u32(pid, ADDR_ISO_ACTUAL, &na);
        (void)read_u32(pid, ADDR_MODE_3F0, &nmode);
        (void)pref_get_long(0x64, &npw);
        (void)pref_get_long(0x6c, &npt);
        (void)pid_starttime(pid, &st2);
        printf("# after: field_whole=%u field_third=%u pref64=%d pref6c=%d actual_iso=%u mode_3f0=%u starttime=%llu\n",
               nw, nt, npw, npt, na, nmode, st2);
        ok = (nw == (uint32_t)target_w && nt == (uint32_t)target_t &&
              npw == target_w && npt == target_t && na == (uint32_t)iso &&
              st2 == st0 && pid_is_camera(pid) && dial_mode() == 9);
        if (ok) {
            printf("RESULT: OK verified (fields+prefman+actual iso all match)\n");
            return 0;
        }
        printf("RESULT: MISMATCH; rolling back once\n");
    }
    (void)do_sequence(pid, tid_opt, (int)iso_w, (int)iso_t, timeout_ms, 1);
    usleep(400000);
    {
        uint32_t nw = 0, nt = 0, na = 0;
        int npw = -1, npt = -1;
        (void)read_u32(pid, ADDR_FIELD_ISO_WHOLE, &nw);
        (void)read_u32(pid, ADDR_FIELD_ISO_THIRD, &nt);
        (void)read_u32(pid, ADDR_ISO_ACTUAL, &na);
        (void)pref_get_long(0x64, &npw);
        (void)pref_get_long(0x6c, &npt);
        if (nw == iso_w && nt == iso_t && npw == (int)iso_w && npt == (int)iso_t) {
            printf("ROLLBACK: field/pref restored (field_whole=%u third=%u pref64=%d pref6c=%d); actual_iso=%u\n",
                   nw, nt, npw, npt, na);
        } else {
            printf("ROLLBACK: INCOMPLETE (field_whole=%u third=%u pref64=%d pref6c=%d actual_iso=%u) - manual check/reboot needed\n",
                   nw, nt, npw, npt, na);
        }
    }
    return 1;
}
