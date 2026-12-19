/* NX300 1.45 shutter-limit live loader (draft; modeled on
 * out/qview-draft/loader/qview_live_loader.c and the lut-port loader).
 *
 * Commands:
 *   status  : read-only admission + slot/config inspection. Never attaches or
 *             stops a thread and never writes target memory.
 *   apply   : maps a freestanding shutter blob into di-camera-app-nx300 via
 *             pure ptrace + raw syscalls (mmap2/cacheflush/mprotect), then
 *             redirects the libiq-fw-slpcam.so PLT GOT slot for
 *             _ZN9CAeInfoIF16calcTvMaxCaptureEv (libiq + 0x3c08cc) to the blob
 *             entry (libiq + 0x2f8518 is the stock 20-byte getter). --select N
 *             (0..9) is the single knob; 0 = hook installed, pass-through.
 *   restore : disarms the blob config (mode=0, selection=0), writes the saved
 *             original GOT word back and removes the tmpfs state file. The
 *             blob mapping is never unmapped while the process lives; a normal
 *             reboot clears it.
 *
 * Boundaries: writes only /tmp, /var/run, the SD worker log, and target
 * process memory. Never writes /usr /etc /lib /bin, never touches autoexec.sh
 * or the firmware partition.
 */
#define _GNU_SOURCE
#define _LARGEFILE64_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <elf.h>
#include <errno.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <sys/vfs.h>
#include <signal.h>
#include <time.h>
#include <sys/time.h>
#include "shutter_blob.h"
#include "shutter_stock.h"
#include "shutter_blob_build.h"

extern int __fxstat64(int, int, struct stat64 *);
extern unsigned long long old_strtoull(const char *, char **, int) __asm__("strtoull");
extern unsigned long old_strtoul(const char *, char **, int) __asm__("strtoul");
extern long old_strtol(const char *, char **, int) __asm__("strtol");
extern int old_sscanf(const char *, const char *, ...) __asm__("sscanf");
extern int old_fscanf(FILE *, const char *, ...) __asm__("fscanf");
#define strtoull old_strtoull
#define strtoul old_strtoul
#define strtol old_strtol
#define sscanf old_sscanf
#define fscanf old_fscanf

#include "live_loader_core.h"

#define SHUTTER_LIVE_MAGIC 0x53484c31U

struct shutter_live_state {
    uint32_t magic, abi, pid;
    unsigned long long start;
    uint32_t iq_bias, libc_bias, region, length;
    uint32_t entry, config_offset, original_slot;
};

static int state_path(unsigned pid, char *path, unsigned size) {
    struct statfs fs;
    if (statfs("/var/run", &fs)) return 0;
    if ((unsigned long)fs.f_type != 0x01021994UL && (unsigned long)fs.f_type != 0x858458f6UL) return 0;
    return snprintf(path, size, "/var/run/nx300m-shutter-live-%u.state", pid) > 0;
}

static int read_blob(const char *path, unsigned char **bytes, struct shutter_blob_header *h) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat64 st;
    int ok = !__fxstat64(3, fd, &st) && S_ISREG(st.st_mode) && st.st_size >= 64 && st.st_size <= 1024 * 1024;
    if (ok) ok = read_exact(fd, h, sizeof *h, 0);
    if (ok) ok = shutter_blob_header_valid(h, (unsigned)st.st_size, SHUTTER_BLOB_BUILD);
    unsigned char *p = NULL;
    if (ok) {
        p = malloc((unsigned)st.st_size);
        ok = p && read_exact(fd, p, (unsigned)st.st_size, 0);
    }
    close(fd);
    if (!ok) { free(p); return 0; }
    *bytes = p;
    return 1;
}

static int write_state(const char *path, const struct shutter_live_state *s) {
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return 0;
    int ok = write(fd, s, sizeof *s) == sizeof *s;
    int rc = close(fd);
    return ok && !rc;
}

static int read_state(const char *path, unsigned pid, struct shutter_live_state *s) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return 0;
    struct stat64 st;
    int ok = !__fxstat64(3, fd, &st) && S_ISREG(st.st_mode) && st.st_size == sizeof *s &&
             read(fd, s, sizeof *s) == sizeof *s;
    close(fd);
    return ok && s->magic == SHUTTER_LIVE_MAGIC && s->abi == 1 && s->pid == pid;
}

static int bytes_match(int mem, uint32_t address, const void *expected, unsigned size) {
    unsigned char actual[4096];
    const unsigned char *p = expected;
    while (size) {
        unsigned n = size > sizeof actual ? sizeof actual : size;
        if (!read_exact(mem, actual, n, address) || memcmp(actual, p, n)) return 0;
        address += n; p += n; size -= n;
    }
    return 1;
}

