/*
 * prefman_ctl.c —— NX300 1.45 M 档远程调参：prefman 主路线（草稿，未编译/未上机）
 *
 * 只使用相机原厂：
 *   /usr/bin/prefman get 1 <offset> l
 *   /usr/bin/prefman set 1 <offset> l <value>
 *   /usr/bin/st key mode smart|m
 * 绝不允许调用 prefman save/save_file/reset/load/load_file/deinit 或 prefman.sh --stop。
 *
 * 注意：daemon main.c 设置了 SIGCHLD=SIG_IGN，pclose()/system() 的退出状态不可靠；
 * 本模块所有成功判断都基于随后的回读（prefman get 与 params_read）。
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "params.h"
#include "nx_model.h"
#include "util.h"
#include "prefman_ctl.h"

#define PF_OFF_FNO        0x08
#define PF_OFF_SHUTTER    0x10
#define PF_OFF_EVC        0x18
#define PF_OFF_ISO        0x64
#define PF_OFF_ISO_THIRD  0x6c

#define PF_DIAL_MODE_PATH "/sys/devices/platform/d4keys-polled/mode"
#define PF_EXPECTED_DIAL_M 9

#define PF_MIN_INTERVAL_MS      2500
#define PF_CAPTURE_COOLDOWN_MS  5000
#define PF_BOUNCE_WAIT_MS       1000
#define PF_SETTLE_MS            1800
#define PF_AUTO_CHECK_MS        400

#define PF_PREFMAN_BIN "/usr/bin/prefman"
#define PF_ST_BIN      "/usr/bin/st"

#define PF_COUNT(a) ((int) (sizeof(a) / sizeof((a)[0])))

/* ---- 档位表（来自 Multi-NX-Camera-Control NX300.pde 的 NX300 值表） ---- */

static const int s_av_values[] = {
    41, 48, 53, 58, 64, 69, 75, 80, 85, 91,
    96, 101, 107, 112, 117, 123, 128, 133, 139, 144
};
static const char *const s_av_names[] = {
    "F2.4", "F2.8", "F3.2", "F3.5", "F4.0", "F4.5", "F5.0", "F5.6", "F6.3", "F7.1",
    "F8.0", "F9.0", "F10", "F11", "F13", "F14", "F16", "F18", "F20", "F22"
};

/* 索引 0 与 1 均为 -80（Bulb / 30s 歧义）：写入时拒绝 -80。
 * 名称里的 "s" 代替双引号，便于直接放进 JSON；前端可显示为 30"。 */
static const int s_tv_values[] = {
    -80, -80, -75, -69, -64, -59, -53, -48, -43, -37,
    -32, -27, -21, -16, -11, -5, 0, 5, 11, 16,
    21, 27, 32, 37, 43, 48, 53, 59, 64, 69,
    75, 80, 85, 91, 96, 101, 107, 112, 117, 123,
    128, 133, 139, 144, 149, 155, 160, 165, 171, 176,
    181, 187, 192, 197, 202
};
static const char *const s_tv_names[] = {
    "Bulb", "30s", "25s", "20s", "15s", "13s", "10s", "8s", "6s", "5s",
    "4s", "3s", "2.5s", "2s", "1.6s", "1.3s", "1s", "0.8s", "0.6s", "0.5s",
    "0.4s", "0.3s", "1/4", "1/5", "1/6", "1/8", "1/10", "1/13", "1/15", "1/20",
    "1/25", "1/30", "1/40", "1/50", "1/60", "1/80", "1/100", "1/125", "1/160", "1/200",
    "1/250", "1/320", "1/400", "1/500", "1/640", "1/800", "1/1000", "1/1250", "1/1600", "1/2000",
    "1/2500", "1/3200", "1/4000", "1/5000", "1/6000"
};

static const char *const s_iso_names[] = {
    "AUTO", "100", "200", "400", "800", "1600", "3200", "6400", "12800", "25600"
};
static const char *const s_iso_third_names[] = {
    "AUTO", "100", "125", "160", "200", "250", "320", "400", "500", "640",
    "800", "1000", "1250", "1600", "2000", "2500", "3200", "4000", "5000", "6400",
    "8000", "10000", "12800", "16000", "20000", "25600"
};

static int s_busy = 0;
static long long s_last_capture_ms = 0;
static long long s_last_done_ms = 0;

/* ---- 基础工具 ---- */

