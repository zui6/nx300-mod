/* Host-side test for the NX300 1.45 shutter-limit draft (no camera, no ARM).
 *
 * Build:
 *   gcc -O2 -std=c99 -Wall -Wextra -I<draft> pc/shutter_pc_test.c -o shutter_pc_test
 * Run:
 *   ./shutter_pc_test
 *
 * It exercises the shared decision logic in shutter_limit_core.h against the
 * stock calcTvMaxCapture contract extracted from libiq-fw-slpcam.so 1.45:
 *   ldrsh r0,[r0,#0xc8]; cmp r0,#0; movne r0,#0xd0; moveq r0,#0xc8; bx lr
 * i.e. stock returns 208 when the int16 flag is nonzero, else 200, and the
 * upstream NX300M cap table {0,94,111,127,143,159,175,191,200,207}. */
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "../shutter_limit_core.h"
#include "../blob/shutter_blob.h"

static int fails;
static int checks;

#define CHECK(cond, fmt, ...) do { \
    checks++; \
    if (!(cond)) { \
        printf("FAIL %s:%d: " fmt "\n", __FILE__, __LINE__, ##__VA_ARGS__); \
        fails++; \
    } \
} while (0)

struct fake_caeinfo {
    unsigned char pad[0xc8];
    short flag;
};

static void test_layout(void) {
    CHECK(sizeof(struct nx_shutter_config) == 68, "config size %u", (unsigned)sizeof(struct nx_shutter_config));
    CHECK(offsetof(struct nx_shutter_config, abi) == 0, "abi offset");
    CHECK(offsetof(struct nx_shutter_config, size) == 4, "size offset");
    CHECK(offsetof(struct nx_shutter_config, lib_base) == 8, "lib_base offset");
    CHECK(offsetof(struct nx_shutter_config, original_slot) == 12, "original_slot offset");
    CHECK(offsetof(struct nx_shutter_config, mode) == 16, "mode offset");
    CHECK(offsetof(struct nx_shutter_config, selection) == 20, "selection offset");
    CHECK(offsetof(struct nx_shutter_config, max_selection) == 24, "max_selection offset");
    CHECK(offsetof(struct nx_shutter_config, reserved) == 28, "reserved offset");
    CHECK(offsetof(struct nx_shutter_config, call_count) == 48, "call_count offset");
    CHECK(offsetof(struct nx_shutter_config, capped_count) == 52, "capped_count offset");
    CHECK(offsetof(struct nx_shutter_config, last_stock) == 56, "last_stock offset");
    CHECK(offsetof(struct nx_shutter_config, last_result) == 60, "last_result offset");
    CHECK(offsetof(struct nx_shutter_config, last_selection) == 64, "last_selection offset");
    CHECK(offsetof(struct nx_shutter_config, selection) - offsetof(struct nx_shutter_config, mode) == 4,
          "mode+selection must be one contiguous 8-byte loader poke");
    CHECK(sizeof(struct shutter_blob_header) == 64, "header size %u", (unsigned)sizeof(struct shutter_blob_header));
    CHECK(offsetof(struct shutter_blob_header, magic) == 0, "magic offset");
    CHECK(offsetof(struct shutter_blob_header, blob_size) == 8, "blob_size offset");
    CHECK(offsetof(struct shutter_blob_header, code_size) == 12, "code_size offset");
    CHECK(offsetof(struct shutter_blob_header, data_offset) == 16, "data_offset offset");
    CHECK(offsetof(struct shutter_blob_header, data_size) == 20, "data_size offset");
    CHECK(offsetof(struct shutter_blob_header, entry) == 24, "entry offset");
    CHECK(offsetof(struct shutter_blob_header, config_offset) == 28, "config_offset offset");
    CHECK(offsetof(struct shutter_blob_header, config_size) == 32, "config_size offset");
    CHECK(offsetof(struct shutter_blob_header, build_tag) == 36, "build_tag offset");
    CHECK(offsetof(struct shutter_blob_header, reserved) == 40, "reserved offset");
    CHECK(SHUTTER_BLOB_MAGIC == 0x53484231U, "magic");
    CHECK(SHUTTER_BLOB_ABI == 1U, "abi");
    CHECK(NX_SHUTTER_CONFIG_ABI == 1U, "config abi");
    CHECK(NX_SHUTTER_SELECTION_MAX == 9U, "selection max");
    CHECK(NX_SHUTTER_STOCK_FLAG_OFFSET == 0xc8U, "flag offset");
}