static int same_admitted_file(const struct stat64 *a, const struct stat64 *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_mode == b->st_mode &&
           a->st_size == b->st_size && a->st_mtim.tv_sec == b->st_mtim.tv_sec &&
           a->st_mtim.tv_nsec == b->st_mtim.tv_nsec && a->st_ctim.tv_sec == b->st_ctim.tv_sec &&
           a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
}

static int refresh_admitted_image(struct image *im, const struct mapping *expected, const struct stat64 *file) {
    struct stat64 st;
    if (__fxstat64(3, im->fd, &st) || !same_admitted_file(&st, file)) return 0;
    for (unsigned i = 0; i < nmaps; i++) {
        struct mapping *m = &maps[i];
        if (m->lo == expected->lo && m->hi == expected->hi && m->offset == expected->offset &&
            m->inode == expected->inode && m->devmajor == expected->devmajor && m->devminor == expected->devminor &&
            !strcmp(m->perm, expected->perm) && !strcmp(m->path, expected->path)) {
            im->first = m;
            return 1;
        }
    }
    return 0;
}

static void build_config(struct nx_shutter_config *cfg, uint32_t iq_bias, uint32_t original_slot,
                         unsigned selection) {
    memset(cfg, 0, sizeof *cfg);
    cfg->abi = NX_SHUTTER_CONFIG_ABI;
    cfg->size = sizeof *cfg;
    cfg->lib_base = iq_bias;
    cfg->original_slot = original_slot;
    cfg->mode = NX_SHUTTER_MODE_CAP;
    cfg->selection = selection;
    cfg->max_selection = NX_SHUTTER_SELECTION_MAX;
}

