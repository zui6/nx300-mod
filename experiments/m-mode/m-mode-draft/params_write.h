#ifndef PARAMS_WRITE_H_INCLUDED
#define PARAMS_WRITE_H_INCLUDED

#include <stddef.h>

/*
 * 【已降级：旧路线 B / 后备与诊断，不再默认集成】
 *
 * 草稿：M 档远程调参的受护栏写入模块（process_vm_writev 直接写 di-camera-app .bss；
 * 默认拒绝所有写入）。
 *
 * 取舍（2026-12-19）：
 *   - 首选路线已改为 prefman（见 prefman_ctl.h/.c、api_server_prefman.c.patch、
 *     out/m-mode-prefman-design.md）。prefman 走相机原厂偏好库共享内存 + 模式重载，
 *     不需要猜测/绕过 di-camera-app 内部 DB 同步。
 *   - 本模块保留仅作 Phase 1 只读差分/诊断参考或极端情况下的对照实验；默认编译不包含，
 *     与 api_server_prefman.c.patch 不要同时启用（两者的 /api/v1/params/set 语义不同）。
 *   - 旧 api_server.c.patch 已由 api_server_prefman.c.patch 取代，勿同时应用。
 *
 * 默认白名单全部关闭；只有完成 Phase 1 只读确认（地址/编码/回读）后，
 * 才可把对应编译期开关打开（如 PARAMS_WRITE_ENABLE_EV=1）并在真机实验实例上验证。
 */

struct params_write_result {
    int ok;               /* 1 = 写入且两次回读一致；0 = 拒绝或失败 */
    int status;           /* 建议 HTTP 状态码 */
    const char *error;    /* 静态错误字符串；成功时为 NULL */
    const char *field;    /* 请求的字段名（静态表项，不释放） */
    int requested;
    int before;           /* 写前原值（读失败时为 0） */
    int after;            /* 写后最终回读值 */
    int verified;         /* 回读一致为 1 */
    int rollback_needed;  /* 已经发生过写入但校验失败 */
    int rolled_back;      /* 回滚写入后回读等于 before 为 1 */
    int pid;              /* 目标相机进程 pid */
    unsigned long addr;   /* 实际访问的地址 */
};

/* 受护栏单字段写入；confirm 必须为 1；同一时间只允许一个请求（mongoose 单线程）。 */
int params_write_set(const char *field, int value, int confirm,
                     struct params_write_result *out);

/* 记录最近的快门 / 录像注入命令，供写入护栏做冷却判定。 */
void params_write_note_input(const char *command);

/* 只读：输出候选地址 + 当前值 + 是否允许写入（JSON）。 */
int params_write_candidates_json(char *buf, size_t cap);

#endif