static void test_tables(void) {
    static const int expect_tv[10] = {0, 94, 111, 127, 143, 159, 175, 191, 200, 207};
    static const unsigned expect_us[10] = {0, 17039, 8158, 4079, 2039, 1019, 509, 254, 172, 127};
    for (unsigned i = 0; i < 10; i++) {
        CHECK(nx_shutter_limits_tv16[i] == expect_tv[i], "tv16[%u]=%d", i, nx_shutter_limits_tv16[i]);
        CHECK(nx_shutter_limits_us[i] == expect_us[i], "us[%u]=%u", i, nx_shutter_limits_us[i]);
    }
    for (unsigned i = 2; i < 10; i++) {
        CHECK(nx_shutter_limits_tv16[i] > nx_shutter_limits_tv16[i - 1], "tv16 monotonic at %u", i);
        CHECK(nx_shutter_limits_us[i] < nx_shutter_limits_us[i - 1], "us monotonic at %u", i);
    }
    CHECK(nx_shutter_limits_tv16[9] == 207, "1/8000 tv16");
    CHECK(nx_shutter_limits_tv16[7] == 191, "1/4000 tv16");
    CHECK(nx_shutter_limits_tv16[5] == 159, "1/1000 tv16");
}

static void test_stock_contract(void) {
    CHECK(nx_shutter_stock_tv16(0) == 200, "flag 0 -> 0xc8");
    CHECK(nx_shutter_stock_tv16(1) == 208, "flag 1 -> 0xd0");
    CHECK(nx_shutter_stock_tv16(-1) == 208, "negative flag is nonzero");
    CHECK(nx_shutter_stock_tv16(0x1234) == 208, "nonzero flag");
    CHECK(NX_SHUTTER_STOCK_TV16_NORMAL == 0xc8U, "normal 0xc8");
    CHECK(NX_SHUTTER_STOCK_TV16_EXTENDED == 0xd0U, "extended 0xd0");
}

static void test_selection_matrix(void) {
    static const unsigned modes[4] = {0U, 1U, 2U, 0xffffffffU};
    static const int stocks[7] = {0, 94, 159, 191, 200, 208, 250};
    for (unsigned m = 0; m < 4; m++) {
        for (unsigned sel = 0; sel <= 12; sel++) {
            for (unsigned s = 0; s < 7; s++) {
                int stock = stocks[s];
                int expect = stock;
                if (modes[m] == NX_SHUTTER_MODE_CAP && sel >= 1U && sel <= NX_SHUTTER_SELECTION_MAX &&
                    stock > nx_shutter_limits_tv16[sel])
                    expect = nx_shutter_limits_tv16[sel];
                int got = nx_shutter_select_result(stock, sel, modes[m]);
                CHECK(got == expect, "mode=%u sel=%u stock=%d got=%d expect=%d", modes[m], sel, stock, got, expect);
                CHECK(got <= stock, "cap must not speed up shutter: mode=%u sel=%u stock=%d got=%d", modes[m], sel, stock, got);
                if (modes[m] != NX_SHUTTER_MODE_CAP || sel == 0)
                    CHECK(got == stock, "pass-through violated: mode=%u sel=%u stock=%d got=%d", modes[m], sel, stock, got);
            }
        }
    }
}

static struct nx_shutter_config fresh_config(unsigned mode, unsigned selection) {
    struct nx_shutter_config c;
    memset(&c, 0, sizeof c);
    c.abi = NX_SHUTTER_CONFIG_ABI;
    c.size = sizeof c;
    c.lib_base = 0x40000000U;
    c.original_slot = 0x40057300U;
    c.mode = mode;
    c.selection = selection;
    c.max_selection = NX_SHUTTER_SELECTION_MAX;
    return c;
}

