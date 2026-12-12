#ifndef PARAMS_H_INCLUDED
#define PARAMS_H_INCLUDED

struct cam_params {
    int pid;
    int iso;
    int iso_max;
    int af_area;
    int wb;
    int metering;
    int drive;
    int quality;
    int pw;
    int af_mode;
    int flash;
    int touch_af;
    unsigned int shutter_num;
    unsigned int shutter_den;
    unsigned int aperture10;
    unsigned int tv16;
    unsigned int av16;
    /* 对焦框坐标。文档已定论：对焦框由显示控制器硬件直接画，
     * 不在任何可读缓冲里，LCD 寄存器也不跟随 AF 点变化 —— 恒为 -1（不可用）。
     * 保留字段是为了让 /api/v1/params 的 JSON 结构稳定。 */
    int af_x;
    int af_y;
};

int params_read(struct cam_params *p);
int params_find_pid(void);

#endif