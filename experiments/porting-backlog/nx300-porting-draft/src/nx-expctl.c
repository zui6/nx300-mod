/*
 * nx-expctl.c - NX300 (firmware 1.45) M-mode exposure helper, offline draft 0.1.
 *
 * Route: stock /usr/bin/prefman (application preference DB in shared memory)
 *        + optional stock /usr/bin/st key mode bounce, as used by MultiNX
 *        on NX300 (APPID=1, 0x08 Av*16, 0x10 Tv*16, 0x18 EV index read-only,
 *        0x64 ISO whole-stop, 0x6c ISO 1/3-stop read-only diagnostic).
 *
 * Hard rules encoded here:
 *   - NEVER calls `prefman save` (no MTD/Flash write; reboot restores stock).
 *   - NEVER writes camera process memory, system partitions, or autoexec.sh.
 *   - Only writes while sysfs dial mode == 9 (M) and the single NX300 camera
 *     process (/usr/bin/di-camera-app-nx300) is found.
 *   - Every set is read back through `prefman get`; only one field per call.
 *   - Serve mode starts READ-ONLY unless --allow-write is given; mode bounce
 *     additionally needs --allow-bounce.
 *   - EV (0x18) is read-only here: write is rejected (use key injection).
 *
 * Build: only on the remote build machine with /home/zui/nx300build/nxbuild.sh.
 * See ../README.md and ../verify-plan.md.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <poll.h>

#define EXPCTL_VERSION "0.1-draft"
#define MODE_PATH "/sys/devices/platform/d4keys-polled/mode"
#define PREFMAN_PATH "/usr/bin/prefman"
#define ST_PATH "/usr/bin/st"
#define CAMERA_EXE "/usr/bin/di-camera-app-nx300"
#define LAST_FILE "/tmp/nx-expctl-last"
#define LOCK_FILE "/tmp/nx-expctl.lock"

#define OFF_APERTURE 0x08UL
#define OFF_SHUTTER  0x10UL
#define OFF_EV       0x18UL
#define OFF_ISO      0x64UL
#define OFF_ISO_THIRD 0x6cUL

/* ---- NX300 tables (MultiNX/NX300.pde; see multi-nx-camera-control-analysis.md) ---- */

static const int aperture_values[20] = {
    41, 48, 53, 58, 64, 69, 75, 80, 85, 91,
    96, 101, 107, 112, 117, 123, 128, 133, 139, 144
};
static const char *const aperture_labels[20] = {
    "F2.4", "F2.8", "F3.2", "F3.5", "F4.0", "F4.5", "F5.0", "F5.6", "F6.3", "F7.1",
    "F8.0", "F9.0", "F10", "F11", "F13", "F14", "F16", "F18", "F20", "F22"
};

/* index 0 = Bulb, index 1 = 30" (both raw -80, ambiguous): not writable. */
static const int shutter_values[55] = {
    -80, -80, -75, -69, -64, -59, -53, -48, -43, -37,
    -32, -27, -21, -16, -11, -5, 0, 5, 11, 16,
    21, 27, 32, 37, 43, 48, 53, 59, 64, 69,
    75, 80, 85, 91, 96, 101, 107, 112, 117, 123,
    128, 133, 139, 144, 149, 155, 160, 165, 171, 176,
    181, 187, 192, 197, 202
};
static const char *const shutter_labels[55] = {
    "Bulb", "30\"", "25\"", "20\"", "15\"", "13\"", "10\"", "8\"", "6\"", "5\"",
    "4\"", "3\"", "2.5\"", "2\"", "1.6\"", "1.3\"", "1\"", "0.8\"", "0.6\"", "0.5\"",
    "0.4\"", "0.3\"", "1/4", "1/5", "1/6", "1/8", "1/10", "1/13", "1/15", "1/20",
    "1/25", "1/30", "1/40", "1/50", "1/60", "1/80", "1/100", "1/125", "1/160", "1/200",
    "1/250", "1/320", "1/400", "1/500", "1/640", "1/800", "1/1000", "1/1250", "1/1600", "1/2000",
    "1/2500", "1/3200", "1/4000", "1/5000", "1/6000"
};

/* ISO PAS: 0=AUTO, 1=100, 2=200, 3=400, 4=800, 5=1600, 6=3200, 7=6400, 8=12800, 9=25600 */
static const char *const iso_labels[10] = {
    "AUTO", "ISO 100", "ISO 200", "ISO 400", "ISO 800", "ISO 1600",
    "ISO 3200", "ISO 6400", "ISO 12800", "ISO 25600"
};

/* ISO 1/3-step index (0x6c, read-only diagnostic): 3200 -> 16, see
 * m-mode-prefman-design.md §4.2.  MultiNX only writes 0x64; reading 0x6c
 * lets the operator check whether the camera kept both copies in sync. */
static const char *const iso_third_labels[26] = {
    "AUTO", "100", "125", "160", "200", "250", "320", "400", "500", "640",
    "800", "1000", "1250", "1600", "2000", "2500", "3200", "4000", "5000", "6400",
    "8000", "10000", "12800", "16000", "20000", "25600"
};

/* EVC index (0x18, read-only diagnostic): OSD mapping on NX300 1.45 is NOT
 * verified (measured raw 18 while EV display value is still unknown), so no
 * label is asserted here. */
enum field_id { F_APERTURE = 1, F_SHUTTER = 2, F_ISO = 3, F_EV = 4, F_ISO_THIRD = 5 };

struct field_def {
    int id;
    const char *name;
    unsigned long offset;
    int writable;
};

static const struct field_def g_fields[] = {
    { F_APERTURE,  "aperture",  OFF_APERTURE,  1 },
    { F_SHUTTER,   "shutter",   OFF_SHUTTER,   1 },
    { F_ISO,       "iso",       OFF_ISO,       1 },
    { F_ISO_THIRD, "iso_third", OFF_ISO_THIRD, 0 },
    { F_EV,        "ev",        OFF_EV,        0 }
};
#define FIELD_COUNT (sizeof(g_fields) / sizeof(g_fields[0]))

struct server_opts {
    int port;
    char bind_addr[64];
    int allow_write;
    int allow_bounce;
    const char *log_path;
};

struct last_write {
    int valid;
    char field[16];
    unsigned long offset;
    int before;
    int after;
    int bounced;
    time_t ts;
};

static FILE *g_log = NULL;
static volatile sig_atomic_t g_stop = 0;

/* ---- small helpers ---- */

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void log_msg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void log_msg(const char *fmt, ...)
{
    char line[1024];
    va_list ap;
    int n = snprintf(line, sizeof line, "[%ld] ", (long)time(NULL));
    if (n < 0) n = 0;
    if ((size_t)n >= sizeof line) n = (int)sizeof line - 1;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof line - (size_t)n, fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s\n", line);
    if (g_log) {
        fprintf(g_log, "%s\n", line);
        fflush(g_log);
    }
}

struct sbuf {
    char *p;
    size_t cap;
    size_t len;
};

static void sb_init(struct sbuf *b, char *buf, size_t cap)
{
    b->p = buf;
    b->cap = cap;
    b->len = 0;
    if (cap) buf[0] = '\0';
}

static void sb_putc(struct sbuf *b, char c)
{
    if (b->len + 1 < b->cap) {
        b->p[b->len++] = c;
        b->p[b->len] = '\0';
    }
}

static void sb_puts(struct sbuf *b, const char *s)
{
    while (s && *s) sb_putc(b, *s++);
}