static void test_hook_body(void) {
    struct fake_caeinfo f;
    struct nx_shutter_config c;
    int r;
    memset(&f, 0, sizeof f);

    /* selection 6 = 1/2000 (tv16 175): caps both stock 200 and 208. */
    c = fresh_config(NX_SHUTTER_MODE_CAP, 6);
    f.flag = 0;
    r = nx_shutter_hook_body(&c, &f);
    CHECK(r == 175, "sel6 stock200 -> %d", r);
    CHECK(c.call_count == 1 && c.capped_count == 1, "counters %u/%u", c.call_count, c.capped_count);
    CHECK(c.last_stock == 200 && c.last_result == 175 && c.last_selection == 6,
          "last %u/%u/%u", c.last_stock, c.last_result, c.last_selection);
    f.flag = 1;
    r = nx_shutter_hook_body(&c, &f);
    CHECK(r == 175, "sel6 stock208 -> %d", r);
    CHECK(c.call_count == 2 && c.capped_count == 2, "counters %u/%u", c.call_count, c.capped_count);
    CHECK(c.last_stock == 208 && c.last_result == 175 && c.last_selection == 6,
          "last %u/%u/%u", c.last_stock, c.last_result, c.last_selection);

    /* selection 9 = 1/8000 (tv16 207): stock 200 stays 200, stock 208 -> 207. */
    c = fresh_config(NX_SHUTTER_MODE_CAP, 9);
    f.flag = 0;
    r = nx_shutter_hook_body(&c, &f);
    CHECK(r == 200, "sel9 stock200 -> %d", r);
    CHECK(c.call_count == 1 && c.capped_count == 0, "sel9 stock200 counters %u/%u", c.call_count, c.capped_count);
    CHECK(c.last_result == 200 && c.last_selection == 9, "sel9 last");
    f.flag = 1;
    r = nx_shutter_hook_body(&c, &f);
    CHECK(r == 207, "sel9 stock208 -> %d", r);
    CHECK(c.call_count == 2 && c.capped_count == 1, "sel9 stock208 counters %u/%u", c.call_count, c.capped_count);
    CHECK(c.last_stock == 208 && c.last_result == 207, "sel9 last");

    /* selection 8 = 1/6000 (tv16 200): stock 208 -> 200. */
    c = fresh_config(NX_SHUTTER_MODE_CAP, 8);
    f.flag = 1;
    r = nx_shutter_hook_body(&c, &f);
    CHECK(r == 200, "sel8 stock208 -> %d", r);
    CHECK(c.capped_count == 1, "sel8 capped");

    /* selection 0: hook installed, pass-through; counters still advance. */
    c = fresh_config(NX_SHUTTER_MODE_CAP, 0);
    f.flag = 1;
    r = nx_shutter_hook_body(&c, &f);
    CHECK(r == 208, "sel0 passthrough -> %d", r);
    CHECK(c.call_count == 1 && c.capped_count == 0 && c.last_stock == 208 &&
          c.last_result == 208 && c.last_selection == 0, "sel0 counters/state");
    f.flag = 0;
    r = nx_shutter_hook_body(&c, &f);
    CHECK(r == 200 && c.call_count == 2 && c.capped_count == 0, "sel0 second call");

    /* out-of-range selection: pass-through, effective selection reported 0. */
    c = fresh_config(NX_SHUTTER_MODE_CAP, 10);
    f.flag = 1;
    r = nx_shutter_hook_body(&c, &f);
    CHECK(r == 208 && c.capped_count == 0 && c.last_selection == 0, "sel10 invalid -> %d", r);
    c = fresh_config(NX_SHUTTER_MODE_CAP, 0xffffffffU);
    r = nx_shutter_hook_body(&c, &f);
    CHECK(r == 208 && c.capped_count == 0 && c.last_selection == 0, "sel UINT_MAX invalid -> %d", r);

    /* mode != 1 disarms the cap (used by loader restore/rewrite). */
    c = fresh_config(NX_SHUTTER_MODE_PASSTHROUGH, 6);
    f.flag = 0;
    r = nx_shutter_hook_body(&c, &f);
    CHECK(r == 200 && c.capped_count == 0 && c.last_selection == 0, "mode0 -> %d", r);
    c = fresh_config(2U, 6);
    f.flag = 1;
    r = nx_shutter_hook_body(&c, &f);
    CHECK(r == 208 && c.capped_count == 0 && c.last_selection == 0, "mode2 -> %d", r);

    /* malformed config: stock returned, counters untouched. */
    c = fresh_config(NX_SHUTTER_MODE_CAP, 6);
    c.abi = 0;
    f.flag = 0;
    r = nx_shutter_hook_body(&c, &f);
    CHECK(r == 200 && c.call_count == 0 && c.capped_count == 0, "bad abi -> %d", r);
    c = fresh_config(NX_SHUTTER_MODE_CAP, 6);
    c.size = 4;
    f.flag = 1;
    r = nx_shutter_hook_body(&c, &f);
    CHECK(r == 208 && c.call_count == 0 && c.capped_count == 0, "bad size -> %d", r);

    /* NULL self is a defensive path (stock would fault): behaves as flag 0. */
    c = fresh_config(NX_SHUTTER_MODE_CAP, 6);
    r = nx_shutter_hook_body(&c, NULL);
    CHECK(r == 175 && c.last_stock == 200 && c.last_result == 175 && c.call_count == 1,
          "null self sel6 -> %d", r);
    c = fresh_config(NX_SHUTTER_MODE_CAP, 0);
    r = nx_shutter_hook_body(&c, NULL);
    CHECK(r == 200 && c.last_stock == 200 && c.capped_count == 0, "null self sel0 -> %d", r);
}