static int pf_table_index(const int *vals, int n, int v)
{
    int i;
    for (i = 0; i < n; i++) {
        if (vals[i] == v) return i;
    }
    return -1;
}

const char *prefman_iso_name(int iso)
{
    int i;
    for (i = 1; i < PF_COUNT(s_iso_names); i++) {
        if (atoi(s_iso_names[i]) == iso) return s_iso_names[i];
    }
    return NULL;
}

const char *prefman_av_name(int av16)
{
    int i = pf_table_index(s_av_values, PF_COUNT(s_av_values), av16);
    return (i >= 0) ? s_av_names[i] : NULL;
}

const char *prefman_tv_name(int tv16)
{
    int i;
    /* 跳过索引 0（Bulb/-80），显示 -80 时用 30s */
    for (i = 1; i < PF_COUNT(s_tv_names); i++) {
        if (s_tv_values[i] == tv16) return s_tv_names[i];
    }
    return NULL;
}

int prefman_iso_to_index(int iso)
{
    int i;
    for (i = 1; i < PF_COUNT(s_iso_names); i++) {
        if (atoi(s_iso_names[i]) == iso) return i;
    }
    return -1;
}

int prefman_iso_to_third(int iso)
{
    int i;
    for (i = 1; i < PF_COUNT(s_iso_third_names); i++) {
        if (atoi(s_iso_third_names[i]) == iso) return i;
    }
    return -1;
}

static int pf_read_small(const char *path, char *buf, size_t cap)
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

static int pf_dial_mode(int *mode_out)
{
    char buf[32];
    char *end = NULL;
    long v;

    if (pf_read_small(PF_DIAL_MODE_PATH, buf, sizeof(buf)) < 0) return -1;
    errno = 0;
    v = strtol(buf, &end, 10);
    if (end == buf || errno != 0) return -1;
    *mode_out = (int) v;
    return 0;
}

/* 运行一条固定命令并收集 stdout（最多 cap-1 字节）。不信任 pclose 退出码。 */
static int pf_run_capture(const char *cmd, char *out, size_t cap)
{
    FILE *f;
    size_t used = 0;
    char drain[128];

    if (out == NULL || cap == 0) return -1;
    out[0] = '\0';
    f = popen(cmd, "r");
    if (f == NULL) return -1;
    while (used + 1 < cap && fgets(out + used, (int) (cap - used), f) != NULL) {
        used = strlen(out);
    }
    /* 清空剩余输出，避免子进程写管道阻塞 */
    while (fgets(drain, sizeof(drain), f) != NULL) { }
    pclose(f);
    return (int) used;
}

static void pf_run_simple(const char *cmd)
{
    char buf[128];
    FILE *f = popen(cmd, "r");
    if (f == NULL) return;
    while (fgets(buf, sizeof(buf), f) != NULL) { }
    pclose(f);
}

/* 解析 prefman get 输出：优先 value = <dec>，回退 (0x<hex>)。 */
static int pf_parse_value(const char *buf, int *out)
{
    const char *p = buf;

    while ((p = strstr(p, "value")) != NULL) {
        const char *eq = strchr(p, '=');
        if (eq != NULL && (eq - p) <= 8) {
            const char *q = eq + 1;
            char *end = NULL;
            long v;

            while (*q == ' ' || *q == '\t') q++;
            errno = 0;
            v = strtol(q, &end, 10);
            if (end != q && errno == 0 && v >= -1000000L && v <= 1000000L) {
                *out = (int) v;
                return 0;
            }
        }
        p += 5;
    }
    p = buf;
    while ((p = strstr(p, "(0x")) != NULL) {
        char *end = NULL;
        unsigned long v;
        errno = 0;
        v = strtoul(p + 1, &end, 0);
        if (end != p + 1 && errno == 0 && v <= 0x7fffffffUL) {
            *out = (int) v;
            return 0;
        }
        p += 3;
    }
    return -1;
}

static int pf_get_long(int offset, int *out)
{
    char cmd[96];
    char buf[1024];

    snprintf(cmd, sizeof(cmd), PF_PREFMAN_BIN " get 1 0x%02x l", offset);
    if (pf_run_capture(cmd, buf, sizeof(buf)) <= 0) return -1;
    return pf_parse_value(buf, out);
}