static void sb_printf(struct sbuf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void sb_printf(struct sbuf *b, const char *fmt, ...)
{
    va_list ap;
    int n;
    if (b->len + 1 >= b->cap) return;
    va_start(ap, fmt);
    n = vsnprintf(b->p + b->len, b->cap - b->len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t add = (size_t)n;
        if (add > b->cap - 1 - b->len) add = b->cap - 1 - b->len;
        b->len += add;
    }
}

static void sb_json_str(struct sbuf *b, const char *s)
{
    if (!s) s = "";
    sb_putc(b, '"');
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        switch (c) {
        case '"':  sb_puts(b, "\\\""); break;
        case '\\': sb_puts(b, "\\\\"); break;
        case '\n': sb_puts(b, "\\n"); break;
        case '\r': sb_puts(b, "\\r"); break;
        case '\t': sb_puts(b, "\\t"); break;
        default:
            if (c < 0x20) sb_printf(b, "\\u%04x", (unsigned)c);
            else sb_putc(b, (char)c);
            break;
        }
    }
    sb_putc(b, '"');
}

static void trim_inplace(char *s)
{
    size_t n = strlen(s);
    char *p = s;
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' ||
                     s[n - 1] == ' ' || s[n - 1] == '\t'))
        s[--n] = '\0';
    while (*p == ' ' || *p == '\t') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

static int ci_contains(const char *hay, const char *needle)
{
    size_t nl = strlen(needle);
    if (!nl) return 1;
    for (; hay && *hay; hay++) {
        size_t i = 0;
        while (i < nl && hay[i] &&
               tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == nl) return 1;
    }
    return 0;
}

static int read_small_file(const char *path, char *buf, size_t cap)
{
    int fd;
    ssize_t n;
    if (!cap) return -1;
    fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    n = read(fd, buf, cap - 1);
    close(fd);
    if (n < 0) return -1;
    buf[n] = '\0';
    return (int)n;
}

static int parse_int_strict(const char *s, int *out)
{
    char *end = NULL;
    long v;
    if (!s || !*s) return 0;
    errno = 0;
    v = strtol(s, &end, 10);
    if (errno != 0 || end == s || (end && *end != '\0')) return 0;
    if (v < INT_MIN || v > INT_MAX) return 0;
    *out = (int)v;
    return 1;
}

/* Run argv (no shell), capture stdout+stderr, bounded by timeout_ms. Returns:
 *   >= 0 : child exit status (or 128+signal)
 *   -1   : fork/pipe failure
 *   -2   : timed out (child killed)
 *   -3   : child could not be reaped (killed)
 */
static int run_capture(char *const argv[], char *out, size_t outsz, int timeout_ms)
{
    int pfd[2];
    pid_t pid;
    size_t used = 0;
    struct timeval start;
    int status = 0;
    int reaped = 0;
    int timedout = 0;

    if (out && outsz) out[0] = '\0';
    if (pipe(pfd) != 0) return -1;
    pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        close(pfd[0]);
        if (dup2(pfd[1], STDOUT_FILENO) < 0) _exit(127);
        if (dup2(pfd[1], STDERR_FILENO) < 0) _exit(127);
        if (pfd[1] > 2) close(pfd[1]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);
    gettimeofday(&start, NULL);
    for (;;) {
        struct timeval now;
        long elapsed;
        struct pollfd p;
        int pr;
        gettimeofday(&now, NULL);
        elapsed = (now.tv_sec - start.tv_sec) * 1000L +
                  (now.tv_usec - start.tv_usec) / 1000L;
        if (elapsed >= timeout_ms) {
            timedout = 1;
            break;
        }
        p.fd = pfd[0];
        p.events = POLLIN;
        p.revents = 0;
        pr = poll(&p, 1, (int)(timeout_ms - elapsed));
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;
        if (p.revents & (POLLIN | POLLHUP | POLLERR)) {
            char buf[512];
            ssize_t n = read(pfd[0], buf, sizeof buf);
            if (n > 0) {
                if (out && outsz > 0 && used + 1 < outsz) {
                    size_t take = (size_t)n;
                    if (take > outsz - 1 - used) take = outsz - 1 - used;
                    memcpy(out + used, buf, take);
                    used += take;
                    out[used] = '\0';
                }
            } else if (n == 0) {
                break;
            } else if (errno != EINTR && errno != EAGAIN) {
                break;
            }
        }
    }
    close(pfd[0]);
    if (timedout) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
        if (out && outsz) snprintf(out, outsz, "timeout after %d ms", timeout_ms);
        return -2;
    }
    for (int i = 0; i < 100; i++) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) {
            reaped = 1;
            break;
        }
        if (r < 0) break;
        usleep(10000);
    }
    if (!reaped) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
        return -3;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return -3;
}

/* ---- prefman / st wrappers ---- */

static int prefman_get(unsigned long offset, int *value_out, char *err, size_t errsz)
{
    char offbuf[24];
    char out[1024];
    char *argv[6];
    char *p, *end = NULL;
    long v;
    int rc;

    if (err && errsz) err[0] = '\0';
    snprintf(offbuf, sizeof offbuf, "0x%lx", offset);
    argv[0] = (char *)PREFMAN_PATH;
    argv[1] = (char *)"get";
    argv[2] = (char *)"1";
    argv[3] = offbuf;
    argv[4] = (char *)"l";
    argv[5] = NULL;
    rc = run_capture(argv, out, sizeof out, 3000);
    if (rc != 0) {
        if (err && errsz) snprintf(err, errsz, "prefman get rc=%d out=%.200s", rc, out);
        return -1;
    }
    if (ci_contains(out, "fail") || ci_contains(out, "error")) {
        if (err && errsz) snprintf(err, errsz, "prefman get reported error: %.200s", out);
        return -1;
    }
    p = strstr(out, "value =");
    if (!p) {
        if (err && errsz) snprintf(err, errsz, "prefman get output has no value: %.200s", out);
        return -1;
    }
    p += 7;
    while (*p == ' ' || *p == '\t') p++;
    errno = 0;
    v = strtol(p, &end, 10);
    if (errno != 0 || end == p || v < -1000000L || v > 1000000L) {
        /* Fallback: some builds/values may only give "(0x...)" hex. */
        char *h = strstr(out, "(0x");
        if (h) {
            unsigned long uv;
            errno = 0;
            uv = strtoul(h + 3, &end, 16);
            if (errno == 0 && end != h + 3) {
                if (uv >= 0x80000000UL) {
                    long sv = (long)(int)(uv & 0xffffffffUL);
                    if (sv >= -1000000L && sv <= 1000000L) {
                        *value_out = (int)sv;
                        return 0;
                    }
                } else if (uv <= 1000000UL) {
                    *value_out = (int)uv;
                    return 0;
                }
            }
        }
        if (err && errsz) snprintf(err, errsz, "prefman get value unparsable: %.200s", out);
        return -1;
    }
    *value_out = (int)v;
    return 0;
}