static struct shutter_blob_header base_header(unsigned blob_size) {
    struct shutter_blob_header h;
    memset(&h, 0, sizeof h);
    h.magic = SHUTTER_BLOB_MAGIC;
    h.abi = SHUTTER_BLOB_ABI;
    h.blob_size = blob_size;
    h.code_size = 4096U;
    h.data_offset = 4096U;
    h.data_size = blob_size - 4096U;
    h.entry = 64U;
    h.config_offset = 4096U;
    h.config_size = sizeof(struct nx_shutter_config);
    h.build_tag = 0x12345678U;
    return h;
}

static void test_blob_header_validation(void) {
    const unsigned tag = 0x12345678U;
    struct shutter_blob_header h = base_header(8192U);
    CHECK(shutter_blob_header_valid(&h, 8192U, tag), "valid header rejected");
    CHECK(!shutter_blob_header_valid(NULL, 8192U, tag), "NULL header accepted");

    h = base_header(8192U); h.magic ^= 1U;
    CHECK(!shutter_blob_header_valid(&h, 8192U, tag), "bad magic");
    h = base_header(8192U); h.abi = 2U;
    CHECK(!shutter_blob_header_valid(&h, 8192U, tag), "bad abi");
    h = base_header(8192U); h.build_tag += 1U;
    CHECK(!shutter_blob_header_valid(&h, 8192U, tag), "build tag mismatch");
    h = base_header(8192U);
    CHECK(!shutter_blob_header_valid(&h, 4096U, tag), "file size mismatch");
    h = base_header(8192U); h.data_offset = 0U;
    CHECK(!shutter_blob_header_valid(&h, 8192U, tag), "data_offset below 4096");
    h = base_header(8192U); h.data_offset = 4095U; h.code_size = 4095U;
    CHECK(!shutter_blob_header_valid(&h, 8192U, tag), "data_offset unaligned");
    h = base_header(8192U); h.data_size = 4092U;
    CHECK(!shutter_blob_header_valid(&h, 8192U, tag), "data_size inconsistent");
    h = base_header(8192U); h.data_size = 0U; h.blob_size = 4096U;
    CHECK(!shutter_blob_header_valid(&h, 4096U, tag), "empty data page");
    h = base_header(8192U); h.config_size = 64U;
    CHECK(!shutter_blob_header_valid(&h, 8192U, tag), "bad config size");
    h = base_header(8192U); h.config_offset = 4097U;
    CHECK(!shutter_blob_header_valid(&h, 8192U, tag), "config unaligned");
    h = base_header(8192U); h.config_offset = 8192U - 64U;
    CHECK(!shutter_blob_header_valid(&h, 8192U, tag), "config overruns blob");
    h = base_header(8192U); h.config_offset = 4096U - 4U;
    CHECK(!shutter_blob_header_valid(&h, 8192U, tag), "config before data");
    h = base_header(8192U); h.entry = 60U;
    CHECK(!shutter_blob_header_valid(&h, 8192U, tag), "entry in header");
    h = base_header(8192U); h.entry = 4096U;
    CHECK(!shutter_blob_header_valid(&h, 8192U, tag), "entry at code end");
    h = base_header(8192U); h.entry = 65U;
    CHECK(!shutter_blob_header_valid(&h, 8192U, tag), "entry unaligned");
    for (unsigned i = 0; i < 6; i++) {
        h = base_header(8192U); h.reserved[i] = 1U;
        CHECK(!shutter_blob_header_valid(&h, 8192U, tag), "reserved[%u] nonzero", i);
    }
    h = base_header(16384U);
    CHECK(shutter_blob_header_valid(&h, 16384U, tag), "larger valid header rejected");
}

