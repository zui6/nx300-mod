/* NX300 1.45 shutter-limit core (shared by the ARM RAM blob and the PC test).
 *
 * Stock libiq-fw-slpcam.so (NX300 1.45, md5 add0a4cda3aea79005a4a25cc64af4c7)
 * exports CAeInfoIF::calcTvMaxCapture at +0x2f8518:
 *
 *   002f8518: e1d00cf8  ldrsh r0, [r0, #0xc8]
 *   002f851c: e3500000  cmp   r0, #0
 *   002f8520: 13a000d0  movne r0, #0xd0
 *   002f8524: 03a000c8  moveq r0, #0xc8
 *   002f8528: e12fff1e  bx    lr
 *
 * tv16 is 16 * APEX Tv (1 us = 1e6 / 2^(tv16/16)); the stock getter returns
 * 208 (0xd0, ~1/8192 s) when *(int16_t *)(this + 0xc8) != 0, else 200 (0xc8,
 * ~1/6000 s). The cap table below is the upstream NX300M shutter_limit table,
 * whose probe verified the same stock return contract (raw == flag?208:200)
 * and whose tv16/usec pairs were checked with CAeSensorIF::AeChangeTvalue256ToUsec.
 *
 * Freestanding C99: no libc, no floats, no allocation.
 */
#ifndef NX_SHUTTER_LIMIT_CORE_H
#define NX_SHUTTER_LIMIT_CORE_H

#define NX_SHUTTER_SELECTION_MAX 9U
#define NX_SHUTTER_CONFIG_ABI 1U
#define NX_SHUTTER_MODE_PASSTHROUGH 0U
#define NX_SHUTTER_MODE_CAP 1U
#define NX_SHUTTER_STOCK_FLAG_OFFSET 0xc8U
#define NX_SHUTTER_STOCK_TV16_NORMAL 200U   /* 0xc8 */
#define NX_SHUTTER_STOCK_TV16_EXTENDED 208U /* 0xd0 */

/* Layout shared by blob (.config section), loader (build_config/poke) and PC
 * test. mode sits at +16 and selection at +20 so the loader can switch the
 * single knob with one 8-byte POKEDATA after writing a disarmed copy. */
struct nx_shutter_config {
    unsigned abi;             /* +0  NX_SHUTTER_CONFIG_ABI */
    unsigned size;            /* +4  sizeof(struct nx_shutter_config) == 68 */
    unsigned lib_base;        /* +8  libiq-fw-slpcam.so load bias */
    unsigned original_slot;   /* +12 saved PLT GOT word (PLT0 or resolved fn) */
    unsigned mode;            /* +16 0=passthrough 1=cap */
    unsigned selection;       /* +20 0=off, 1..9 = limits_tv16 index */
    unsigned max_selection;   /* +24 9 (validation constant) */
    unsigned reserved[5];     /* +28..+47 must stay zero */
    volatile unsigned call_count;      /* +48 */
    volatile unsigned capped_count;    /* +52 */
    volatile unsigned last_stock;      /* +56 */
    volatile unsigned last_result;     /* +60 */
    volatile unsigned last_selection;  /* +64 effective selection (0 when off) */
};
typedef char nx_shutter_config_size_check[sizeof(struct nx_shutter_config) == 68 ? 1 : -1];

/* Upstream NX300M limits_tv16[]/limits_us[]; selection 0 = disabled. */
static const int nx_shutter_limits_tv16[10] = {0, 94, 111, 127, 143, 159, 175, 191, 200, 207};
static const unsigned nx_shutter_limits_us[10] = {0, 17039, 8158, 4079, 2039, 1019, 509, 254, 172, 127};

/* Exact stock return contract: nonzero flag -> 208, zero -> 200. */
static int nx_shutter_stock_tv16(int flag) {
    return flag ? (int)NX_SHUTTER_STOCK_TV16_EXTENDED : (int)NX_SHUTTER_STOCK_TV16_NORMAL;
}

