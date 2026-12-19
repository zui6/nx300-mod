/*
 * mmode_probe.c - NX300 1.45 on-camera READ-ONLY probe (draft, not deployed).
 *
 * Uses only process_vm_readv + /proc + sysfs. No ptrace, no writes, no attach.
 * Safe to run while camera is idle; intended as the first on-device step once
 * camera operation is re-enabled by the owner.
 *
 * Build (PC, zig cc):
 *   zig cc -target arm-linux-musleabi -mcpu=cortex_a9 -O2 -static \
 *       -o mmode_probe mmode_probe.c
 * Deploy: copy to /tmp/mmode_probe (tmpfs) on camera, run:
 *   ./mmode_probe
 *
 * Output: "key=dec (0xhex)" lines + a small summary (expected mapping).
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#ifndef __NR_process_vm_readv
#define __NR_process_vm_readv 376
#endif

#define DIAL_MODE_PATH "/sys/devices/platform/d4keys-polled/mode"
#define FIELD_LO 0x4df000UL
#define FIELD_HI 0x4e0000UL
#define FIELD_TABLE 0x156c38UL

struct item {
    const char *name;
    unsigned long addr;
    int width; /* 2 or 4 */
    const char *note;
};

static const struct item ITEMS[] = {
    {"av_actual_or_ae", 0x4df5b4UL, 4, "neighbour of 0x4df5b8, likely camera-reported Av/related"},
    {"tv_actual",       0x4df5b8UL, 4, "params.c tv16; camera-reported Tv (not UI setting)"},
    {"shutter_packed",  0x4df5dcUL, 4, "lo16=den hi16=num"},
    {"fno",             0x4df5e0UL, 4, "fno field (id 0x08)"},
    {"aperture10",      0x4df5e2UL, 2, "aperture x10 (u16)"},
    {"av16_user",       0x4df5e4UL, 4, "id 0x09 user Av x16"},
    {"tv16_user",       0x4df5e8UL, 4, "id 0x0a user Tv x16 (prefman 0x10)"},
    {"ev_index",        0x4df5c4UL, 4, "id 0x03 EV index 0..18 (prefman 0x18); 9=0.0EV, steps 1/3"},
    {"ev_aux",          0x4df5c8UL, 4, "id 0x04 aux EV selector 0..2 (set_ev reads it as icon index)"},
    {"iso_whole_idx",   0x4df648UL, 4, "id 0x1a ISO whole-stop index (prefman 0x64)"},
    {"iso_third_idx",   0x4df64cUL, 4, "id 0x1b ISO 1/3-stop index (prefman 0x6c)"},
    {"iso_step",        0x4df72cUL, 4, "id 0x57: 0=1/3-stop, 1=1-stop (observed)"},
    {"mode_3f0",        0x4dfbacUL, 4, "control id 0x3f0 = UI_Get_Value(0x3f0) eUI_MODE; 2..6/0x1c => normal DB mapping"},
    {"iso_actual",      0x5c3890UL, 4, "params.c iso (camera actual ISO)"},
    {"iso_max_actual",  0x5c3894UL, 4, "params.c iso_max"},
    {"ev_global_338654",0x338654UL, 4, "pointer read/written by set_ev (OSD global pointer, diagnostic only)"},
};

static int vm_read(int pid, unsigned long addr, void *buf, size_t len)
{
    struct iovec local, remote;
    local.iov_base = buf;
    local.iov_len = len;
    remote.iov_base = (void *)addr;
    remote.iov_len = len;
    return (int)syscall(__NR_process_vm_readv, pid, &local, 1, &remote, 1, 0);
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

static void read_maps(int pid)
{
    char path[64], line[512];
    FILE *f;
    snprintf(path, sizeof(path), "/proc/%d/maps", pid);
    f = fopen(path, "r");
    if (!f) { printf("maps_error=%d\n", errno); return; }
    printf("# maps (relevant):\n");
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, "di-camera-app") || strstr(line, "[stack]") || strstr(line, "[heap]"))
            printf("# %s", line);
    }
    fclose(f);
}

static void read_dial_mode(void)
{
    char buf[32] = {0};
    int fd = open(DIAL_MODE_PATH, O_RDONLY);
    int n = (fd >= 0) ? (int)read(fd, buf, sizeof(buf) - 1) : -1;
    if (fd >= 0) close(fd);
    if (n > 0) {
        buf[strcspn(buf, "\r\n")] = 0;
        printf("dial_mode=%s (expect 9 = M)\n", buf);
    } else {
        printf("dial_mode=UNREADABLE\n");
    }
}