/* 只执行 set；是否成功由紧接着的 pf_get_long 判定。 */
static int pf_set_long(int offset, int value)
{
    char cmd[128];
    char buf[512];

    snprintf(cmd, sizeof(cmd), PF_PREFMAN_BIN " set 1 0x%02x l %d", offset, value);
    if (pf_run_capture(cmd, buf, sizeof(buf)) < 0) return -1;
    return 0;
}

static int pf_set_verified(int offset, int value)
{
    int rb = 0;

    if (pf_set_long(offset, value) != 0) return -1;
    if (pf_get_long(offset, &rb) != 0) return -1;
    return (rb == value) ? 0 : -1;
}

int prefman_ctl_read_state(struct prefman_state *st)
{
    if (st == NULL) return -1;
    memset(st, 0, sizeof(*st));
    st->have_fno = (pf_get_long(PF_OFF_FNO, &st->fno) == 0);
    st->have_shutter = (pf_get_long(PF_OFF_SHUTTER, &st->shutter) == 0);
    st->have_evc = (pf_get_long(PF_OFF_EVC, &st->evc) == 0);
    st->have_iso = (pf_get_long(PF_OFF_ISO, &st->iso) == 0);
    st->have_iso_third = (pf_get_long(PF_OFF_ISO_THIRD, &st->iso_third) == 0);
    return (st->have_fno && st->have_shutter && st->have_evc &&
            st->have_iso && st->have_iso_third) ? 0 : -1;
}

/* prefman 与生效值（params_read）是否一致。 */
static int pf_consistent(const struct prefman_state *ps, const struct cam_params *cp)
{
    int ok = 1;

    if (!ps->have_fno || cp->av16 == 0 || cp->av16 != (unsigned int) ps->fno) ok = 0;
    /* tv16 == 0 是合法的 1" 快门；params.c 自洽检查失败时会同时清 tv16 和 av16，
     * av16 的检查已经能兜住。 */
    if (!ps->have_shutter || cp->tv16 != (unsigned int) ps->shutter) ok = 0;
    if (cp->iso < 50) {
        ok = 0;
    } else {
        int wi = prefman_iso_to_index(cp->iso);
        int ti = prefman_iso_to_third(cp->iso);
        if (ti < 0) {
            ok = 0;
        } else {
            if (!ps->have_iso_third || ps->iso_third != ti) ok = 0;
            if (wi >= 1) {
                if (!ps->have_iso || ps->iso != wi) ok = 0;
            }
        }
    }
    return ok;
}

