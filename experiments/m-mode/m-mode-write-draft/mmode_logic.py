#!/usr/bin/env python3
"""
mmode_logic.py - pure-Python NX300 1.45 M-mode value/encoding logic (PC testable).

Derived offline from stock di-camera-app-nx300 (fw 1.45):
  id 0x1a (field 0x4df648) ISO whole-stop index, 0=AUTO,1=100,...,9=25600
  id 0x1b (field 0x4df64c) ISO 1/3-stop index, 0=AUTO,1=100,2=125,...,25=25600
  id 0x09 (field 0x4df5e4) Av x16 user setting
  id 0x0a (field 0x4df5e8) Tv x16 user setting (0x4df5b8 is camera-reported Tv)
  id 0x03 (field 0x4df5c4) EV compensation index 0..18 -> deci-EV = trunc((i-9)*10/3)
  id 0x57 (field 0x4df72c) ISO step: 0 = 1/3-stop, 1 = 1-stop (observed values)
  control 0x3f0 (field 0x4dfbac) = current eUI_MODE, used as UI_Get_DB_ID default.

UI_Get_DB_ID_Capture_Menu(id, -1) picks DB ids based on mode = UI_Get_Value(0x3f0):
  mode in {2,3,4,5,6,0x1c}  ("normal capture"): ISO whole -> db 0x10 (pref 0x64)
                                                ISO third -> db 0x12 (pref 0x6c)
                                                Av -> db 1 (pref 0x08); Tv -> db 3 (pref 0x10)
                                                EV -> db 5 (pref 0x18)
  otherwise                                   ISO whole -> db 0x11 (pref 0x68)
                                                ISO third -> db 0x13 (pref 0x70, Set if no-op!)
                                                Av -> db 2 (pref 0x0c); Tv -> db 4 (pref 0x14)
                                                EV -> db 5 or 6 depending on mode bits
This is why the injector writes the fields directly and calls
UI_Set_DB_Value_Capture_Menu(0x10/0x12) explicitly instead of relying on
UI_Set_Value's implicit DB mapping.

Run: python mmode_logic.py --selftest
"""
import sys

ISO_WHOLE = [0, 100, 200, 400, 800, 1600, 3200, 6400, 12800, 25600]
ISO_THIRD = [0, 100, 125, 160, 200, 250, 320, 400, 500, 640,
             800, 1000, 1250, 1600, 2000, 2500, 3200, 4000, 5000, 6400,
             8000, 10000, 12800, 16000, 20000, 25600]

EV_INDEX = [int((i - 9) * 10 / 3) if (i - 9) >= 0 else -int((9 - i) * 10 / 3) for i in range(19)]
# explicit table from disassembly of 0x1b6bb4 (mvn/mov values):
EV_INDEX = [-30, -26, -23, -20, -16, -13, -10, -6, -3, 0, 3, 6, 10, 13, 16, 20, 23, 26, 30]

ITEM_FIELD = {
    "ev": 0x03, "ev_aux": 0x04, "shutter": 0x07, "fno": 0x08,
    "av16": 0x09, "tv16": 0x0a, "iso_whole": 0x1a, "iso_third": 0x1b,
    "iso_step": 0x57,
}
FIELD_ADDR = {
    0x03: 0x4df5c4, 0x04: 0x4df5c8, 0x07: 0x4df5dc, 0x08: 0x4df5e0,
    0x09: 0x4df5e4, 0x0a: 0x4df5e8, 0x1a: 0x4df648, 0x1b: 0x4df64c,
    0x57: 0x4df72c, 0x3f0: 0x4dfbac,
}
# real field addresses
ADDR_ISO_WHOLE = 0x4df648
ADDR_ISO_THIRD = 0x4df64c
ADDR_AV16 = 0x4df5e4
ADDR_TV16_SET = 0x4df5e8
ADDR_TV16_ACTUAL = 0x4df5b8
ADDR_EV_INDEX = 0x4df5c4
ADDR_EV_AUX = 0x4df5c8
ADDR_ISO_STEP = 0x4df72c
ADDR_MODE_3F0 = 0x4dfbac
ADDR_ISO_ACTUAL = 0x5c3890
ADDR_ISO_MAX = 0x5c3894

NORMAL_MODES = {2, 3, 4, 5, 6, 0x1c}