static int prefman_set(unsigned long offset, int value, char *err, size_t errsz)
{
    char offbuf[24];
    char valbuf[24];
    char out[1024];
    char *argv[8];
    char e2[256];
    int rc, rb = 0;

    if (err && errsz) err[0] = '\0';
    snprintf(offbuf, sizeof offbuf, "0x%lx", offset);
    snprintf(valbuf, sizeof valbuf, "%d", value);
    argv[0] = (char *)PREFMAN_PATH;
    argv[1] = (char *)"set";
    argv[2] = (char *)"1";
    argv[3] = offbuf;
    argv[4] = (char *)"l";
    argv[5] = valbuf;
    argv[6] = NULL;
    rc = run_capture(argv, out, sizeof out, 3000);
    if (rc != 0) {
        if (err && errsz) snprintf(err, errsz, "prefman set rc=%d out=%.200s", rc, out);
        return -1;
    }
    if (ci_contains(out, "fail") || ci_contains(out, "error")) {
        if (err && errsz) snprintf(err, errsz, "prefman set reported error: %.200s", out);
        return -1;
    }
    if (prefman_get(offset, &rb, e2, sizeof e2) != 0) {
        if (err && errsz) snprintf(err, errsz, "prefman set readback failed: %.200s", e2);
        return -1;
    }
    if (rb != value) {
        if (err && errsz)
            snprintf(err, errsz, "prefman set readback mismatch expected=%d actual=%d", value, rb);
        return -1;
    }
    return 0;
}

static int st_mode(const char *mode, char *err, size_t errsz)
{
    char out[512];
    char *argv[5];
    int rc;

    if (err && errsz) err[0] = '\0';
    argv[0] = (char *)ST_PATH;
    argv[1] = (char *)"key";
    argv[2] = (char *)"mode";
    argv[3] = (char *)mode;
    argv[4] = NULL;
    rc = run_capture(argv, out, sizeof out, 3000);
    if (rc != 0) {
        if (err && errsz) snprintf(err, errsz, "st key mode %s rc=%d out=%.160s", mode, rc, out);
        return -1;
    }
    if (ci_contains(out, "fail") || ci_contains(out, "error") || ci_contains(out, "usage")) {
        if (err && errsz) snprintf(err, errsz, "st key mode %s error: %.160s", mode, out);
        return -1;
    }
    return 0;
}

/* smart -> sleep 1 s -> m; retry returning to M a few times so a failed
 * acknowledgement does not leave the dial in SMART. */
static int do_mode_bounce(char *err, size_t errsz)
{
    char e2[256];
    int i;

    if (err && errsz) err[0] = '\0';
    if (access(ST_PATH, X_OK) != 0) {
        if (err && errsz) snprintf(err, errsz, "/usr/bin/st is unavailable");
        return -1;
    }
    if (st_mode("smart", err, errsz) != 0) return -1;
    usleep(1000000);
    if (st_mode("m", err, errsz) == 0) {
        usleep(1000000);
        return 0;
    }
    for (i = 0; i < 2; i++) {
        usleep(500000);
        if (st_mode("m", e2, sizeof e2) == 0) {
            usleep(1000000);
            return 0;
        }
    }
    return -1;
}

/* ---- machine / camera identity checks ---- */

static int mode_raw(void)
{
    char buf[32];
    char *end = NULL;
    long v;
    if (read_small_file(MODE_PATH, buf, sizeof buf) <= 0) return -1;
    trim_inplace(buf);
    v = strtol(buf, &end, 10);
    if (end == buf) return -1;
    return (int)v;
}

static int is_numeric(const char *s)
{
    if (!s || !*s) return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return 0;
    }
    return 1;
}

static int find_camera(char *err, size_t errsz, pid_t *pid_out,
                       char *comm_out, size_t commsz,
                       char *exe_out, size_t exesz)
{
    DIR *d;
    struct dirent *de;
    pid_t found = -1;
    int count = 0;

    if (err && errsz) err[0] = '\0';
    d = opendir("/proc");
    if (!d) {
        if (err && errsz) snprintf(err, errsz, "opendir /proc failed: %s", strerror(errno));
        return -1;
    }
    while ((de = readdir(d)) != NULL) {
        char path[128];
        char comm[64];
        char exepath[128];
        char exe[256];
        ssize_t n;

        if (!is_numeric(de->d_name)) continue;
        snprintf(path, sizeof path, "/proc/%s/comm", de->d_name);
        if (read_small_file(path, comm, sizeof comm) <= 0) continue;
        trim_inplace(comm);
        if (strncmp(comm, "di-camera-app", 13) != 0) continue;
        snprintf(exepath, sizeof exepath, "/proc/%s/exe", de->d_name);
        n = readlink(exepath, exe, sizeof exe - 1);
        if (n <= 0) continue;
        exe[n] = '\0';
        if (strcmp(exe, CAMERA_EXE) != 0) continue;
        count++;
        found = (pid_t)strtol(de->d_name, NULL, 10);
        if (comm_out && commsz) snprintf(comm_out, commsz, "%s", comm);
        if (exe_out && exesz) snprintf(exe_out, exesz, "%s", exe);
    }
    closedir(d);
    if (count != 1) {
        if (err && errsz) {
            if (count == 0) snprintf(err, errsz, "camera process %s not found", CAMERA_EXE);
            else snprintf(err, errsz, "multiple camera processes matched (%d)", count);
        }
        return -1;
    }
    if (pid_out) *pid_out = found;
    return 0;
}

/* ---- field table helpers ---- */

static const struct field_def *field_by_name(const char *name)
{
    size_t i;
    if (!name) return NULL;
    for (i = 0; i < FIELD_COUNT; i++) {
        if (strcmp(g_fields[i].name, name) == 0) return &g_fields[i];
    }
    return NULL;
}

static int value_is_valid(const struct field_def *f, int v)
{
    int i;
    switch (f->id) {
    case F_APERTURE:
        for (i = 0; i < 20; i++) {
            if (aperture_values[i] == v) return 1;
        }
        return 0;
    case F_SHUTTER:
        /* indices 0..1 are Bulb/30" sharing raw -80: intentionally refused */
        for (i = 2; i < 55; i++) {
            if (shutter_values[i] == v) return 1;
        }
        return 0;
    case F_ISO:
        return v >= 1 && v <= 9; /* 0 = AUTO refused */
    case F_EV:
    case F_ISO_THIRD:
    default:
        return 0; /* EV / iso_third are read-only in this draft */
    }
}

static const char *field_label(const struct field_def *f, int raw)
{
    int i;
    switch (f->id) {
    case F_APERTURE:
        for (i = 0; i < 20; i++) {
            if (aperture_values[i] == raw) return aperture_labels[i];
        }
        return "?";
    case F_SHUTTER:
        for (i = 0; i < 55; i++) {
            if (shutter_values[i] == raw) return shutter_labels[i];
        }
        return "?";
    case F_ISO:
        if (raw >= 0 && raw <= 9) return iso_labels[raw];
        return "?";
    case F_EV:
        return "unverified-index";
    case F_ISO_THIRD:
        if (raw >= 0 && raw <= 25) return iso_third_labels[raw];
        return "?";
    default:
        return "?";
    }
}

/* ---- last-write backup (RAM only: /tmp is tmpfs) ---- */

static void last_write_read(struct last_write *lw)
{
    FILE *fp;
    char line[160];

    memset(lw, 0, sizeof *lw);
    fp = fopen(LAST_FILE, "r");
    if (!fp) return;
    while (fgets(line, sizeof line, fp)) {
        char key[32];
        char val[96];
        trim_inplace(line);
        if (sscanf(line, "%31[^=]=%95s", key, val) != 2) continue;
        if (strcmp(key, "field") == 0) snprintf(lw->field, sizeof lw->field, "%s", val);
        else if (strcmp(key, "offset") == 0) lw->offset = strtoul(val, NULL, 0);
        else if (strcmp(key, "before") == 0) lw->before = atoi(val);
        else if (strcmp(key, "after") == 0) lw->after = atoi(val);
        else if (strcmp(key, "bounced") == 0) lw->bounced = atoi(val);
        else if (strcmp(key, "ts") == 0) lw->ts = (time_t)strtol(val, NULL, 10);
    }
    fclose(fp);
    if (lw->field[0] && lw->offset != 0) lw->valid = 1;
}