int prefman_ctl_status_json(char *buf, size_t cap)
{
    struct prefman_state ps;
    struct cam_params cp;
    int have_cp;
    int mode = -1;
    int used = 0;
    int n;
    const char *avn;
    const char *tvn;
    const char *ison;
    const char *ithn;

    if (buf == NULL || cap < 512) return -1;
    (void) pf_dial_mode(&mode);
    memset(&ps, 0, sizeof(ps));
    (void) prefman_ctl_read_state(&ps);
    memset(&cp, 0, sizeof(cp));
    have_cp = (params_read(&cp) == 0);

    n = snprintf(buf + used, cap - (size_t) used, "{\"mode\":%d,\"pref\":{", mode);
    if (n < 0 || (size_t) n >= cap - (size_t) used) return -1;
    used += n;

    n = snprintf(buf + used, cap - (size_t) used, "\"fno\":");
    if (n < 0 || (size_t) n >= cap - (size_t) used) return -1;
    used += n;
    if (ps.have_fno) n = snprintf(buf + used, cap - (size_t) used, "%d", ps.fno);
    else n = snprintf(buf + used, cap - (size_t) used, "null");
    if (n < 0 || (size_t) n >= cap - (size_t) used) return -1;
    used += n;

    n = snprintf(buf + used, cap - (size_t) used, ",\"shutter\":");
    if (n < 0 || (size_t) n >= cap - (size_t) used) return -1;
    used += n;
    if (ps.have_shutter) n = snprintf(buf + used, cap - (size_t) used, "%d", ps.shutter);
    else n = snprintf(buf + used, cap - (size_t) used, "null");
    if (n < 0 || (size_t) n >= cap - (size_t) used) return -1;
    used += n;

    n = snprintf(buf + used, cap - (size_t) used, ",\"evc\":");
    if (n < 0 || (size_t) n >= cap - (size_t) used) return -1;
    used += n;
    if (ps.have_evc) n = snprintf(buf + used, cap - (size_t) used, "%d", ps.evc);
    else n = snprintf(buf + used, cap - (size_t) used, "null");
    if (n < 0 || (size_t) n >= cap - (size_t) used) return -1;
    used += n;

    n = snprintf(buf + used, cap - (size_t) used, ",\"iso\":");
    if (n < 0 || (size_t) n >= cap - (size_t) used) return -1;
    used += n;
    if (ps.have_iso) n = snprintf(buf + used, cap - (size_t) used, "%d", ps.iso);
    else n = snprintf(buf + used, cap - (size_t) used, "null");
    if (n < 0 || (size_t) n >= cap - (size_t) used) return -1;
    used += n;

    n = snprintf(buf + used, cap - (size_t) used, ",\"iso_third\":");
    if (n < 0 || (size_t) n >= cap - (size_t) used) return -1;
    used += n;
    if (ps.have_iso_third) n = snprintf(buf + used, cap - (size_t) used, "%d", ps.iso_third);
    else n = snprintf(buf + used, cap - (size_t) used, "null");
    if (n < 0 || (size_t) n >= cap - (size_t) used) return -1;
    used += n;

    avn = ps.have_fno ? prefman_av_name(ps.fno) : NULL;
    tvn = ps.have_shutter ? prefman_tv_name(ps.shutter) : NULL;
    ison = (ps.have_iso && ps.iso >= 0 && ps.iso < PF_COUNT(s_iso_names))
           ? s_iso_names[ps.iso] : NULL;
    ithn = (ps.have_iso_third && ps.iso_third >= 0 &&
            ps.iso_third < PF_COUNT(s_iso_third_names))
           ? s_iso_third_names[ps.iso_third] : NULL;
    n = snprintf(buf + used, cap - (size_t) used,
                 ",\"av_name\":\"%s\",\"tv_name\":\"%s\",\"iso_name\":\"%s\","
                 "\"iso_third_name\":\"%s\"}",
                 avn ? avn : "", tvn ? tvn : "", ison ? ison : "", ithn ? ithn : "");
    if (n < 0 || (size_t) n >= cap - (size_t) used) return -1;
    used += n;

    if (!have_cp) {
        n = snprintf(buf + used, cap - (size_t) used,
                     ",\"active\":null,\"consistent\":false}");
        if (n < 0 || (size_t) n >= cap - (size_t) used) return -1;
        used += n;
        return 0;
    }

    n = snprintf(buf + used, cap - (size_t) used,
                 ",\"active\":{\"iso\":%d,\"iso_max\":%d,\"shutter_num\":%u,"
                 "\"shutter_den\":%u,\"aperture10\":%u,\"tv16\":%u,\"av16\":%u},"
                 "\"consistent\":%s}",
                 cp.iso, cp.iso_max, cp.shutter_num, cp.shutter_den,
                 cp.aperture10, cp.tv16, cp.av16,
                 pf_consistent(&ps, &cp) ? "true" : "false");
    if (n < 0 || (size_t) n >= cap - (size_t) used) return -1;
    used += n;
    return 0;
}

/* ---- 写护栏 ---- */

void prefman_ctl_note_input(const char *command)
{
    if (command == NULL) return;
    if (strstr(command, "S1") != NULL ||
        strstr(command, "S2") != NULL ||
        strstr(command, "Super_L") != NULL ||
        strstr(command, "Super_R") != NULL ||
        strstr(command, "XF86WebCam") != NULL ||
        strstr(command, "rec") != NULL) {
        s_last_capture_ms = get_current_time();
    }
}

struct pf_field_spec {
    const char *name;
    int offset;
    int is_iso;
};

static const struct pf_field_spec s_fields[] = {
    { "iso",  PF_OFF_ISO,     1 },
    { "av16", PF_OFF_FNO,     0 },
    { "tv16", PF_OFF_SHUTTER, 0 },
};

static const struct pf_field_spec *pf_lookup_field(const char *name)
{
    int i;
    if (name == NULL) return NULL;
    for (i = 0; i < PF_COUNT(s_fields); i++) {
        if (strcmp(s_fields[i].name, name) == 0) return &s_fields[i];
    }
    return NULL;
}

static int pf_fail(struct prefman_result *out, int status, const char *error)
{
    out->ok = 0;
    out->status = status;
    out->error = error;
    return -1;
}