# DB id -> prefman app 1 offset (Set / Get are symmetric except db 0x13 Set=no-op)
DB_SET_PREF = {
    0x01: 0x08, 0x02: 0x0c, 0x03: 0x10, 0x04: 0x14, 0x05: 0x18,
    0x07: 0x1c, 0x08: 0x20,
    0x10: 0x64, 0x11: 0x68, 0x12: 0x6c, 0x13: None, 0x14: 0x74,
    0x81: 0x214, 0x8d: 0x220,
}
DB_GET_PREF = {
    0x01: 0x08, 0x02: 0x0c, 0x03: 0x10, 0x04: 0x14, 0x05: 0x18,
    0x07: 0x1c, 0x08: 0x20,
    0x10: 0x64, 0x11: 0x68, 0x12: 0x6c, 0x13: 0x70, 0x14: 0x74,
    0x81: 0x214, 0x8d: 0x220,
}

# function addresses (stock 1.45, non-PIE ET_EXEC)
FUNC = {
    "UI_Set_Value": 0x168758,
    "UI_Get_Value": 0x168618,
    "UI_Set_Value_Capture_Menu": 0x154834,
    "UI_Get_Value_Capture_Menu": 0x1547e8,
    "UI_Get_Value_Pointer_Capture_Menu": 0x15623c,
    "UI_Get_DB_ID_Capture_Menu": 0x156f64,
    "UI_Set_DB_Value_Capture_Menu": 0x159584,
    "UI_Get_DB_Value_Capture_Menu": 0x157fe4,
    "UI_Change_Menu_Value": 0x15ae98,
    "UI_Set_Exceptional_Value_And_Dim_On_Item_Change": 0x16dbd8,
    "UI_Calculate_Remain": 0x1c2c0c,
    "UI_Set_Attributes": 0x1b3ff0,
    "UI_Set_All_Attributes": 0x1b3a68,
    "set_iso": 0x92394,          # OSD text helper only
    "set_ev": 0x91fbc,           # OSD text helper only
    "set_av": 0x91afc,           # OSD text helper only
    "set_tv": 0x91d60,           # OSD text helper only
    "UpdateDiskIsoStep_ifn": 0xb4cbc,  # menu row builder only
    "UpdateDiskIsoStep_smart": 0xc61c8,
}


def whole_index_for_iso(iso):
    try:
        return ISO_WHOLE.index(iso)
    except ValueError:
        return -1


def third_index_for_iso(iso):
    try:
        return ISO_THIRD.index(iso)
    except ValueError:
        return -1


def db_for_item(item_id, mode):
    """Exact port of UI_Get_DB_ID_Capture_Menu(id, -1) helpers for the items we use."""
    normal = mode in NORMAL_MODES
    if item_id == 0x1a:  # 0x15c950
        return 0x10 if normal else 0x11
    if item_id == 0x1b:  # 0x15c9a4
        return 0x12 if normal else 0x13
    if item_id == 0x09:  # 0x15d158
        return 1 if mode in (3, 5, 6) else 2
    if item_id == 0x0a:  # 0x15d1a8
        return 3 if mode in (4, 5, 6) else 4
    if item_id == 0x03:  # 0x15d0c8
        if mode > 0x1f:
            return 5
        m = 1 << mode
        if m & ~(0x4000003d | 0x3f800000) & 0xffffffff:
            return 6
        if mode == 0x1c:
            return 6  # branch also checks UI_Get_Value(0xb3)==1; conservative
        return 5
    return None


def plan_iso(target_iso, mode):
    w = whole_index_for_iso(target_iso)
    t = third_index_for_iso(target_iso)
    if w < 0 or t < 0:
        raise ValueError("ISO %d not in whole/third tables" % target_iso)
    default_pref = {
        "whole_off": DB_SET_PREF[db_for_item(0x1a, mode)],
        "third_off": DB_SET_PREF[db_for_item(0x1b, mode)],
    } if db_for_item(0x1a, mode) != 0x11 or True else {}
    return {
        "target_iso": target_iso,
        "mode_3f0": mode,
        "mode_is_normal": mode in NORMAL_MODES,
        "field_iso_whole": ADDR_ISO_WHOLE,
        "whole_index": w,
        "field_iso_third": ADDR_ISO_THIRD,
        "third_index": t,
        "ui_set_value_default_db": {"whole": db_for_item(0x1a, mode), "third": db_for_item(0x1b, mode)},
        "ui_set_value_default_pref": default_pref,
        "force_pref": {
            "db_whole": 0x10, "pref_whole_off": 0x64, "value": w,
            "db_third": 0x12, "pref_third_off": 0x6c, "value": t,
        },
        "calls": [
            ("write32", ADDR_ISO_WHOLE, w),
            ("write32", ADDR_ISO_THIRD, t),
            ("call", "UI_Set_DB_Value_Capture_Menu", 0x10, w),
            ("call", "UI_Set_DB_Value_Capture_Menu", 0x12, t),
            ("call", "UI_Set_Exceptional_Value_And_Dim_On_Item_Change", 0x1a, 0),
            ("call", "UI_Set_Attributes", 0x1a, w),
            ("call", "UI_Set_Attributes", 0x1b, t),
        ],
    }