static void test_loader_contract_helpers(void) {
    const unsigned lib = 0x40000000U, orig = 0x40057300U, entry = 0x60000040U;
    struct nx_shutter_config c = fresh_config(NX_SHUTTER_MODE_CAP, 5);
    CHECK(nx_shutter_config_armed_ok(&c, lib, orig, 5), "armed config rejected");
    CHECK(!nx_shutter_config_armed_ok(NULL, lib, orig, 5), "NULL armed config accepted");
    c = fresh_config(NX_SHUTTER_MODE_CAP, 5); c.abi = 0U;
    CHECK(!nx_shutter_config_armed_ok(&c, lib, orig, 5), "armed bad abi");
    c = fresh_config(NX_SHUTTER_MODE_CAP, 5); c.size = 64U;
    CHECK(!nx_shutter_config_armed_ok(&c, lib, orig, 5), "armed bad size");
    c = fresh_config(NX_SHUTTER_MODE_CAP, 5); c.lib_base++;
    CHECK(!nx_shutter_config_armed_ok(&c, lib, orig, 5), "armed wrong lib_base");
    c = fresh_config(NX_SHUTTER_MODE_CAP, 5); c.original_slot++;
    CHECK(!nx_shutter_config_armed_ok(&c, lib, orig, 5), "armed wrong original_slot");
    c = fresh_config(NX_SHUTTER_MODE_CAP, 5); c.mode = NX_SHUTTER_MODE_PASSTHROUGH;
    CHECK(!nx_shutter_config_armed_ok(&c, lib, orig, 5), "armed wrong mode");
    c = fresh_config(NX_SHUTTER_MODE_CAP, 5); c.selection = 6U;
    CHECK(!nx_shutter_config_armed_ok(&c, lib, orig, 5), "armed selection mismatch");
    c = fresh_config(NX_SHUTTER_MODE_CAP, 5); c.max_selection = 8U;
    CHECK(!nx_shutter_config_armed_ok(&c, lib, orig, 5), "armed wrong max_selection");
    c = fresh_config(NX_SHUTTER_MODE_CAP, 5); c.call_count = 1U;
    CHECK(!nx_shutter_config_armed_ok(&c, lib, orig, 5), "armed nonzero call_count");
    c = fresh_config(NX_SHUTTER_MODE_CAP, 5); c.capped_count = 1U;
    CHECK(!nx_shutter_config_armed_ok(&c, lib, orig, 5), "armed nonzero capped_count");
    c = fresh_config(NX_SHUTTER_MODE_CAP, 0);
    CHECK(nx_shutter_config_armed_ok(&c, lib, orig, 0), "armed sel0 rejected");
    c = fresh_config(NX_SHUTTER_MODE_CAP, 0); c.selection = 1U;
    CHECK(!nx_shutter_config_armed_ok(&c, lib, orig, 0), "armed sel0 with sel1");

    c = fresh_config(NX_SHUTTER_MODE_PASSTHROUGH, 0);
    CHECK(nx_shutter_config_disarmed_ok(&c), "disarmed rejected");
    CHECK(!nx_shutter_config_disarmed_ok(NULL), "NULL disarmed accepted");
    c = fresh_config(NX_SHUTTER_MODE_CAP, 0);
    CHECK(!nx_shutter_config_disarmed_ok(&c), "mode1 accepted as disarmed");
    c = fresh_config(NX_SHUTTER_MODE_PASSTHROUGH, 5);
    CHECK(!nx_shutter_config_disarmed_ok(&c), "mode0 sel5 accepted as disarmed");
    c = fresh_config(NX_SHUTTER_MODE_PASSTHROUGH, 0); c.abi = 2U;
    CHECK(!nx_shutter_config_disarmed_ok(&c), "bad abi disarmed");
    c = fresh_config(NX_SHUTTER_MODE_PASSTHROUGH, 0); c.size = 4U;
    CHECK(!nx_shutter_config_disarmed_ok(&c), "bad size disarmed");

    CHECK(nx_shutter_restore_decision(entry, entry, orig) == NX_SHUTTER_RESTORE_PATCH_BACK, "slot=entry -> patch back");
    CHECK(nx_shutter_restore_decision(orig, entry, orig) == NX_SHUTTER_RESTORE_ALREADY_STOCK, "slot=orig -> already stock");
    CHECK(nx_shutter_restore_decision(0xdeadbeefU, entry, orig) == NX_SHUTTER_RESTORE_UNKNOWN_SLOT, "unknown slot -> refuse");
    CHECK(nx_shutter_restore_decision(entry, entry, entry) == NX_SHUTTER_RESTORE_ALREADY_STOCK,
          "stock word takes precedence when entry==original");
}

