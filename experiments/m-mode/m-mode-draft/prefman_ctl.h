#ifndef PREFMAN_CTL_H_INCLUDED
#define PREFMAN_CTL_H_INCLUDED

#include <stddef.h>

/*
 * prefman_ctl —— NX300 1.45 M 档远程调参：prefman 主路线（草稿，未编译/未上机）
 *
 * 设计要点：
 *   - 只调用 /usr/bin/prefman get|set 1 <offset> l [value]；绝不调用 save / save_file /
 *     reset / load / load_file / deinit，也不执行 prefman.sh --stop。
 *   - 只写一个字段；写后回读 prefman + params_read（生效值）；失败回滚原值并回读。
 *   - 需要时用 /usr/bin/st key mode smart; sleep; /usr/bin/st key mode m 触发重载。
 *   - 依赖 main.c 的 SIGCHLD=SIG_IGN 现实：不信任 pclose/system 退出码，只信任回读值。
 *
 * 详细设计见 D:\nx300work\out\m-mode-prefman-design.md
 */

struct prefman_state {
    int fno;        /* 0x08 APPPREF_FNO_INDEX, Av x16 */
    int shutter;    /* 0x10 APPPREF_SHUTTER_SPEED_INDEX, Tv x16 */
    int evc;        /* 0x18 APPPREF_EVC（只读候选） */
    int iso;        /* 0x64 APPPREF_ISO_PAS, 整档索引 0..9 */
    int iso_third;  /* 0x6c APPPREF_ISO_PAS_1_3, 1/3 档索引 0..25 */
    int have_fno;
    int have_shutter;
    int have_evc;
    int have_iso;
    int have_iso_third;
};

struct prefman_result {
    int ok;              /* 1 = 写入且 prefman/生效值回读一致；0 = 拒绝或失败 */
    int status;          /* 建议 HTTP 状态码 */
    const char *error;   /* 静态错误串；成功时为 NULL */
    const char *field;   /* 请求字段名（静态串） */
    int requested;       /* API 语义值：iso 实际值 / av16 / tv16 */
    int raw_requested;   /* prefman 原生值：iso 索引 / av16 / tv16 */
    int before;          /* API 语义写前值 */
    int raw_before;      /* prefman 原生写前值 */
    int after;           /* 写后生效值（失败时可能为最后回读值） */
    int pref_after;      /* 写后 prefman 回读值 */
    int verified;        /* 1 = prefman 与生效值均匹配 */
    int reloaded;        /* 1 = 执行过 mode bounce */
    int rollback_needed; /* 1 = 已发生过写入但验证失败 */
    int rolled_back;     /* 1 = 回滚后 prefman 与生效值均恢复为写前值 */
    int mode;            /* 最后一次读到的 sysfs dial mode（9=M） */
};

/* 读取 prefman 5 字段（只读，无副作用）。返回 0 表示至少字段读取不致命；
 * 具体字段是否成功看 have_*。 */
int prefman_ctl_read_state(struct prefman_state *st);

/* 只读：/api/v1/params/pref 的 JSON（pref + active + consistent）。返回 0 成功。 */
int prefman_ctl_status_json(char *buf, size_t cap);

/* 受护栏单字段写入。
 * field: "iso" | "av16" | "tv16"
 * value: iso 用实际 ISO 数值（100..25600 整档）；av16/tv16 用表内整数
 * reload_mode: "auto"（默认/NULL）| "bounce" | "none"
 */
int prefman_ctl_set(const char *field, int value, int confirm,
                    const char *reload_mode, struct prefman_result *out);

/* 记录最近一次经 daemon 注入的按键命令（用于快门/录像冷却）。 */
void prefman_ctl_note_input(const char *command);

/* 表/解码辅助（只读）。未知值返回 NULL。 */
const char *prefman_iso_name(int iso);
const char *prefman_av_name(int av16);
const char *prefman_tv_name(int tv16);
int prefman_iso_to_index(int iso);       /* 整档索引 1..9；非整档返回 -1 */
int prefman_iso_to_third(int iso);       /* 1/3 档索引 1..25；未知返回 -1 */

#endif