int main(int argc, char **argv)
{
    int pid = -1;
    unsigned int vals[sizeof(ITEMS) / sizeof(ITEMS[0])];
    int ok[sizeof(ITEMS) / sizeof(ITEMS[0])];
    size_t i;

    for (int a = 1; a < argc; a++) {
        if (strcmp(argv[a], "--pid") == 0 && a + 1 < argc) pid = atoi(argv[++a]);
    }
    if (pid <= 0) pid = find_camera_pid();
    if (pid <= 0 || !pid_is_camera(pid)) {
        printf("ERROR camera process not found\n");
        return 1;
    }
    printf("pid=%d\n", pid);
    read_dial_mode();

    memset(vals, 0, sizeof(vals));
    memset(ok, 0, sizeof(ok));
    for (i = 0; i < sizeof(ITEMS) / sizeof(ITEMS[0]); i++) {
        unsigned char raw[4] = {0, 0, 0, 0};
        if (vm_read(pid, ITEMS[i].addr, raw, ITEMS[i].width) == ITEMS[i].width) {
            ok[i] = 1;
            if (ITEMS[i].width == 2) vals[i] = raw[0] | (raw[1] << 8);
            else vals[i] = raw[0] | (raw[1] << 8) | (raw[2] << 16) | ((unsigned)raw[3] << 24);
        }
    }

    printf("# fields (direct read, READ-ONLY):\n");
    for (i = 0; i < sizeof(ITEMS) / sizeof(ITEMS[0]); i++) {
        if (ok[i]) printf("%s@0x%lx=%u (0x%x)  # %s\n",
                          ITEMS[i].name, ITEMS[i].addr, vals[i], vals[i], ITEMS[i].note);
        else printf("%s@0x%lx=UNREADABLE  # %s\n",
                    ITEMS[i].name, ITEMS[i].addr, ITEMS[i].note);
    }

    /* decode summary */
    unsigned iso_whole = vals[9], iso_third = vals[10], mode = vals[12];
    static const int whole_tab[] = {0, 100, 200, 400, 800, 1600, 3200, 6400, 12800, 25600};
    static const int third_tab[] = {0, 100, 125, 160, 200, 250, 320, 400, 500, 640,
                                    800, 1000, 1250, 1600, 2000, 2500, 3200, 4000, 5000, 6400,
                                    8000, 10000, 12800, 16000, 20000, 25600};
    printf("# summary:\n");
    if (iso_whole < 10 && iso_third < 26) {
        printf("# iso_whole_idx=%u -> %d ; iso_third_idx=%u -> %d ; actual_iso=%u\n",
               iso_whole, whole_tab[iso_whole], iso_third, third_tab[iso_third], vals[13]);
        printf("# pair_consistent=%s\n",
               (whole_tab[iso_whole] == third_tab[iso_third]) ? "true" : "false");
    } else {
        printf("# iso indices out of expected range (whole=%u third=%u)\n", iso_whole, iso_third);
    }
    printf("# mode_3f0=%u -> normal_db_mapping(0x10/0x12/1/3)=%s\n",
           mode, (mode >= 2 && mode <= 6) || mode == 0x1c ? "true" : "false(or 0x1c branch)");
    printf("# ev_index=%u -> %s EV (9=0.0, 1/3 steps; OSD ref only)\n",
           vals[7], (vals[7] >= 0 && vals[7] <= 18) ? "valid" : "OUT-OF-RANGE");
    {
        char p[64];
        snprintf(p, sizeof(p), "/proc/%d/task", pid);
        DIR *td = opendir(p);
        if (td) {
            struct dirent *e;
            int n = 0;
            printf("# threads:");
            while ((e = readdir(td)) != NULL) {
                if (e->d_name[0] >= '0' && e->d_name[0] <= '9') {
                    printf(" %s", e->d_name);
                    n++;
                }
            }
            closedir(td);
            printf(" (count=%d)\n", n);
        }
    }
    read_maps(pid);
    (void)FIELD_LO; (void)FIELD_HI; (void)FIELD_TABLE;
    return 0;
}