static int pf_active_matches(const struct cam_params *cp,
                             const struct pf_field_spec *spec, int api_value)
{
    if (spec->is_iso) return cp->iso == api_value;
    if (spec->offset == PF_OFF_FNO) return cp->av16 == (unsigned int) api_value;
    if (spec->offset == PF_OFF_SHUTTER) return cp->tv16 == (unsigned int) api_value;
    return 0;
}

static int pf_active_value(const struct cam_params *cp,
                           const struct pf_field_spec *spec)
{
    if (spec->is_iso) return cp->iso;
    if (spec->offset == PF_OFF_FNO) return (int) cp->av16;
    if (spec->offset == PF_OFF_SHUTTER) return (int) cp->tv16;
    return -1;
}

static int pf_pref_value(const struct prefman_state *ps,
                         const struct pf_field_spec *spec)
{
    if (spec->is_iso) return ps->have_iso ? ps->iso : -1;
    if (spec->offset == PF_OFF_FNO) return ps->have_fno ? ps->fno : -1;
    if (spec->offset == PF_OFF_SHUTTER) return ps->have_shutter ? ps->shutter : -1;
    return -1;
}

static void pf_bounce(void)
{
    pf_run_simple(PF_ST_BIN " key mode smart");
    usleep(PF_BOUNCE_WAIT_MS * 1000);
    pf_run_simple(PF_ST_BIN " key mode m");
    usleep(PF_SETTLE_MS * 1000);
}

