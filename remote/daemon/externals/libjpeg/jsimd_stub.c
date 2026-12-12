/* 无 SIMD 的桩：can_* 返回 0，其余函数不会被调用 */
int jsimd_c_can_null_convert(void) { return 0; }
int jsimd_c_null_convert(void) { return 0; }
int jsimd_can_convsamp(void) { return 0; }
int jsimd_can_convsamp_float(void) { return 0; }
int jsimd_can_fdct_float(void) { return 0; }
int jsimd_can_fdct_ifast(void) { return 0; }
int jsimd_can_fdct_islow(void) { return 0; }
int jsimd_can_h2v1_downsample(void) { return 0; }
int jsimd_can_h2v2_downsample(void) { return 0; }
int jsimd_can_h2v2_smooth_downsample(void) { return 0; }
int jsimd_can_huff_encode_one_block(void) { return 0; }
int jsimd_can_quantize(void) { return 0; }
int jsimd_can_quantize_float(void) { return 0; }
int jsimd_can_rgb_gray(void) { return 0; }
int jsimd_can_rgb_ycc(void) { return 0; }
int jsimd_convsamp(void) { return 0; }
int jsimd_convsamp_float(void) { return 0; }
int jsimd_fdct_float(void) { return 0; }
int jsimd_fdct_ifast(void) { return 0; }
int jsimd_fdct_islow(void) { return 0; }
int jsimd_h2v1_downsample(void) { return 0; }
int jsimd_h2v2_downsample(void) { return 0; }
int jsimd_h2v2_smooth_downsample(void) { return 0; }
int jsimd_huff_encode_one_block(void) { return 0; }
int jsimd_quantize(void) { return 0; }
int jsimd_quantize_float(void) { return 0; }
int jsimd_rgb_gray_convert(void) { return 0; }
int jsimd_rgb_ycc_convert(void) { return 0; }

int jsimd_can_encode_mcu_AC_first_prepare(void) { return 0; }
int jsimd_can_encode_mcu_AC_refine_prepare(void) { return 0; }

int jsimd_encode_mcu_AC_first_prepare(void) { return 0; }
int jsimd_encode_mcu_AC_refine_prepare(void) { return 0; }
