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
    /* AF 点坐标（AF 空间，读自 0x4df694/0x4df698）。对焦框本身由显示控制器
     * 硬件直接画，拿不到像素，客户端用这两个坐标自己画框：
     *   canvas_x = (af_x + 9.9) / 0.9092
     *   canvas_y = (af_y + 36.3) / 0.9487
     * 读取失败或超出 800x480 合理范围时为 -1（不可用）。 */
    int af_x;
    int af_y;
};

int params_read(struct cam_params *p);
int params_find_pid(void);

#endif