static int mutate(unsigned pid, const char *command, const char *blob_path, unsigned selection) {
    char path[128], state_file[128];
    if (!state_path(pid, state_file, sizeof state_file)) {
        fprintf(stderr, "State directory must be tmpfs/ramfs; no target changed.\n");
        return 3;
    }
    struct shutter_live_state state;
    memset(&state, 0, sizeof state);
    int restoring = !strcmp(command, "restore");
    int existing = 0;
    if (restoring || access(state_file, F_OK) == 0) {
        if (!read_state(state_file, pid, &state)) {
            fprintf(stderr, "Invalid existing live state; refusing mutation.\n");
            return 3;
        }
        existing = 1;
    }
    int rc = 3, mem = -1, iq_ok = 0, libc_ok = 0, patched = 0, state_written = 0;
    const char *stage = "process-identity";
    uint32_t owned_region = 0, owned_size = 0;
    int mapping_reused = 0;
    uint32_t prev_slot = 0;
    struct image iq = {0}, libc = {0};
    iq.fd = libc.fd = -1;
    struct stopped *main_thread = NULL;
    struct thread identity;
    unsigned long long start = 0, admission_at = now_ms(), stopped_at = 0;
    struct stat64 app_file, iq_file, libc_file, check_file;
    struct mapping iq_map, libc_map;

    if (!task_identity(pid, pid, &identity)) goto done;
    start = identity.start;
    snprintf(path, sizeof path, "/proc/%u/exe", pid);
    char exe[512];
    ssize_t len = readlink(path, exe, sizeof exe - 1);
    if (len < 0) goto done;
    exe[len] = 0;
    if (strcmp(base(exe), "di-camera-app-nx300")) {
        fprintf(stderr, "Unexpected target executable.\n");
        goto done;
    }
    /* Authenticate the executable while all camera threads are running; never
     * hash NAND files inside the stop window. */
    int appfd = open(path, O_RDONLY | O_CLOEXEC);
    int exact = appfd >= 0 && !__fxstat64(3, appfd, &app_file) &&
                file_hash(appfd, STOCK_APP_SIZE, STOCK_APP_SHA) &&
                !__fxstat64(3, appfd, &check_file) && same_admitted_file(&app_file, &check_file);
    if (appfd >= 0) close(appfd);
    if (!exact) {
        fprintf(stderr, "Camera executable admission failed.\n");
        goto done;
    }
    if (!start || !load_maps(pid)) goto done;
    stage = "stock-ELF-and-code";
    iq_ok = image_open(pid, "libiq-fw-slpcam.so", STOCK_IQ_SIZE, STOCK_IQ_SHA, &iq);
    libc_ok = image_open(pid, "libc-2.13.so", STOCK_LIBC_SIZE, STOCK_LIBC_SHA, &libc);
    if (!libc_ok) libc_ok = image_open(pid, "libc.so.6", STOCK_LIBC_SIZE, STOCK_LIBC_SHA, &libc);
    if (!iq_ok || !libc_ok || __fxstat64(3, iq.fd, &iq_file) || __fxstat64(3, libc.fd, &libc_file)) goto done;
    iq_map = *iq.first;
    libc_map = *libc.first;
    {
        char msbuf[32];
        fprintf(stderr, "Shutter admission: elapsed_ms=%s; camera running\n",
                ms_text(msbuf, sizeof msbuf, now_ms() - admission_at));
    }
    if (abort_requested) goto done;
    stopped_at = now_ms();
    if (!attach_all(pid)) {
        fprintf(stderr, "Thread admission/attach failed; no slot write.\n");
        goto done;
    }
    for (unsigned i = 0; i < nstops; i++) if (stops[i].tid == pid) main_thread = &stops[i];
    if (!main_thread || !task_identity(pid, pid, &identity) || identity.start != start || !load_maps(pid)) goto done;
    snprintf(path, sizeof path, "/proc/%u/exe", pid);
    appfd = open(path, O_RDONLY | O_CLOEXEC);
    exact = appfd >= 0 && !__fxstat64(3, appfd, &check_file) && same_admitted_file(&app_file, &check_file);
    if (appfd >= 0) close(appfd);
    if (!exact || !refresh_admitted_image(&iq, &iq_map, &iq_file) ||
        !refresh_admitted_image(&libc, &libc_map, &libc_file)) {
        fprintf(stderr, "Process or authenticated mappings changed; no slot write.\n");
        goto done;
    }
    snprintf(path, sizeof path, "/proc/%u/mem", pid);
    mem = open(path, O_RDONLY | O_CLOEXEC);
    if (mem < 0 ||
        !code_check(mem, iq.bias + STOCK_IQ_CALC_TV_MAX, stock_calc_tv_body) ||
        !code_check(mem, iq.bias + STOCK_IQ_CALC_TV_MAX_PLT, stock_calc_tv_plt) ||
        !code_check(mem, iq.bias + STOCK_IQ_CALLER_CALL, stock_caller_call) ||
        !code_check(mem, libc.bias + STOCK_SVC, stock_svc)) goto done;

    stage = "RW-slot-admission";
    uint32_t slot = iq.bias + STOCK_IQ_CALC_TV_MAX_GOT;
    uint32_t bound_calc = iq.bias + STOCK_IQ_CALC_TV_MAX;
    uint32_t lazy_plt0 = iq.bias + STOCK_IQ_GOT_PLT0;
    struct mapping *ms = cover(slot, 4, 1, 0);
    if (!ms || ms->inode != iq_map.inode || ms->devmajor != iq_map.devmajor || ms->devminor != iq_map.devminor) {
        fprintf(stderr, "calcTvMaxCapture GOT slot is not in a writable libiq mapping; no target changed.\n");
        goto done;
    }
    uint32_t cur = 0;
    if (!read_exact(mem, &cur, 4, slot)) goto done;

    if (restoring) {
        stage = "restore";
        struct shutter_blob_header rh;
        int shape = existing && state.start == start && state.iq_bias == iq.bias && state.libc_bias == libc.bias &&
                    state.region && state.region % 4096 == 0 && state.region <= UINT32_MAX - state.length &&
                    state.length >= 4096 && cover(state.region, 64, 0, 1) &&
                    read_exact(mem, &rh, sizeof rh, state.region) &&
                    rh.magic == SHUTTER_BLOB_MAGIC && rh.abi == SHUTTER_BLOB_ABI &&
                    rh.code_size == rh.data_offset && rh.code_size % 4096 == 0 &&
                    rh.code_size <= state.length && rh.data_size <= state.length - rh.data_offset &&
                    state.entry == state.region + rh.entry && rh.config_offset == state.config_offset &&
                    cover(state.region, rh.code_size, 0, 1) &&
                    cover(state.region + rh.data_offset, rh.data_size, 1, 0) &&
                    rh.config_size == sizeof(struct nx_shutter_config) &&
                    state.config_offset >= rh.data_offset && state.config_offset % 4 == 0 &&
                    state.config_offset <= state.length - rh.config_size;
        if (!shape) {
            fprintf(stderr, "Saved live state does not match the resident shutter image; no target changed.\n");
            goto done;
        }
        uint32_t cfg_off = state.region + state.config_offset;
        uint32_t disarm[2] = {0U, 0U}, actual[2] = {0U, 0U};
        if (cover(cfg_off + 16, 8, 1, 0)) {
            /* Best-effort disarm first: mode (+16) and selection (+20). */
            if (poke(pid, cfg_off + 16, disarm, 8)) {
                if (!read_exact(mem, actual, 8, cfg_off + 16)) goto done;
                if (actual[0] || actual[1])
                    fprintf(stderr, "Disarm readback mode=%u selection=%u; continuing GOT restore.\n", actual[0], actual[1]);
            }
        }
        int decision = nx_shutter_restore_decision(cur, state.entry, state.original_slot);
        if (decision == NX_SHUTTER_RESTORE_PATCH_BACK) {
            if (!poke(pid, slot, &state.original_slot, 4)) goto done;
            if (!read_exact(mem, &cur, 4, slot) || cur != state.original_slot) {
                transaction_poisoned = 1;
                goto done;
            }
        } else if (decision == NX_SHUTTER_RESTORE_ALREADY_STOCK) {
            /* Slot already holds the saved stock word; nothing to patch. */
        } else {
            fprintf(stderr, "Unexpected calcTvMaxCapture GOT value %08x; no target changed.\n", cur);
            goto done;
        }
        if (abort_requested) goto done;
        unlink(state_file);
        state_written = 0;
        printf("{\"command\":\"restore\",\"pid\":%u,\"restored\":true,\"mapping_retained\":true,\"ready\":false}\n", pid);
        rc = 0;
        goto done;
    }

    if (existing) {
        /* Same-image re-apply: reuse the resident mapping, rewrite config to
         * switch the single knob, make sure the GOT slot points at the entry.
         * Code is never replaced while a previous call may be returning. */
        stage = "existing-config-update";
        unsigned char *saved = NULL;
        struct shutter_blob_header h;
        if (state.start != start || state.iq_bias != iq.bias || state.libc_bias != libc.bias ||
            state.region % 4096 || !state.length || state.region > UINT32_MAX - state.length) {
            fprintf(stderr, "Existing live state identity differs; restore or reboot first.\n");
            goto done;
        }
        if (!read_blob(blob_path, &saved, &h)) {
            fprintf(stderr, "Invalid RAM blob/header.\n");
            goto done;
        }
        struct shutter_blob_header mh;
        int same = state.length >= h.blob_size && state.length % 4096 == 0 &&
                   cover(state.region, h.code_size, 0, 1) &&
                   cover(state.region + h.data_offset, h.data_size, 1, 0) &&
                   bytes_match(mem, state.region, saved, h.code_size) &&
                   read_exact(mem, &mh, sizeof mh, state.region) && !memcmp(&mh, &h, sizeof h) &&
                   state.entry == state.region + h.entry && state.config_offset == h.config_offset;
        if (!same) {
            free(saved);
            fprintf(stderr, "Resident shutter image differs from blob; restore and reboot the camera before installing another build.\n");
            goto done;
        }
        struct nx_shutter_config cfg;
        build_config(&cfg, iq.bias, state.original_slot, selection);
        cfg.mode = NX_SHUTTER_MODE_PASSTHROUGH; /* keep disarmed while rewriting */
        cfg.selection = 0;
        memcpy(saved + h.config_offset, &cfg, sizeof cfg);
        uint32_t cfg_addr = state.region + h.config_offset;
        struct nx_shutter_config verify_cfg;
        memset(&verify_cfg, 0, sizeof verify_cfg);
        uint32_t final_words[2] = {NX_SHUTTER_MODE_CAP, selection};
        int ok = !abort_requested &&
                 poke(pid, cfg_addr, saved + h.config_offset, sizeof cfg) &&
                 bytes_match(mem, cfg_addr, saved + h.config_offset, sizeof cfg);
        if (ok) {
            ok = poke(pid, cfg_addr + 16, final_words, 8) &&
                 read_exact(mem, &verify_cfg, sizeof verify_cfg, cfg_addr) &&
                 nx_shutter_config_armed_ok(&verify_cfg, iq.bias, state.original_slot, selection);
        }
        free(saved);
        if (!ok) goto done;
        mapping_reused = 1;
        if (cur != state.entry) {
            if (cur != state.original_slot) {
                fprintf(stderr, "Unexpected calcTvMaxCapture GOT value %08x; no target changed.\n", cur);
                goto done;
            }
            uint32_t entry = state.entry, chk = 0;
            prev_slot = state.original_slot;
            if (!poke(pid, slot, &entry, 4)) goto done;
            patched = 1;
            if (!read_exact(mem, &chk, 4, slot) || chk != entry) goto done;
        }
        rc = 0;
        goto done;
    }

    /* Fresh apply: the slot must hold either the bound getter address or the
     * lazy-binding PLT0 target (stock file initial word 0x57300). */
    if (cur != bound_calc && cur != lazy_plt0) {
        fprintf(stderr, "Unrecognized resident calcTvMaxCapture hook %08x; refusing replacement.\n", cur);
        goto done;
    }
    prev_slot = cur;
    stage = "blob-admission";
    unsigned char *blob = NULL;
    struct shutter_blob_header h;
    if (!read_blob(blob_path, &blob, &h)) {
        fprintf(stderr, "Invalid RAM blob/header.\n");
        goto done;
    }
    struct nx_shutter_config cfg;
    build_config(&cfg, iq.bias, cur, selection);
    memcpy(blob + h.config_offset, &cfg, sizeof cfg);
    uint32_t size = (h.data_offset + h.data_size + 4095) & ~4095U, region = 0;
    uint32_t args[6] = {0, size, 3, 0x22, 0xffffffff, 0};
    stage = "mmap2";
    fprintf(stderr, "STAGE %s\n", stage);
    int called = remote_syscall(main_thread, libc.bias + STOCK_SVC, 192, args, &region);
    if (!called || kernel_error(region) || region % 4096) {
        free(blob);
        goto done;
    }
    owned_region = region;
    owned_size = size;
    stage = "private-map-copy";
    fprintf(stderr, "STAGE %s\n", stage);
    if (!load_maps(pid) || !cover(region, size, 1, 0)) {
        free(blob);
        goto done;
    }
    int wrote = poke(pid, region, blob, h.blob_size);
    free(blob);
    if (!wrote) goto done;
    uint32_t result = 0, flush[6] = {region, region + h.code_size, 0, 0, 0, 0};
    stage = "cacheflush";
    fprintf(stderr, "STAGE %s\n", stage);
    if (!remote_syscall(main_thread, libc.bias + STOCK_SVC, 0xf0002, flush, &result) || kernel_error(result)) goto done;
    uint32_t protect[6] = {region, h.code_size, 5, 0, 0, 0};
    stage = "mprotect";
    fprintf(stderr, "STAGE %s\n", stage);
    if (!remote_syscall(main_thread, libc.bias + STOCK_SVC, 125, protect, &result) || kernel_error(result)) goto done;
    if (!load_maps(pid) || !cover(region, h.code_size, 0, 1) ||
        !cover(region + h.data_offset, h.data_size, 1, 0)) goto done;
    state.magic = SHUTTER_LIVE_MAGIC;
    state.abi = 1;
    state.pid = pid;
    state.start = start;
    state.iq_bias = iq.bias;
    state.libc_bias = libc.bias;
    state.region = region;
    state.length = size;
    state.entry = region + h.entry;
    state.config_offset = h.config_offset;
    state.original_slot = cur;
    stage = "state-and-slot-commit";
    fprintf(stderr, "STAGE %s\n", stage);
    if (abort_requested || !write_state(state_file, &state)) goto done;
    state_written = 1;
    uint32_t entry = state.entry, chk = 0;
    if (!poke(pid, slot, &entry, 4)) goto done;
    patched = 1;
    if (!read_exact(mem, &chk, 4, slot) || chk != entry) goto done;
    rc = 0;

done:
    if (rc && patched) {
        uint32_t va = 0;
        if (!poke(pid, slot, &prev_slot, 4) || !read_exact(mem, &va, 4, slot) || va != prev_slot) transaction_poisoned = 1;
        else patched = 0;
    }
    if (rc && owned_region && !patched && !transaction_poisoned) {
        uint32_t args2[6] = {owned_region, owned_size, 0, 0, 0, 0}, value = 0;
        if (remote_syscall(main_thread, libc.bias + STOCK_SVC, 91, args2, &value) && !kernel_error(value)) {
            if (state_written) { unlink(state_file); state_written = 0; }
        } else {
            fprintf(stderr, "Unused private mapping retained after failure; no hooks claim success.\n");
        }
    }
    if (rc && state_written) fprintf(stderr, "Partial transaction recorded in tmpfs; retained mapping/state require inspect.\n");
    if (mem >= 0) close(mem);
    if (iq.fd >= 0) close(iq.fd);
    if (libc.fd >= 0) close(libc.fd);
    if (transaction_poisoned) {
        fprintf(stderr, "FATAL: context recovery incomplete; no success claimed.\n");
        return 5;
    }
    if (!detach_all()) {
        fprintf(stderr, "FATAL: not all TIDs detached.\n");
        return 5;
    }
    if (stopped_at) {
        char msbuf[32];
        fprintf(stderr, "Shutter target stop window: %s ms; file verification ran before attach.\n",
                ms_text(msbuf, sizeof msbuf, now_ms() - stopped_at));
    }
    if (!restoring && !rc) {
        printf("{\"command\":\"apply\",\"pid\":%u,\"hooks_installed\":true,\"region\":%u,\"mapping_reused\":%s,\"selection\":%u}\n",
               pid, state.region, mapping_reused ? "true" : "false", selection);
        FILE *status = fopen("/var/run/nx300m-shutter-status.json", "w");
        if (status) {
            fprintf(status, "{\"command\":\"apply\",\"pid\":%u,\"hooks_installed\":true,\"region\":%u,\"selection\":%u,\"build\":%u}",
                    pid, state.region, selection, SHUTTER_BLOB_BUILD);
            fclose(status);
        }
    }
    fprintf(stderr, "EXIT rc=%d stage=%s errno=%d\n", rc, stage, errno);
    if (rc == 3) fprintf(stderr, "Admission/syscall/patch failed at %s (errno=%d); no successful installation claimed.\n", stage, errno);
    return rc;
}