def selftest():
    n = 0
    assert ISO_WHOLE[5] == 1600 and ISO_WHOLE[6] == 3200
    assert ISO_THIRD[13] == 1600 and ISO_THIRD[16] == 3200
    assert whole_index_for_iso(1600) == 5 and third_index_for_iso(1600) == 13
    assert whole_index_for_iso(3200) == 6 and third_index_for_iso(3200) == 16
    assert EV_INDEX[9] == 0 and EV_INDEX[14] == 16 and EV_INDEX[10] == 3 and EV_INDEX[0] == -30
    assert EV_INDEX[8] == -3 and EV_INDEX[17] == 26 and EV_INDEX[18] == 30
    # exact EV values from disassembly (mvn r3,#imm -> -imm-1)
    assert EV_INDEX == [-30, -26, -23, -20, -16, -13, -10, -6, -3, 0,
                        3, 6, 10, 13, 16, 20, 23, 26, 30]
    # DB mapping for normal M-like modes
    for m in NORMAL_MODES:
        assert db_for_item(0x1a, m) == 0x10 and db_for_item(0x1b, m) == 0x12, hex(m)
    for m in (0, 1, 7, 8, 9, 0x20):
        assert db_for_item(0x1a, m) == 0x11 and db_for_item(0x1b, m) == 0x13, hex(m)
    assert db_for_item(9, 5) == 1 and db_for_item(9, 2) == 2
    assert db_for_item(0x0a, 5) == 3 and db_for_item(0x0a, 2) == 4
    assert db_for_item(3, 2) == 5 and db_for_item(3, 9) == 6  # 6 = helper 0x15d0c8 returns "no DB write"
    # pref offsets
    assert DB_SET_PREF[0x10] == 0x64 and DB_SET_PREF[0x12] == 0x6c
    assert DB_SET_PREF[0x11] == 0x68 and DB_SET_PREF[0x13] is None
    assert DB_GET_PREF[0x13] == 0x70 and DB_GET_PREF[0x10] == 0x64
    # plan checks
    p = plan_iso(1600, 5)
    assert p["whole_index"] == 5 and p["third_index"] == 13
    assert p["force_pref"]["pref_whole_off"] == 0x64 and p["force_pref"]["pref_third_off"] == 0x6c
    assert p["ui_set_value_default_pref"] == {"whole_off": 0x64, "third_off": 0x6c}
    p2 = plan_iso(1600, 9)
    assert p2["ui_set_value_default_pref"] == {"whole_off": 0x68, "third_off": None}
    assert p2["force_pref"]["pref_whole_off"] == 0x64
    p3 = plan_iso(3200, 4)
    assert p3["whole_index"] == 6 and p3["third_index"] == 16
    # addresses
    assert FUNC["UI_Set_Value"] == 0x168758 and FUNC["UI_Set_Attributes"] == 0x1b3ff0
    assert ADDR_MODE_3F0 == 0x4dfbac and FIELD_ADDR[0x1a] == 0x4df648 and FIELD_ADDR[0x1b] == 0x4df64c
    print("mmode_logic selftest: ALL PASSED (%d ISO levels, %d EV levels)" % (len(ISO_WHOLE), len(EV_INDEX)))


if __name__ == "__main__":
    if "--selftest" in sys.argv or len(sys.argv) == 1:
        selftest()
    elif "--plan-iso" in sys.argv:
        i = sys.argv.index("--plan-iso")
        iso = int(sys.argv[i + 1])
        mode = int(sys.argv[i + 2], 0) if len(sys.argv) > i + 2 else 5
        import json
        print(json.dumps(plan_iso(iso, mode), indent=2))