static void test_loader_transaction_model(void) {
    /* Models loader apply --select 0 -> apply 5 -> restore, plus refusal paths. */
    const unsigned lib = 0x40000000U;
    unsigned orig = 0x40057300U, slot = orig;
    const unsigned entry = 0x60000040U;
    struct nx_shutter_config cfg = fresh_config(NX_SHUTTER_MODE_CAP, 0);
    cfg.lib_base = lib;
    cfg.original_slot = orig;
    CHECK(nx_shutter_config_armed_ok(&cfg, lib, orig, 0), "phase1 armed sel0");
    slot = entry; /* fresh apply installs hook */
    CHECK(nx_shutter_restore_decision(slot, entry, orig) == NX_SHUTTER_RESTORE_PATCH_BACK, "hooked slot recognized");

    /* existing re-apply: disarm first, then final 8-byte words {mode=1, selection=5}. */
    cfg.mode = NX_SHUTTER_MODE_PASSTHROUGH;
    cfg.selection = 0;
    CHECK(nx_shutter_config_disarmed_ok(&cfg), "rewrite disarm stage");
    cfg.mode = NX_SHUTTER_MODE_CAP;
    cfg.selection = 5;
    CHECK(nx_shutter_config_armed_ok(&cfg, lib, orig, 5), "rewrite armed sel5");

    struct fake_caeinfo f;
    memset(&f, 0, sizeof f);
    f.flag = 0;
    int r = nx_shutter_hook_body(&cfg, &f);
    CHECK(r == 159 && cfg.call_count == 1 && cfg.capped_count == 1 &&
          cfg.last_stock == 200 && cfg.last_result == 159 && cfg.last_selection == 5,
          "phase2 hook cap: r=%d call=%u capped=%u", r, cfg.call_count, cfg.capped_count);

    /* restore: disarm config, then patch the slot back to the saved stock word. */
    cfg.mode = NX_SHUTTER_MODE_PASSTHROUGH;
    cfg.selection = 0;
    CHECK(nx_shutter_config_disarmed_ok(&cfg), "restore disarm stage");
    int d = nx_shutter_restore_decision(slot, entry, orig);
    CHECK(d == NX_SHUTTER_RESTORE_PATCH_BACK, "restore decision");
    if (d == NX_SHUTTER_RESTORE_PATCH_BACK) slot = orig;
    CHECK(slot == orig, "slot restored to stock word");
    CHECK(nx_shutter_restore_decision(slot, entry, orig) == NX_SHUTTER_RESTORE_ALREADY_STOCK,
          "second restore is a no-op");

    /* unknown slot must be refused and left untouched. */
    unsigned unknown = 0x12345678U, before = unknown;
    CHECK(nx_shutter_restore_decision(unknown, entry, orig) == NX_SHUTTER_RESTORE_UNKNOWN_SLOT,
          "unknown slot refused");
    CHECK(unknown == before, "unknown slot not modified");

    /* failed-apply model: an invalid config never arms, hook stays pass-through. */
    cfg = fresh_config(NX_SHUTTER_MODE_CAP, 5);
    cfg.abi = 0U;
    memset(&f, 0, sizeof f);
    f.flag = 1;
    r = nx_shutter_hook_body(&cfg, &f);
    CHECK(r == 208 && cfg.call_count == 0 && cfg.capped_count == 0, "malformed config no-op");
}

int main(void) {
    test_layout();
    test_tables();
    test_stock_contract();
    test_selection_matrix();
    test_hook_body();
    test_blob_header_validation();
    test_loader_contract_helpers();
    test_loader_transaction_model();
    printf("{\"test\":\"shutter_pc_test\",\"checks\":%d,\"failures\":%d,\"result\":\"%s\"}\n",
           checks, fails, fails ? "fail" : "pass");
    return fails ? 1 : 0;
}