static int supervised_mutate(unsigned pid, const char *command, const char *blob, unsigned selection) {
    char path[128];
    if (!state_path(pid, path, sizeof path)) {
        fprintf(stderr, "No tmpfs/ramfs state directory for the transaction; nothing changed.\n");
        return 3;
    }
    /* Keep the worker log on the SD card (O_SYNC) so a camera power cycle does
     * not erase the failure evidence; fall back to tmpfs when the card is not
     * writable. */
    snprintf(path, sizeof path, "/mnt/mmc/nx300m-shutter-worker-%u.log", (unsigned)getpid());
    int log = open(path, O_RDWR | O_CREAT | O_TRUNC | O_SYNC | O_CLOEXEC, 0600);
    if (log < 0) {
        snprintf(path, sizeof path, "/var/run/nx300m-shutter-worker-%u.log", (unsigned)getpid());
        log = open(path, O_RDWR | O_CREAT | O_TRUNC | O_SYNC | O_CLOEXEC, 0600);
    }
    if (log < 0 && errno == EEXIST) {
        unlink(path);
        log = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    }
    if (log < 0) {
        fprintf(stderr, "Worker log open failed errno=%d path=%s; nothing changed.\n", errno, path);
        return 3;
    }
    pid_t child = fork();
    if (child < 0) {
        fprintf(stderr, "Recovery worker fork failed errno=%d; nothing changed.\n", errno);
        close(log);
        unlink(path);
        return 3;
    }
    if (!child) {
        dup2(log, STDOUT_FILENO);
        dup2(log, STDERR_FILENO);
        close(log);
        signal(SIGUSR1, request_abort);
        signal(SIGTERM, request_abort);
        signal(SIGINT, request_abort);
        signal(SIGPIPE, SIG_IGN);
        exit(mutate(pid, command, blob, selection));
    }
    unsigned long long deadline = now_ms() + 120000;
    int status = 0, finished = 0;
    while (now_ms() < deadline) {
        pid_t n = waitpid(child, &status, WNOHANG);
        if (n == child) { finished = 1; break; }
        if (n < 0 && errno != EINTR) break;
        struct timespec pause = {0, 10000000};
        nanosleep(&pause, NULL);
    }
    if (!finished) {
        kill(child, SIGUSR1);
        printf("{\"command\":\"%s\",\"pid\":%u,\"success\":false,\"recovery_worker\":%u,\"recovery_log\":\"%s\"}\n",
               command, pid, (unsigned)child, path);
        fprintf(stderr, "Deadline exceeded: recovery tracer remains alive; do not terminate that worker until it restores/detaches all TIDs.\n");
        close(log);
        return 5;
    }
    lseek(log, 0, SEEK_SET);
    char buf[4096];
    ssize_t n;
    while ((n = read(log, buf, sizeof buf)) > 0) fwrite(buf, 1, (size_t)n, stdout);
    close(log);
    unlink(path);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 5;
}