/* Cap only: the result is never faster than stock and never exceeds the limit.
 * mode != 1, selection 0, or an out-of-range selection is pure pass-through. */
static int nx_shutter_select_result(int stock, unsigned selection, unsigned mode) {
    int limit;
    if (mode != NX_SHUTTER_MODE_CAP) return stock;
    if (!selection || selection > NX_SHUTTER_SELECTION_MAX) return stock;
    limit = nx_shutter_limits_tv16[selection];
    return stock > limit ? limit : stock;
}

/* Restore slot decision (shared by loader restore and PC test):
 *   cur == original_slot            -> already stock, nothing to write
 *   cur == blob entry (not stock)   -> write original_slot back and read back
 *   anything else                   -> refuse, touch nothing */
#define NX_SHUTTER_RESTORE_PATCH_BACK 0
#define NX_SHUTTER_RESTORE_ALREADY_STOCK 1
#define NX_SHUTTER_RESTORE_UNKNOWN_SLOT 2
static int nx_shutter_restore_decision(unsigned cur, unsigned entry, unsigned original_slot) {
    if (cur == original_slot) return NX_SHUTTER_RESTORE_ALREADY_STOCK;
    if (cur == entry) return NX_SHUTTER_RESTORE_PATCH_BACK;
    return NX_SHUTTER_RESTORE_UNKNOWN_SLOT;
}

/* Post-apply config readback check (abi/size/shape/identity/mode/selection,
 * counters freshly zeroed by the loader). NULL or malformed -> false. */
static int nx_shutter_config_armed_ok(const struct nx_shutter_config *cfg, unsigned lib_base,
                                      unsigned original_slot, unsigned selection) {
    if (!cfg) return 0;
    return cfg->abi == NX_SHUTTER_CONFIG_ABI && cfg->size == sizeof(struct nx_shutter_config) &&
           cfg->lib_base == lib_base && cfg->original_slot == original_slot &&
           cfg->mode == NX_SHUTTER_MODE_CAP && cfg->selection == selection &&
           cfg->max_selection == NX_SHUTTER_SELECTION_MAX &&
           cfg->call_count == 0 && cfg->capped_count == 0;
}

/* Restore/rewrite disarm check: mode 0 and selection 0 is pure pass-through. */
static int nx_shutter_config_disarmed_ok(const struct nx_shutter_config *cfg) {
    if (!cfg) return 0;
    return cfg->abi == NX_SHUTTER_CONFIG_ABI && cfg->size == sizeof(struct nx_shutter_config) &&
           cfg->mode == NX_SHUTTER_MODE_PASSTHROUGH && cfg->selection == 0;
}

/* Hook body executed in place of stock calcTvMaxCapture. self is CAeInfoIF*;
 * only the stock field +0xc8 is read from it. cfg lives in the blob's own RW
 * data page. Counters are best-effort diagnostics (single AE thread expected;
 * a torn counter only affects status readback, never the returned value). */
static int nx_shutter_hook_body(struct nx_shutter_config *cfg, const void *self) {
    int flag = self ? (int)(*(const volatile short *)((const unsigned char *)self + NX_SHUTTER_STOCK_FLAG_OFFSET)) : 0;
    int stock = nx_shutter_stock_tv16(flag);
    unsigned mode = NX_SHUTTER_MODE_PASSTHROUGH;
    unsigned sel = 0;
    int result;
    if (!cfg || cfg->abi != NX_SHUTTER_CONFIG_ABI ||
        cfg->size != sizeof(struct nx_shutter_config)) return stock;
    mode = cfg->mode;
    sel = cfg->selection;
    if (mode != NX_SHUTTER_MODE_CAP || sel > NX_SHUTTER_SELECTION_MAX) sel = 0;
    result = nx_shutter_select_result(stock, sel, mode);
    cfg->last_stock = (unsigned)stock;
    cfg->last_result = (unsigned)result;
    cfg->last_selection = sel;
    cfg->call_count = cfg->call_count + 1U;
    if (result != stock) cfg->capped_count = cfg->capped_count + 1U;
    return result;
}
#endif