static int last_write_save(const struct last_write *lw)
{
    char tmp[64];
    FILE *fp;
    int fd;

    snprintf(tmp, sizeof tmp, "%s.tmp", LAST_FILE);
    fp = fopen(tmp, "w");
    if (!fp) return -1;
    fprintf(fp, "field=%s\n", lw->field);
    fprintf(fp, "offset=0x%lx\n", lw->offset);
    fprintf(fp, "before=%d\n", lw->before);
    fprintf(fp, "after=%d\n", lw->after);
    fprintf(fp, "bounced=%d\n", lw->bounced ? 1 : 0);
    fprintf(fp, "ts=%ld\n", (long)lw->ts);
    fflush(fp);
    fd = fileno(fp);
    if (fd >= 0) fsync(fd);
    fclose(fp);
    if (rename(tmp, LAST_FILE) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

/* ---- JSON builders ---- */

static int build_status_json(char *buf, size_t cap, int writable, int bounce_allowed)
{
    struct sbuf b;
    int mode;
    char err[256] = "";
    pid_t pid = -1;
    char comm[64] = "";
    char exe[256] = "";
    int camok;
    struct last_write lw;
    size_t i;

    sb_init(&b, buf, cap);
    mode = mode_raw();
    camok = (find_camera(err, sizeof err, &pid, comm, sizeof comm, exe, sizeof exe) == 0);

    sb_puts(&b, "{\"service\":\"nx-expctl\",\"version\":\"" EXPCTL_VERSION "\",");
    sb_printf(&b, "\"writable\":%s,\"bounce_allowed\":%s,",
              writable ? "true" : "false", bounce_allowed ? "true" : "false");
    sb_printf(&b, "\"mode_sysfs\":%d,\"mode\":", mode);
    if (mode == 9) sb_puts(&b, "\"M\"");
    else if (mode < 0) sb_puts(&b, "null");
    else sb_printf(&b, "\"%d\"", mode);
    sb_puts(&b, ",\"camera\":");
    if (camok) {
        sb_printf(&b, "{\"ok\":true,\"pid\":%d,\"comm\":", (int)pid);
        sb_json_str(&b, comm);
        sb_puts(&b, ",\"exe\":");
        sb_json_str(&b, exe);
        sb_putc(&b, '}');
    } else {
        sb_puts(&b, "{\"ok\":false,\"error\":");
        sb_json_str(&b, err);
        sb_putc(&b, '}');
    }
    sb_puts(&b, ",\"prefman\":{");
    for (i = 0; i < FIELD_COUNT; i++) {
        int v = 0;
        char fe[256];
        if (i) sb_putc(&b, ',');
        sb_printf(&b, "\"%s\":", g_fields[i].name);
        if (prefman_get(g_fields[i].offset, &v, fe, sizeof fe) == 0) {
            sb_printf(&b, "{\"ok\":true,\"raw\":%d,\"label\":", v);
            sb_json_str(&b, field_label(&g_fields[i], v));
            sb_putc(&b, '}');
        } else {
            sb_puts(&b, "{\"ok\":false,\"error\":");
            sb_json_str(&b, fe);
            sb_putc(&b, '}');
        }
    }
    sb_puts(&b, "},\"last_write\":");
    last_write_read(&lw);
    if (lw.valid) {
        sb_puts(&b, "{\"field\":");
        sb_json_str(&b, lw.field);
        sb_printf(&b, ",\"offset\":\"0x%lx\",\"before\":%d,\"after\":%d,\"bounced\":%s,\"ts\":%ld}",
                  lw.offset, lw.before, lw.after, lw.bounced ? "true" : "false", (long)lw.ts);
    } else {
        sb_puts(&b, "null");
    }
    sb_putc(&b, '}');
    return 0;
}

/* Build error JSON {ok:false,error:...,message:...}. */
static int err_json(char *json, size_t jsz, const char *error, const char *message)
{
    struct sbuf b;
    sb_init(&b, json, jsz);
    sb_puts(&b, "{\"ok\":false,\"error\":");
    sb_json_str(&b, error);
    if (message && *message) {
        sb_puts(&b, ",\"message\":");
        sb_json_str(&b, message);
    }
    sb_putc(&b, '}');
    return 0;
}

/* Shared write lock. Returns fd (>=0) on success, -1 on busy/failure. */
static int lock_acquire(void)
{
    int fd = open(LOCK_FILE, O_RDONLY | O_CREAT | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void lock_release(int fd)
{
    if (fd >= 0) {
        flock(fd, LOCK_UN);
        close(fd);
    }
}

/* ---- prefman write / rollback operations ---- */

static int perform_set(const char *name, int value, int bounce, char *json, size_t jsz)
{
    struct sbuf b;
    char err[256] = "";
    const struct field_def *f;
    int mode, before = 0, after = -1, mode_after;
    int bounced = 0, ok = 1, rc = 200;
    int lockfd;
    pid_t pid = -1;
    char comm[64] = "", exe[256] = "";
    struct last_write lw;
    time_t now;
    char msg[256];

    f = field_by_name(name);
    if (!f) {
        err_json(json, jsz, "unknown_field", name ? name : "");
        return 400;
    }
    if (!f->writable) {
        err_json(json, jsz, "field_read_only", "ev write is not supported; use key injection");
        return 403;
    }
    if (!value_is_valid(f, value)) {
        snprintf(msg, sizeof msg, "value %d is not in the NX300 write table for %s", value, name);
        err_json(json, jsz, "value_not_allowed", msg);
        return 400;
    }
    if (geteuid() != 0) {
        err_json(json, jsz, "not_root", "nx-expctl must run as root");
        return 403;
    }
    if (access(PREFMAN_PATH, X_OK) != 0) {
        err_json(json, jsz, "prefman_missing", "stock /usr/bin/prefman is unavailable");
        return 503;
    }
    mode = mode_raw();
    if (mode != 9) {
        snprintf(msg, sizeof msg, "dial mode sysfs=%d, M (9) is required", mode);
        err_json(json, jsz, "not_in_M_mode", msg);
        return 409;
    }
    if (find_camera(err, sizeof err, &pid, comm, sizeof comm, exe, sizeof exe) != 0) {
        err_json(json, jsz, "camera_not_found", err);
        return 503;
    }
    last_write_read(&lw);
    now = time(NULL);
    if (lw.valid && lw.ts > 0 && now - lw.ts < 3) {
        err_json(json, jsz, "rate_limited", "wait at least 2.5 s between writes");
        return 429;
    }
    lockfd = lock_acquire();
    if (lockfd < 0) {
        err_json(json, jsz, "busy", "another nx-expctl write holds the lock");
        return 409;
    }
    if (prefman_get(f->offset, &before, err, sizeof err) != 0) {
        err_json(json, jsz, "prefman_get_failed", err);
        lock_release(lockfd);
        return 503;
    }
    if (before == value) {
        sb_init(&b, json, jsz);
        sb_printf(&b, "{\"ok\":true,\"http\":200,\"field\":\"%s\",\"offset\":\"0x%lx\","
                  "\"before\":%d,\"requested\":%d,\"after\":%d,\"changed\":false,"
                  "\"bounce_requested\":%s,\"mode_before\":%d,\"pid\":%d,"
                  "\"message\":\"already equal; no write performed\"}",
                  f->name, f->offset, before, value, before,
                  bounce ? "true" : "false", mode, (int)pid);
        lock_release(lockfd);
        return 200;
    }
    if (prefman_set(f->offset, value, err, sizeof err) != 0) {
        err_json(json, jsz, "prefman_set_failed", err);
        lock_release(lockfd);
        return 502;
    }
    /* Remember the pre-write value before any mode bounce. */
    memset(&lw, 0, sizeof lw);
    lw.valid = 1;
    snprintf(lw.field, sizeof lw.field, "%s", f->name);
    lw.offset = f->offset;
    lw.before = before;
    lw.after = value;
    lw.bounced = 0;
    lw.ts = now;
    last_write_save(&lw);

    snprintf(msg, sizeof msg, "prefman set stored and read back; verify live params/OSD/EXIF");
    mode_after = mode;
    if (bounce) {
        if (do_mode_bounce(err, sizeof err) != 0) {
            ok = 0;
            rc = 502;
            snprintf(msg, sizeof msg, "mode bounce failed (value stored in prefman only): %.140s", err);
        } else {
            bounced = 1;
            lw.bounced = 1;
            last_write_save(&lw);
        }
        mode_after = mode_raw();
        if (ok && mode_after != 9) {
            ok = 0;
            rc = 409;
            snprintf(msg, sizeof msg, "dial mode not M after bounce (sysfs=%d)", mode_after);
        }
    }
    if (prefman_get(f->offset, &after, err, sizeof err) != 0) {
        if (ok) {
            ok = 0;
            rc = 502;
            snprintf(msg, sizeof msg, "post-write readback failed: %.150s", err);
        }
    } else if (ok && after != value) {
        ok = 0;
        rc = 409;
        snprintf(msg, sizeof msg, "prefman value overwritten after write (expected=%d actual=%d)", value, after);
    }
    sb_init(&b, json, jsz);
    sb_puts(&b, "{\"ok\":");
    sb_puts(&b, ok ? "true" : "false");
    sb_printf(&b, ",\"http\":%d,\"field\":\"%s\",\"offset\":\"0x%lx\",\"before\":%d,"
              "\"requested\":%d,\"after\":%d,\"bounce_requested\":%s,\"bounced\":%s,"
              "\"mode_before\":%d,\"mode_after\":%d,\"pid\":%d,\"message\":",
              rc, f->name, f->offset, before, value, after,
              bounce ? "true" : "false", bounced ? "true" : "false",
              mode, mode_after, (int)pid);
    sb_json_str(&b, msg);
    sb_putc(&b, '}');
    lock_release(lockfd);
    return rc;
}

static int perform_rollback(int bounce, char *json, size_t jsz)
{
    struct sbuf b;
    struct last_write lw;
    char err[256] = "";
    char msg[256];
    const struct field_def *f;
    int mode, mode_after, cur = -1, after = -1;
    int ok = 1, rc = 200, bounced = 0;
    int lockfd;
    pid_t pid = -1;
    char comm[64] = "", exe[256] = "";

    last_write_read(&lw);
    if (!lw.valid) {
        err_json(json, jsz, "no_backup", "no previous nx-expctl write is recorded in /tmp/nx-expctl-last");
        return 404;
    }
    f = field_by_name(lw.field);
    if (!f || !f->writable || f->offset != lw.offset || !value_is_valid(f, lw.before)) {
        err_json(json, jsz, "backup_invalid", "saved backup does not match a writable NX300 field value");
        return 409;
    }
    if (geteuid() != 0) {
        err_json(json, jsz, "not_root", "nx-expctl must run as root");
        return 403;
    }
    if (access(PREFMAN_PATH, X_OK) != 0) {
        err_json(json, jsz, "prefman_missing", "stock /usr/bin/prefman is unavailable");
        return 503;
    }
    mode = mode_raw();
    if (mode != 9) {
        snprintf(msg, sizeof msg, "dial mode sysfs=%d, M (9) is required", mode);
        err_json(json, jsz, "not_in_M_mode", msg);
        return 409;
    }
    if (find_camera(err, sizeof err, &pid, comm, sizeof comm, exe, sizeof exe) != 0) {
        err_json(json, jsz, "camera_not_found", err);
        return 503;
    }
    lockfd = lock_acquire();
    if (lockfd < 0) {
        err_json(json, jsz, "busy", "another nx-expctl write holds the lock");
        return 409;
    }
    if (prefman_get(f->offset, &cur, err, sizeof err) != 0) {
        err_json(json, jsz, "prefman_get_failed", err);
        lock_release(lockfd);
        return 503;
    }
    if (cur == lw.before) {
        unlink(LAST_FILE);
        sb_init(&b, json, jsz);
        sb_printf(&b, "{\"ok\":true,\"http\":200,\"field\":\"%s\",\"offset\":\"0x%lx\","
                  "\"before\":%d,\"restored\":%d,\"changed\":false,\"mode_before\":%d,"
                  "\"pid\":%d,\"message\":\"already at saved value; backup cleared\"}",
                  f->name, f->offset, cur, lw.before, mode, (int)pid);
        lock_release(lockfd);
        return 200;
    }
    if (prefman_set(f->offset, lw.before, err, sizeof err) != 0) {
        err_json(json, jsz, "prefman_set_failed", err);
        lock_release(lockfd);
        return 502;
    }
    snprintf(msg, sizeof msg, "restored saved prefman value; verify live params/OSD/EXIF");
    mode_after = mode;
    if (bounce) {
        if (do_mode_bounce(err, sizeof err) != 0) {
            ok = 0;
            rc = 502;
            snprintf(msg, sizeof msg, "rollback bounce failed (value restored in prefman only): %.140s", err);
        } else {
            bounced = 1;
        }
        mode_after = mode_raw();
        if (ok && mode_after != 9) {
            ok = 0;
            rc = 409;
            snprintf(msg, sizeof msg, "dial mode not M after rollback bounce (sysfs=%d)", mode_after);
        }
    }
    if (prefman_get(f->offset, &after, err, sizeof err) != 0) {
        if (ok) {
            ok = 0;
            rc = 502;
            snprintf(msg, sizeof msg, "rollback readback failed: %.150s", err);
        }
    } else if (ok && after != lw.before) {
        ok = 0;
        rc = 409;
        snprintf(msg, sizeof msg, "rollback readback mismatch expected=%d actual=%d", lw.before, after);
    }
    if (ok) unlink(LAST_FILE);
    sb_init(&b, json, jsz);
    sb_puts(&b, "{\"ok\":");
    sb_puts(&b, ok ? "true" : "false");
    sb_printf(&b, ",\"http\":%d,\"field\":\"%s\",\"offset\":\"0x%lx\",\"before\":%d,"
              "\"requested\":%d,\"after\":%d,\"bounce_requested\":%s,\"bounced\":%s,"
              "\"mode_before\":%d,\"mode_after\":%d,\"pid\":%d,\"message\":",
              rc, f->name, f->offset, cur, lw.before, after,
              bounce ? "true" : "false", bounced ? "true" : "false",
              mode, mode_after, (int)pid);
    sb_json_str(&b, msg);
    sb_putc(&b, '}');
    lock_release(lockfd);
    return rc;
}

/* ---- minimal HTTP server ---- */

static const char HTML_PAGE[] =
"<!DOCTYPE html>\n"
"<html lang=\"zh-CN\"><head><meta charset=\"utf-8\">\n"
"<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n"
"<title>NX300 M 档远程调参 (nx-expctl)</title>\n"
"<style>\n"
"body{font-family:system-ui,Arial,sans-serif;margin:12px;background:#111;color:#ddd}\n"
"h1{font-size:18px;margin:4px 0 8px}\n"
".box{background:#1c1c1c;border:1px solid #333;border-radius:6px;padding:8px;margin:8px 0}\n"
"pre{white-space:pre-wrap;word-break:break-all;font-size:12px;margin:4px 0}\n"
"button{padding:6px 10px;margin:2px;background:#285;color:#fff;border:0;border-radius:4px}\n"
"button:disabled{background:#444;color:#888}\n"
"select{padding:4px;margin:2px;background:#222;color:#eee;border:1px solid #555}\n"
"label{display:inline-block;min-width:64px}\n"
".hint{color:#8a8;font-size:12px}\n"
".warn{color:#e96;font-size:12px}\n"
"</style></head><body>\n"
"<h1>NX300 M 档远程调参 <span class=\"hint\">nx-expctl " EXPCTL_VERSION "</span></h1>\n"
"<div class=\"box\">服务状态: <b id=\"wmode\">?</b>\n"
"<span class=\"hint\">(只读=仅查询; 可写=允许 prefman set)</span>\n"
"<pre id=\"status\">加载中...</pre></div>\n"
"<div class=\"box\">相机当前参数（只读交叉校验，来自 :8082 /api/v1/params）:\n"
"<pre id=\"live\">加载中...</pre></div>\n"
"<div class=\"box\">\n"
"<div><label>ISO</label><select id=\"iso\"></select><button id=\"b_iso\" onclick=\"applyField('iso')\">写入</button></div>\n"
"<div><label>快门</label><select id=\"shutter\"></select><button id=\"b_shutter\" onclick=\"applyField('shutter')\">写入</button></div>\n"
"<div><label>光圈</label><select id=\"aperture\"></select><button id=\"b_aperture\" onclick=\"applyField('aperture')\">写入</button></div>\n"
"<div style=\"margin-top:6px\"><label style=\"min-width:auto\"><input type=\"checkbox\" id=\"bounce\"> 写入后执行模式切换 (st key mode smart -> m)</label></div>\n"
"<div style=\"margin-top:6px\"><button id=\"b_rollback\" onclick=\"rollback()\">回滚上一次写入</button></div>\n"
"<div class=\"warn\">仅 M 档可用；不调用 prefman save；测试后请先回滚再关机/重启（正常关机流程可能 flush 偏好）；EV 仅只读诊断，写入请用按键注入。</div>\n"
"</div>\n"
"<div class=\"box\">结果:<pre id=\"result\">-</pre></div>\n"
"<script>\n"
"var ISO=[[1,'ISO 100'],[2,'ISO 200'],[3,'ISO 400'],[4,'ISO 800'],[5,'ISO 1600'],[6,'ISO 3200'],[7,'ISO 6400'],[8,'ISO 12800'],[9,'ISO 25600']];\n"
"var SHUTTER=[[-75,'25\"'],[-69,'20\"'],[-64,'15\"'],[-59,'13\"'],[-53,'10\"'],[-48,'8\"'],[-43,'6\"'],[-37,'5\"'],[-32,'4\"'],[-27,'3\"'],[-21,'2.5\"'],[-16,'2\"'],[-11,'1.6\"'],[-5,'1.3\"'],[0,'1\"'],[5,'0.8\"'],[11,'0.6\"'],[16,'0.5\"'],[21,'0.4\"'],[27,'0.3\"'],[32,'1/4'],[37,'1/5'],[43,'1/6'],[48,'1/8'],[53,'1/10'],[59,'1/13'],[64,'1/15'],[69,'1/20'],[75,'1/25'],[80,'1/30'],[85,'1/40'],[91,'1/50'],[96,'1/60'],[101,'1/80'],[107,'1/100'],[112,'1/125'],[117,'1/160'],[123,'1/200'],[128,'1/250'],[133,'1/320'],[139,'1/400'],[144,'1/500'],[149,'1/640'],[155,'1/800'],[160,'1/1000'],[165,'1/1250'],[171,'1/1600'],[176,'1/2000'],[181,'1/2500'],[187,'1/3200'],[192,'1/4000'],[197,'1/5000'],[202,'1/6000']];\n"
"var APERTURE=[[41,'F2.4'],[48,'F2.8'],[53,'F3.2'],[58,'F3.5'],[64,'F4.0'],[69,'F4.5'],[75,'F5.0'],[80,'F5.6'],[85,'F6.3'],[91,'F7.1'],[96,'F8.0'],[101,'F9.0'],[107,'F10'],[112,'F11'],[117,'F13'],[123,'F14'],[128,'F16'],[133,'F18'],[139,'F20'],[144,'F22']];\n"
"function $(id){return document.getElementById(id);}\n"
"function fill(id,arr){var s=$(id);for(var i=0;i<arr.length;i++){var o=document.createElement('option');o.value=String(arr[i][0]);o.textContent=arr[i][1];s.appendChild(o);}}\n"
"fill('iso',ISO);fill('shutter',SHUTTER);fill('aperture',APERTURE);\n"
"var ST={};\n"
"function refresh(){\n"
" fetch('api/v1/exp/status',{cache:'no-store'}).then(function(r){return r.json();}).then(function(d){\n"
"  ST=d;\n"
"  $('wmode').textContent=d.writable?'可写':'只读（服务未加 --allow-write）';\n"
"  $('status').textContent=JSON.stringify(d,null,1);\n"
"  var dis=!d.writable;\n"
"  $('b_iso').disabled=dis;$('b_shutter').disabled=dis;$('b_aperture').disabled=dis;$('b_rollback').disabled=dis;\n"
"  $('bounce').disabled=!d.bounce_allowed;\n"
"  if(d.prefman){\n"
"   if(d.prefman.iso&&d.prefman.iso.ok)$('iso').value=String(d.prefman.iso.raw);\n"
"   if(d.prefman.shutter&&d.prefman.shutter.ok)$('shutter').value=String(d.prefman.shutter.raw);\n"
"   if(d.prefman.aperture&&d.prefman.aperture.ok)$('aperture').value=String(d.prefman.aperture.raw);\n"
"  }\n"
" }).catch(function(e){$('status').textContent='status error: '+e;});\n"
" fetch('http://'+location.hostname+':8082/api/v1/params',{cache:'no-store'}).then(function(r){return r.json();}).then(function(p){\n"
"  $('live').textContent='ISO='+p.iso+'  快门='+p.shutter_num+'/'+p.shutter_den+'  光圈='+p.aperture10+'/10  tv16='+p.tv16+'  av16='+p.av16;\n"
" }).catch(function(e){$('live').textContent='(8082 不可达: '+e+')';});\n"
"}\n"
"function applyField(field){\n"
" var v=parseInt($(field).value,10);\n"
" var b=$('bounce').checked?1:0;\n"
" if(!confirm('写入 '+field+' = '+v+' ?'+(b?' 并执行模式切换?':''))) return;\n"
" fetch('api/v1/exp/set?field='+field+'&value='+v+'&confirm=1&bounce='+b,{method:'POST',cache:'no-store'})\n"
"  .then(function(r){return r.text();}).then(function(t){$('result').textContent=t;refresh();})\n"
"  .catch(function(e){$('result').textContent='request error: '+e;});\n"
"}\n"
"function rollback(){\n"
" if(!confirm('把上一次 prefman 写入恢复到原值?')) return;\n"
" var b=$('bounce').checked?1:0;\n"
" fetch('api/v1/exp/rollback?confirm=1&bounce='+b,{method:'POST',cache:'no-store'})\n"
"  .then(function(r){return r.text();}).then(function(t){$('result').textContent=t;refresh();})\n"
"  .catch(function(e){$('result').textContent='request error: '+e;});\n"
"}\n"
"refresh();setInterval(refresh,5000);\n"
"</script></body></html>\n";

static const char *reason_of(int code)
{
    switch (code) {
    case 200: return "OK";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 429: return "Too Many Requests";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    default:  return "Error";
    }
}

static int send_all(int fd, const char *buf, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static void http_reply(int fd, int code, const char *ctype, const char *body, size_t blen)
{
    char hdr[512];
    int n = snprintf(hdr, sizeof hdr,
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %zu\r\n"
                     "Cache-Control: no-store\r\n"
                     "Access-Control-Allow-Origin: *\r\n"
                     "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
                     "Access-Control-Allow-Headers: Content-Type\r\n"
                     "Connection: close\r\n\r\n",
                     code, reason_of(code), ctype, blen);
    if (n < 0 || (size_t)n >= sizeof hdr) return;
    send_all(fd, hdr, (size_t)n);
    if (body && blen) send_all(fd, body, blen);
}

static void reply_json(int fd, int code, const char *js)
{
    http_reply(fd, code, "application/json; charset=utf-8", js, strlen(js));
}

static int parse_query(const char *qs, const char *key, char *out, size_t outsz)
{
    size_t kl = strlen(key);
    const char *p = qs;
    if (!outsz) return 0;
    out[0] = '\0';
    while (p && *p) {
        const char *amp = strchr(p, '&');
        size_t len = amp ? (size_t)(amp - p) : strlen(p);
        if (len > kl && strncmp(p, key, kl) == 0 && p[kl] == '=') {
            size_t vlen = len - kl - 1;
            if (vlen >= outsz) vlen = outsz - 1;
            memcpy(out, p + kl + 1, vlen);
            out[vlen] = '\0';
            return 1;
        }
        p = amp ? amp + 1 : NULL;
    }
    return 0;
}

static void handle_client(int fd, const struct server_opts *o)
{
    char req[4096];
    char method[16];
    char target[1024];
    char path[512];
    char qs[512];
    char fbuf[32], vbuf[32], cbuf[16], bbuf[16];
    const char *q;
    size_t plen;
    ssize_t n;

    n = recv(fd, req, sizeof req - 1, 0);
    if (n <= 0) return;
    req[n] = '\0';
    if (sscanf(req, "%15s %1023s", method, target) != 2) return;

    if (strcmp(method, "OPTIONS") == 0) {
        http_reply(fd, 204, "text/plain", "", 0);
        return;
    }
    q = strchr(target, '?');
    plen = q ? (size_t)(q - target) : strlen(target);
    if (plen >= sizeof path) plen = sizeof path - 1;
    memcpy(path, target, plen);
    path[plen] = '\0';
    qs[0] = '\0';
    if (q) snprintf(qs, sizeof qs, "%s", q + 1);

    if (strcmp(path, "/") == 0 || strcmp(path, "/exp") == 0 ||
        strcmp(path, "/index.html") == 0) {
        if (strcmp(method, "GET") != 0) {
            reply_json(fd, 405, "{\"ok\":false,\"error\":\"method_not_allowed\"}");
            return;
        }
        http_reply(fd, 200, "text/html; charset=utf-8", HTML_PAGE, sizeof HTML_PAGE - 1);
        return;
    }
    if (strcmp(path, "/api/v1/exp/status") == 0) {
        char js[4096];
        if (strcmp(method, "GET") != 0) {
            reply_json(fd, 405, "{\"ok\":false,\"error\":\"method_not_allowed\"}");
            return;
        }
        build_status_json(js, sizeof js, o->allow_write, o->allow_bounce);
        reply_json(fd, 200, js);
        return;
    }
    if (strcmp(path, "/api/v1/exp/health") == 0) {
        reply_json(fd, 200, "{\"ok\":true,\"service\":\"nx-expctl\",\"version\":\"" EXPCTL_VERSION "\"}");
        return;
    }
    if (strcmp(path, "/api/v1/exp/set") == 0) {
        char js[2048];
        int value = 0, bounce = 0, code;
        if (strcmp(method, "POST") != 0) {
            reply_json(fd, 405, "{\"ok\":false,\"error\":\"method_not_allowed\"}");
            return;
        }
        if (!o->allow_write) {
            reply_json(fd, 403, "{\"ok\":false,\"error\":\"read_only\",\"message\":\"server started without --allow-write\"}");
            return;
        }
        if (!parse_query(qs, "field", fbuf, sizeof fbuf) ||
            !parse_query(qs, "value", vbuf, sizeof vbuf)) {
            err_json(js, sizeof js, "missing_arguments", "field and value are required");
            reply_json(fd, 400, js);
            return;
        }
        if (!parse_query(qs, "confirm", cbuf, sizeof cbuf) || strcmp(cbuf, "1") != 0) {
            err_json(js, sizeof js, "confirm_required", "confirm=1 is required");
            reply_json(fd, 403, js);
            return;
        }
        if (!parse_int_strict(vbuf, &value)) {
            err_json(js, sizeof js, "invalid_value", "value must be a decimal integer");
            reply_json(fd, 400, js);
            return;
        }
        if (parse_query(qs, "bounce", bbuf, sizeof bbuf) && strcmp(bbuf, "1") == 0) {
            if (!o->allow_bounce) {
                err_json(js, sizeof js, "bounce_not_enabled", "server started without --allow-bounce");
                reply_json(fd, 403, js);
                return;
            }
            bounce = 1;
        }
        code = perform_set(fbuf, value, bounce, js, sizeof js);
        log_msg("http set field=%s value=%d bounce=%d -> %d", fbuf, value, bounce, code);
        reply_json(fd, code, js);
        return;
    }
    if (strcmp(path, "/api/v1/exp/rollback") == 0) {
        char js[2048];
        int bounce = 0, code;
        if (strcmp(method, "POST") != 0) {
            reply_json(fd, 405, "{\"ok\":false,\"error\":\"method_not_allowed\"}");
            return;
        }
        if (!o->allow_write) {
            reply_json(fd, 403, "{\"ok\":false,\"error\":\"read_only\",\"message\":\"server started without --allow-write\"}");
            return;
        }
        if (!parse_query(qs, "confirm", cbuf, sizeof cbuf) || strcmp(cbuf, "1") != 0) {
            reply_json(fd, 403, "{\"ok\":false,\"error\":\"confirm_required\",\"message\":\"confirm=1 is required\"}");
            return;
        }
        if (parse_query(qs, "bounce", bbuf, sizeof bbuf) && strcmp(bbuf, "1") == 0) {
            if (!o->allow_bounce) {
                err_json(js, sizeof js, "bounce_not_enabled", "server started without --allow-bounce");
                reply_json(fd, 403, js);
                return;
            }
            bounce = 1;
        }
        code = perform_rollback(bounce, js, sizeof js);
        log_msg("http rollback bounce=%d -> %d", bounce, code);
        reply_json(fd, code, js);
        return;
    }
    reply_json(fd, 404, "{\"ok\":false,\"error\":\"not_found\"}");
}

static int serve(struct server_opts *o)
{
    int sfd, one = 1;
    struct sockaddr_in addr;

    sfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sfd < 0) {
        log_msg("socket failed: %s", strerror(errno));
        return 1;
    }
    setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)o->port);
    addr.sin_addr.s_addr = inet_addr(o->bind_addr);
    if (addr.sin_addr.s_addr == INADDR_NONE && strcmp(o->bind_addr, "255.255.255.255") != 0) {
        log_msg("invalid bind address: %s", o->bind_addr);
        close(sfd);
        return 1;
    }
    if (bind(sfd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        log_msg("bind %s:%d failed: %s", o->bind_addr, o->port, strerror(errno));
        close(sfd);
        return 1;
    }
    if (listen(sfd, 8) != 0) {
        log_msg("listen failed: %s", strerror(errno));
        close(sfd);
        return 1;
    }
    log_msg("nx-expctl %s listening on %s:%d allow_write=%d allow_bounce=%d",
            EXPCTL_VERSION, o->bind_addr, o->port, o->allow_write, o->allow_bounce);
    while (!g_stop) {
        struct pollfd p;
        int pr, cfd;
        struct timeval tv;
        p.fd = sfd;
        p.events = POLLIN;
        p.revents = 0;
        pr = poll(&p, 1, 500);
        if (pr <= 0) continue;
        if (!(p.revents & POLLIN)) continue;
        cfd = accept(sfd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            log_msg("accept failed: %s", strerror(errno));
            continue;
        }
        tv.tv_sec = 2;
        tv.tv_usec = 0;
        setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        handle_client(cfd, o);
        close(cfd);
    }
    log_msg("nx-expctl stopping");
    close(sfd);
    return 0;
}

/* ---- CLI ---- */

static void usage(void)
{
    fprintf(stderr,
        "nx-expctl %s - NX300 M-mode prefman helper (offline draft)\n"
        "usage:\n"
        "  nx-expctl status\n"
        "  nx-expctl get <aperture|shutter|iso|ev>\n"
        "  nx-expctl set <aperture|shutter|iso> <raw> [--apply] [--bounce]\n"
        "  nx-expctl rollback [--bounce]\n"
        "  nx-expctl serve [--port N] [--bind ADDR] [--allow-write] [--allow-bounce] [--log PATH]\n"
        "\n"
        "set without --apply is a dry run. --bounce requires --apply.\n"
        "serve defaults: 127.0.0.1:8085, read-only; --allow-bounce requires --allow-write.\n"
        "This tool never calls `prefman save` and never writes camera memory.\n",
        EXPCTL_VERSION);
}

int main(int argc, char **argv)
{
    const char *cmd;
    int i;

    signal(SIGPIPE, SIG_IGN);
    if (argc < 2) {
        usage();
        return 64;
    }
    cmd = argv[1];
    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "-h") == 0 || strcmp(cmd, "--help") == 0) {
        usage();
        return 0;
    }
    if (strcmp(cmd, "status") == 0) {
        char js[4096];
        build_status_json(js, sizeof js, 0, 0);
        puts(js);
        return 0;
    }
    if (strcmp(cmd, "get") == 0) {
        const struct field_def *f;
        char err[256];
        int v = 0;
        if (argc != 3) {
            usage();
            return 64;
        }
        f = field_by_name(argv[2]);
        if (!f) {
            fprintf(stderr, "unknown field: %s\n", argv[2]);
            return 64;
        }
        if (prefman_get(f->offset, &v, err, sizeof err) != 0) {
            fprintf(stderr, "%s\n", err);
            return 1;
        }
        printf("%d\n", v);
        return 0;
    }
    if (strcmp(cmd, "set") == 0) {
        const struct field_def *f;
        int apply = 0, bounce = 0, value = 0;
        char js[2048];
        int code;
        if (argc < 4 || argc > 6) {
            usage();
            return 64;
        }
        if (!parse_int_strict(argv[3], &value)) {
            fprintf(stderr, "invalid value: %s\n", argv[3]);
            return 64;
        }
        for (i = 4; i < argc; i++) {
            if (strcmp(argv[i], "--apply") == 0) apply = 1;
            else if (strcmp(argv[i], "--bounce") == 0) bounce = 1;
            else {
                usage();
                return 64;
            }
        }
        if (bounce && !apply) {
            fprintf(stderr, "--bounce requires --apply\n");
            return 64;
        }
        f = field_by_name(argv[2]);
        if (!f) {
            fprintf(stderr, "unknown field: %s\n", argv[2]);
            return 64;
        }
        if (!apply) {
            struct sbuf b;
            const char *why = NULL;
            if (!f->writable) why = "field_read_only";
            else if (!value_is_valid(f, value)) why = "value_not_allowed";
            sb_init(&b, js, sizeof js);
            sb_puts(&b, "{\"dry_run\":true,\"ok\":");
            sb_puts(&b, why ? "false" : "true");
            sb_printf(&b, ",\"field\":\"%s\",\"value\":%d,\"will_write\":%s,\"bounce\":%s",
                      f->name, value, f->writable ? "true" : "false", bounce ? "true" : "false");
            if (f->writable) sb_printf(&b, ",\"offset\":\"0x%lx\"", f->offset);
            if (why) {
                sb_puts(&b, ",\"error\":");
                sb_json_str(&b, why);
            }
            sb_putc(&b, '}');
            puts(js);
            return why ? 1 : 0;
        }
        code = perform_set(argv[2], value, bounce, js, sizeof js);
        puts(js);
        return code == 200 ? 0 : 1;
    }
    if (strcmp(cmd, "rollback") == 0) {
        int bounce = 0;
        char js[2048];
        int code;
        for (i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--bounce") == 0) bounce = 1;
            else {
                usage();
                return 64;
            }
        }
        code = perform_rollback(bounce, js, sizeof js);
        puts(js);
        return code == 200 ? 0 : 1;
    }
    if (strcmp(cmd, "serve") == 0) {
        struct server_opts o;
        memset(&o, 0, sizeof o);
        o.port = 8085;
        snprintf(o.bind_addr, sizeof o.bind_addr, "127.0.0.1");
        o.allow_write = 0;
        o.allow_bounce = 0;
        o.log_path = NULL;
        for (i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
                o.port = atoi(argv[++i]);
            } else if (strcmp(argv[i], "--bind") == 0 && i + 1 < argc) {
                snprintf(o.bind_addr, sizeof o.bind_addr, "%s", argv[++i]);
            } else if (strcmp(argv[i], "--allow-write") == 0) {
                o.allow_write = 1;
            } else if (strcmp(argv[i], "--allow-bounce") == 0) {
                o.allow_bounce = 1;
            } else if (strcmp(argv[i], "--log") == 0 && i + 1 < argc) {
                o.log_path = argv[++i];
            } else {
                usage();
                return 64;
            }
        }
        if (o.allow_bounce && !o.allow_write) {
            fprintf(stderr, "--allow-bounce requires --allow-write\n");
            return 64;
        }
        if (o.port < 1024 || o.port > 65535) {
            fprintf(stderr, "invalid port: %d\n", o.port);
            return 64;
        }
        if (o.log_path) {
            g_log = fopen(o.log_path, "a");
            if (!g_log) {
                perror("open log");
                return 1;
            }
        }
        signal(SIGTERM, on_signal);
        signal(SIGINT, on_signal);
        {
            int rc = serve(&o);
            if (g_log) fclose(g_log);
            return rc;
        }
    }
    usage();
    return 64;
}