int prefman_ctl_set(const char *field, int value, int confirm,
                    const char *reload_mode, struct prefman_result *out)
{
    const struct pf_field_spec *spec;
    struct prefman_state ps0, ps_after;
    struct cam_params cp0, cp1;
    long long now = get_current_time();
    int mode = -1;
    int mode_after = -1;
    int raw_target = 0;
    int raw_before = 0;
    int before_api = 0;
    int bounced = 0;
    int applied = 0;
    int pref_after = -1;
    int verified = 0;
    int rollback_pref_ok = 0;
    int active_restored = 0;
    int post_consistent = 0;
    int post_inconsistent = 0;
    int pid0 = -1;

    if (out == NULL) return -1;
    memset(out, 0, sizeof(*out));
    out->field = field;
    out->requested = value;
    out->before = 0;
    out->after = 0;

    if (!confirm) return pf_fail(out, 403, "confirmation required: pass confirm=1");
    if (get_nx_model() != NX_MODEL_NX300) {
        return pf_fail(out, 403, "only NX300 is supported by this draft");
    }
    if (get_nx_model_version() == NULL ||
        strstr(get_nx_model_version(), "1.45") == NULL) {
        return pf_fail(out, 403, "only NX300 firmware 1.45 is supported");
    }
    if (reload_mode == NULL || reload_mode[0] == '\0') reload_mode = "auto";
    if (strcmp(reload_mode, "auto") != 0 &&
        strcmp(reload_mode, "bounce") != 0 &&
        strcmp(reload_mode, "none") != 0) {
        return pf_fail(out, 400, "reload must be auto, bounce or none");
    }

    spec = pf_lookup_field(field);
    if (spec == NULL) {
        return pf_fail(out, 400, "unknown field: use iso, av16 or tv16");
    }

    if (spec->is_iso) {
        raw_target = prefman_iso_to_index(value);
        if (raw_target < 1) {
            return pf_fail(out, 400,
                           "iso must be a whole-stop value: 100,200,400,800,1600,3200,6400,12800,25600");
        }
    } else if (spec->offset == PF_OFF_FNO) {
        if (pf_table_index(s_av_values, PF_COUNT(s_av_values), value) < 0) {
            return pf_fail(out, 400, "av16 not in NX300 aperture table");
        }
        raw_target = value;
    } else {
        if (value == -80 || value < -75 || value > 202 ||
            pf_table_index(s_tv_values, PF_COUNT(s_tv_values), value) < 0) {
            return pf_fail(out, 400,
                           "tv16 not in allowed shutter table (-80/Bulb excluded)");
        }
        raw_target = value;
    }
    out->raw_requested = raw_target;

    if (s_busy) return pf_fail(out, 409, "busy: another parameter operation is in progress");
    if (s_last_done_ms > 0 && now - s_last_done_ms < PF_MIN_INTERVAL_MS) {
        return pf_fail(out, 409, "rate limited: wait at least 2500ms between operations");
    }
    if (s_last_capture_ms > 0 && now - s_last_capture_ms < PF_CAPTURE_COOLDOWN_MS) {
        return pf_fail(out, 409, "recent shutter/record input; wait 5s before writing");
    }
    if (pf_dial_mode(&mode) != 0 || mode != PF_EXPECTED_DIAL_M) {
        return pf_fail(out, 403, "camera dial is not in M mode (sysfs mode != 9)");
    }

    s_busy = 1;

    if (prefman_ctl_read_state(&ps0) != 0 ||
        !ps0.have_fno || !ps0.have_shutter || !ps0.have_iso || !ps0.have_iso_third) {
        s_busy = 0;
        return pf_fail(out, 503, "prefman get failed; run read-only probe first");
    }
    if (params_read(&cp0) != 0) {
        s_busy = 0;
        return pf_fail(out, 503, "cannot read active camera params");
    }
    out->mode = mode;
    pid0 = cp0.pid;

    if (!pf_consistent(&ps0, &cp0)) {
        s_busy = 0;
        return pf_fail(out, 409,
                       "prefman state and active params disagree; run read-only check first");
    }
    if (spec->is_iso && cp0.iso_max >= 50 && cp0.iso_max <= 51200 &&
        value > cp0.iso_max) {
        s_busy = 0;
        return pf_fail(out, 409, "target ISO is above active iso_max");
    }

    if (spec->is_iso) {
        if (prefman_iso_to_index(cp0.iso) < 1) {
            s_busy = 0;
            return pf_fail(out, 409,
                           "current ISO is not a whole-stop value; not supported in this draft");
        }
        before_api = cp0.iso;
        raw_before = ps0.iso;
    } else if (spec->offset == PF_OFF_FNO) {
        before_api = ps0.fno;
        raw_before = ps0.fno;
    } else {
        before_api = ps0.shutter;
        raw_before = ps0.shutter;
    }
    if (spec->offset == PF_OFF_FNO &&
        pf_table_index(s_av_values, PF_COUNT(s_av_values), before_api) < 0) {
        s_busy = 0;
        return pf_fail(out, 409, "current av16 is not in NX300 aperture table");
    }
    if (spec->offset == PF_OFF_SHUTTER &&
        pf_table_index(s_tv_values, PF_COUNT(s_tv_values), before_api) < 0) {
        s_busy = 0;
        return pf_fail(out, 409, "current tv16 is not in NX300 shutter table");
    }
    out->before = before_api;
    out->raw_before = raw_before;

    if (before_api == value) {
        out->after = before_api;
        out->pref_after = raw_before;
        out->verified = 1;
        out->ok = 1;
        out->status = 200;
        out->error = NULL;
        s_busy = 0;
        return 0;
    }

    /* 写前最后一次复查物理转盘 */
    if (pf_dial_mode(&mode) != 0 || mode != PF_EXPECTED_DIAL_M) {
        s_busy = 0;
        return pf_fail(out, 403, "mode changed before write");
    }

    /* ---- 单字段写 prefman ---- */
    if (pf_set_verified(spec->offset, raw_target) != 0) {
        out->rollback_needed = 1;
        if (pf_set_verified(spec->offset, raw_before) == 0) out->rolled_back = 1;
        out->mode = mode;
        out->pref_after = raw_before;
        out->after = before_api;
        s_last_done_ms = get_current_time();
        s_busy = 0;
        return pf_fail(out, 502, out->rolled_back
                       ? "prefman readback mismatch; restored original pref value"
                       : "prefman write/readback failed and rollback failed");
    }

    /* ---- 应用 / 重载 ---- */
    if (strcmp(reload_mode, "none") == 0) {
        usleep(PF_AUTO_CHECK_MS * 1000);
        if (params_read(&cp1) == 0 && pf_active_matches(&cp1, spec, value)) applied = 1;
    } else if (strcmp(reload_mode, "bounce") == 0) {
        if (pf_dial_mode(&mode) == 0 && mode == PF_EXPECTED_DIAL_M) {
            pf_bounce();
            bounced = 1;
        }
        if (params_read(&cp1) == 0 && pf_active_matches(&cp1, spec, value)) applied = 1;
    } else {
        usleep(PF_AUTO_CHECK_MS * 1000);
        if (params_read(&cp1) == 0 && pf_active_matches(&cp1, spec, value)) applied = 1;
        if (!applied) {
            usleep(PF_AUTO_CHECK_MS * 1000);
            if (params_read(&cp1) == 0 && pf_active_matches(&cp1, spec, value)) applied = 1;
        }
        if (!applied) {
            if (pf_dial_mode(&mode) == 0 && mode == PF_EXPECTED_DIAL_M) {
                pf_bounce();
                bounced = 1;
            }
            if (params_read(&cp1) == 0 && pf_active_matches(&cp1, spec, value)) applied = 1;
        }
    }

    /* ---- 写后回读校验 ---- */
    (void) pf_dial_mode(&mode_after);
    memset(&ps_after, 0, sizeof(ps_after));
    (void) prefman_ctl_read_state(&ps_after);
    pref_after = pf_pref_value(&ps_after, spec);
    memset(&cp1, 0, sizeof(cp1));
    if (params_read(&cp1) != 0) {
        out->after = -1;
        verified = 0;
    } else {
        out->after = pf_active_value(&cp1, spec);
        verified = 1;
        post_consistent = pf_consistent(&ps_after, &cp1);
    }
    out->pref_after = pref_after;
    out->mode = mode_after;
    out->reloaded = bounced;
    if (!post_consistent && applied && pref_after == raw_target &&
        mode_after == PF_EXPECTED_DIAL_M && out->after == value) {
        post_inconsistent = 1;
    }

    /* 写后不仅要求目标字段回读一致，还要求 prefman 与激活值整体自洽
     * （例如写 0x64 后 0x6c/active 应同步到同一 ISO；不一致则恢复原值）。 */
    if (applied && pref_after == raw_target && mode_after == PF_EXPECTED_DIAL_M &&
        verified && post_consistent && pf_active_matches(&cp1, spec, value)) {
        if (cp1.pid != pid0) verified = 0;
        /* bounce 不应改动其它字段 */
        if (spec->offset != PF_OFF_FNO && ps0.have_fno && ps_after.have_fno &&
            ps_after.fno != ps0.fno) verified = 0;
        if (spec->offset != PF_OFF_SHUTTER && ps0.have_shutter && ps_after.have_shutter &&
            ps_after.shutter != ps0.shutter) verified = 0;
        if (spec->offset != PF_OFF_ISO && ps0.have_iso && ps_after.have_iso &&
            ps_after.iso != ps0.iso) verified = 0;
    } else {
        verified = 0;
    }

    if (verified) {
        out->verified = 1;
        out->ok = 1;
        out->status = 200;
        out->error = NULL;
        out->rollback_needed = 0;
        out->rolled_back = 0;
        s_last_done_ms = get_current_time();
        s_busy = 0;
        return 0;
    }

    /* ---- 失败：单次回滚 ---- */
    out->rollback_needed = 1;
    out->verified = 0;

    if (pref_after == raw_before || pf_set_verified(spec->offset, raw_before) == 0) {
        rollback_pref_ok = 1;
    }
    /* 若生效值未恢复且仍在 M 档，再 bounce 一次 */
    memset(&cp1, 0, sizeof(cp1));
    if (params_read(&cp1) == 0 && !pf_active_matches(&cp1, spec, before_api) &&
        mode_after == PF_EXPECTED_DIAL_M) {
        pf_bounce();
        out->reloaded = 1;
        memset(&cp1, 0, sizeof(cp1));
        (void) params_read(&cp1);
    }
    if (params_read(&cp1) == 0 && pf_active_matches(&cp1, spec, before_api)) {
        active_restored = 1;
        out->after = pf_active_value(&cp1, spec);
    } else {
        out->after = (params_read(&cp1) == 0) ? pf_active_value(&cp1, spec) : -1;
    }
    {
        int pref_rb = -1;
        if (pf_get_long(spec->offset, &pref_rb) == 0 && pref_rb == raw_before) {
            rollback_pref_ok = 1;
        } else {
            rollback_pref_ok = 0;
        }
        out->pref_after = pref_rb;
    }
    out->rolled_back = (rollback_pref_ok && active_restored) ? 1 : 0;
    s_last_done_ms = get_current_time();
    s_busy = 0;

    if (out->rolled_back) {
        if (post_inconsistent) {
            return pf_fail(out, 502,
                           "post-write prefman/active inconsistent; rolled back to original value");
        }
        return pf_fail(out, 502, "verification failed; rolled back to original value");
    }
    return pf_fail(out, 502,
                   "verification failed and rollback failed; do not power off; check prefman manually");
}