static void quoted(const char *s) {
    putchar('"');
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { putchar('\\'); putchar(c); }
        else if (c < 32) printf("\\u%04x", c);
        else putchar(c);
    }
    putchar('"');
}

static int inspect(unsigned pid) {
    unsigned nb = 0, na = 0;
    int identity = threads(pid, before, &nb);
    char path[64], exe[512];
    snprintf(path, sizeof path, "/proc/%u/exe", pid);
    ssize_t len = readlink(path, exe, sizeof exe - 1);
    if (len < 0) return 2;
    exe[len] = 0;
    int camera = !strcmp(base(exe), "di-camera-app-nx300"), map_ok = load_maps(pid);
    unsigned long long boot_start = 0;
    for (unsigned i = 0; i < nb; i++) if (before[i].tid == pid) boot_start = before[i].start;
    struct image iq = {0}, libc = {0};
    iq.fd = libc.fd = -1;
    int iq_ok = map_ok && image_open(pid, "libiq-fw-slpcam.so", STOCK_IQ_SIZE, STOCK_IQ_SHA, &iq);
    int libc_ok = map_ok && image_open(pid, "libc-2.13.so", STOCK_LIBC_SIZE, STOCK_LIBC_SHA, &libc);
    if (!libc_ok && map_ok) libc_ok = image_open(pid, "libc.so.6", STOCK_LIBC_SIZE, STOCK_LIBC_SHA, &libc);
    snprintf(path, sizeof path, "/proc/%u/mem", pid);
    int mem = open(path, O_RDONLY | O_CLOEXEC);
    int mem_errno = mem < 0 ? errno : 0;
    uint32_t slot_value = 0;
    int code = 0, slot_ok = 0, got_resolved = 0, got_lazy = 0, state_valid = 0, hooked = 0, ready = 0;
    uint32_t region = 0, cfg_mode = 0, cfg_selection = 0;
    uint32_t call_count = 0, capped_count = 0, last_stock = 0, last_result = 0, last_selection = 0;
    if (iq_ok && libc_ok && mem >= 0) {
        code = code_check(mem, iq.bias + STOCK_IQ_CALC_TV_MAX, stock_calc_tv_body) &&
               code_check(mem, iq.bias + STOCK_IQ_CALC_TV_MAX_PLT, stock_calc_tv_plt) &&
               code_check(mem, iq.bias + STOCK_IQ_CALLER_CALL, stock_caller_call) &&
               code_check(mem, libc.bias + STOCK_SVC, stock_svc);
        uint32_t slot = iq.bias + STOCK_IQ_CALC_TV_MAX_GOT;
        struct mapping *ms = cover(slot, 4, 1, 0);
        if (ms && ms->inode == iq.first->inode && ms->devmajor == iq.first->devmajor &&
            ms->devminor == iq.first->devminor && read_exact(mem, &slot_value, 4, slot)) {
            got_resolved = slot_value == iq.bias + STOCK_IQ_CALC_TV_MAX;
            got_lazy = slot_value == iq.bias + STOCK_IQ_GOT_PLT0;
            slot_ok = got_resolved || got_lazy;
            char saved[128];
            struct shutter_live_state s;
            int got = 0;
            if (state_path(pid, saved, sizeof saved)) {
                int fd = open(saved, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
                got = fd >= 0 && read(fd, &s, sizeof s) == sizeof s;
                if (fd >= 0) close(fd);
            }
            struct shutter_blob_header h;
            struct nx_shutter_config cfg;
            if (got && s.magic == SHUTTER_LIVE_MAGIC && s.abi == 1 && s.pid == pid && s.start == boot_start &&
                s.iq_bias == iq.bias && s.libc_bias == libc.bias &&
                s.region && s.region % 4096 == 0 && s.region <= UINT32_MAX - s.length && s.length >= 4096 &&
                cover(s.region, 64, 0, 1) && read_exact(mem, &h, sizeof h, s.region) &&
                h.magic == SHUTTER_BLOB_MAGIC && h.abi == SHUTTER_BLOB_ABI &&
                h.code_size == h.data_offset && h.code_size % 4096 == 0 &&
                h.code_size <= s.length && h.data_size <= s.length - h.data_offset &&
                cover(s.region, h.code_size, 0, 1) && cover(s.region + h.data_offset, h.data_size, 1, 0) &&
                s.config_offset == h.config_offset && s.config_offset >= h.data_offset &&
                s.config_offset % 4 == 0 && s.config_offset <= s.length - h.config_size &&
                s.entry == s.region + h.entry &&
                read_exact(mem, &cfg, sizeof cfg, s.region + s.config_offset) &&
                cfg.abi == NX_SHUTTER_CONFIG_ABI && cfg.size == sizeof cfg &&
                (slot_value == s.entry || slot_value == s.original_slot)) {
                state_valid = 1;
                region = s.region;
                cfg_mode = cfg.mode;
                cfg_selection = cfg.selection;
                call_count = cfg.call_count;
                capped_count = cfg.capped_count;
                last_stock = cfg.last_stock;
                last_result = cfg.last_result;
                last_selection = cfg.last_selection;
                hooked = slot_value == s.entry;
                ready = hooked && cfg.mode == NX_SHUTTER_MODE_CAP &&
                        cfg.selection >= 1U && cfg.selection <= NX_SHUTTER_SELECTION_MAX;
            }
        }
    }
    if (mem >= 0) close(mem);
    if (iq.fd >= 0) close(iq.fd);
    if (libc.fd >= 0) close(libc.fd);
    identity = identity && threads(pid, after, &na) && nb == na;
    for (unsigned i = 0; i < nb && identity; i++)
        if (before[i].tid != after[i].tid || before[i].start != after[i].start || before[i].tracer || after[i].tracer) identity = 0;
    printf("{\"command\":\"status\",\"pid\":%u,\"executable\":", pid);
    quoted(exe);
    printf(",\"camera_name\":%s,\"thread_identity_stable\":%s,\"threads\":%u,\"maps_read\":%s,"
           "\"stock_iq_sha256\":%s,\"stock_libc_sha256\":%s,\"memory_errno\":%d,\"code_bytes\":%s,"
           "\"slot_calc_tv_max\":%u,\"slot_in_stock_range\":%s,\"got_resolved\":%s,\"got_lazy\":%s,"
           "\"shutter_hook_active\":%s,\"state_valid\":%s,\"region\":%u,\"config_mode\":%u,\"config_selection\":%u,"
           "\"call_count\":%u,\"capped_count\":%u,\"last_stock\":%u,\"last_result\":%u,\"last_selection\":%u,"
           "\"ready\":%s,\"target_writes\":0}\n",
           camera ? "true" : "false", identity ? "true" : "false", nb, map_ok ? "true" : "false",
           iq_ok ? "true" : "false", libc_ok ? "true" : "false", mem_errno, code ? "true" : "false",
           slot_value, slot_ok ? "true" : "false", got_resolved ? "true" : "false", got_lazy ? "true" : "false",
           hooked ? "true" : "false", state_valid ? "true" : "false", region, cfg_mode, cfg_selection,
           call_count, capped_count, last_stock, last_result, last_selection, ready ? "true" : "false");
    /* Exit 0 means the read-only admission checks passed, never installation. */
    return identity && camera && iq_ok && libc_ok && code && (slot_ok || state_valid) ? 0 : 2;
}

int main(int argc, char **argv) {
    const char *command = "status";
    unsigned pid = 0, selection = 0;
    int select_set = 0;
    int next = 1;
    if (argc > 1 && argv[1][0] != '-') { command = argv[1]; next = 2; }
    if (strcmp(command, "status") && strcmp(command, "apply") && strcmp(command, "restore")) {
        fprintf(stderr, "usage: shutter_live_loader.arm [status|apply|restore] --pid PID [--blob FILE --select 0..9]\n");
        return 64;
    }
    const char *blob = NULL;
    for (int i = next; i < argc; i++) {
        if (!strcmp(argv[i], "--pid") && i + 1 < argc) { if (pid || !decimal(argv[++i], &pid)) goto usage; }
        else if (!strcmp(argv[i], "--blob") && i + 1 < argc) { if (blob) goto usage; blob = argv[++i]; }
        else if (!strcmp(argv[i], "--select") && i + 1 < argc) {
            const char *v = argv[++i];
            if (select_set) goto usage;
            if (!strcmp(v, "0")) { selection = 0U; select_set = 1; }
            else if (decimal(v, &selection) && selection <= NX_SHUTTER_SELECTION_MAX) select_set = 1;
            else goto usage;
        }
        else goto usage;
    }
    if (!pid) goto usage;
    if (!strcmp(command, "status")) { if (blob || select_set) goto usage; return inspect(pid); }
    if (!strcmp(command, "restore")) { if (blob || select_set) goto usage; return supervised_mutate(pid, command, NULL, 0); }
    if (!blob || !select_set) goto usage;
    return supervised_mutate(pid, command, blob, selection);
usage:
    fprintf(stderr, "usage: shutter_live_loader.arm [status|apply|restore] --pid PID [--blob FILE --select 0..9]\n");
    return 64;
}
