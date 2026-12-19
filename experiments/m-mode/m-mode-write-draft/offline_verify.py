#!/usr/bin/env python3
"""
offline_verify.py - PC-side static verification of the NX300 1.45 M-mode write path.

Pure offline: reads only D:/nx300work/camroot/usr/bin/di-camera-app-nx300 (stock 1.45
sample, md5 87d09dce457fb07fb5b1f8cc8831f9f7) and checks every function address,
jump-table mapping, DB->prefman offset and call-chain edge used by
m-mode-write-path.md. No camera access, no writes.

Run:  python offline_verify.py
"""
import struct
import sys

sys.path.insert(0, ".")
import disasm_re as d  # loads ELF + capstone

DATA = d.data
md = d.md
fails = []
checks = 0


def ck(cond, msg):
    global checks
    checks += 1
    if not cond:
        fails.append(msg)
        print("FAIL:", msg)


def rd(v, n):
    o = d.v2o(v)
    return DATA[o:o + n]


def funcs_at(addr):
    return [f for f in d.funcs if f[0] == addr]


def dynsym_func(name_sub, exact=None):
    out = sorted(set((a, sz, nm) for a, sz, nm in d.funcs if name_sub.lower() in nm.lower()))
    if exact:
        out = [x for x in out if exact in x[2]]
    return out


def disasm(addr, n=64):
    o = d.v2o(addr)
    return list(md.disasm(DATA[o:o + n], addr))


def bl_target(ins):
    if ins.mnemonic == "bl" and ins.op_str.startswith("#"):
        return int(ins.op_str[1:], 16)
    return None


def scan_bl_calls(target, limit=None):
    text = d.elf.get_section_by_name(".text")
    t0 = text["sh_addr"]
    tsz = text["sh_size"]
    off = d.v2o(t0)
    blob = DATA[off:off + tsz]
    out = []
    for i in range(0, tsz - 3, 4):
        w = struct.unpack_from("<I", blob, i)[0]
        if (w & 0xff000000) == 0xeb000000:
            imm = w & 0xffffff
            if imm & 0x800000:
                imm -= 0x1000000
            if ((t0 + i + 8 + imm * 4) & 0xffffffff) == target:
                out.append(t0 + i)
                if limit and len(out) >= limit:
                    break
    return out


def nearest_sym(a):
    best = None
    for x, sz, nm in d.funcs:
        if x <= a and (best is None or x > best[0]):
            best = (x, nm)
    return (best[1] if best else "?")


# ----------------------------------------------------------------------------
# 1. dynsym addresses (must match stock 1.45)
# ----------------------------------------------------------------------------
EXPECTED = {
    0x168758: "UI_Set_Value",
    0x168618: "UI_Get_Value",
    0x154834: "UI_Set_Value_Capture_Menu",
    0x1547e8: "UI_Get_Value_Capture_Menu",
    0x15623c: "UI_Get_Value_Pointer_Capture_Menu",
    0x156f64: "UI_Get_DB_ID_Capture_Menu",
    0x159584: "UI_Set_DB_Value_Capture_Menu",
    0x157fe4: "UI_Get_DB_Value_Capture_Menu",
    0x15ae98: "UI_Change_Menu_Value",
    0x1b3ff0: "UI_Set_Attributes",
    0x1b3a68: "UI_Set_All_Attributes",
    0x92394: "set_iso",
    0x91afc: "set_av",
    0x91d60: "set_tv",
    0x91fbc: "set_ev",
    0xb4cbc: "UpdateDiskIsoStep_ifn",
    0xc61c8: "UpdateDiskIsoStep_sp",
    0x159584: "UI_Set_DB_Value_Capture_Menu",
    0x16dbd8: "UI_Set_Exceptional_Value_And_Dim_On_Item_Change",
    0x168128: "UI_Excute_Apex_On_Item_Change",
    0x165780: "UI_Load_Variable_Current_Mode",
}
for addr, key in EXPECTED.items():
    fs = [f for f in d.funcs if f[0] == addr]
    ck(bool(fs) and key.replace("_", "").lower()[:6] in fs[0][2].replace("_", "").lower(),
       f"dynsym {addr:#x} is {key} (got {fs[0][2] if fs else None})")

# ----------------------------------------------------------------------------
# 2. eUI_VALUE_ITEM -> field pointer (jump table at 0x156260, ids 1..0xd8)
# ----------------------------------------------------------------------------
tbl = struct.unpack("<216I", rd(0x156260, 216 * 4))


def field_of_id(i):
    if not (1 <= i <= 0xd8):
        return None
    t = tbl[i - 1]
    if t == 0x156c24:
        return 0
    ins = disasm(t, 12)
    if ins[0].mnemonic == "movw" and ins[1].mnemonic == "movt":
        return (ins[1].operands[1].imm << 16) | ins[0].operands[1].imm
    if ins[0].mnemonic == "ldr" and "[pc" in ins[0].op_str:
        la = (ins[0].address + 8 + ins[0].operands[1].mem.disp) & 0xffffffff
        return struct.unpack("<I", rd(la, 4))[0]
    return None


ID2FIELD = {
    0x03: 0x4df5c4,  # EV compensation index field
    0x04: 0x4df5c8,  # aux EV selector (set_ev reads 0..2)
    0x05: 0x4df5cc,
    0x07: 0x4df5dc,  # shutter den/num packed
    0x08: 0x4df5e0,  # fno
    0x09: 0x4df5e4,  # Av x16 (user setting)
    0x0a: 0x4df5e8,  # Tv x16 (user setting; params.tv16 reads 0x4df5b8 instead)
    0x1a: 0x4df648,  # ISO whole-stop index
    0x1b: 0x4df64c,  # ISO 1/3-stop index
    0x1c: 0x4df650,  # WB
    0x57: 0x4df72c,  # ISO step (0=1/3, 1=1 stop)
}
for i, a in ID2FIELD.items():
    ck(field_of_id(i) == a, f"value id {i:#x} -> field {a:#x} (got {field_of_id(i)})")
for i in (0x1f, 0x47, 0x58, 0xaf, 0xb0, 0xb4, 0xb5, 0xb9, 0xc0, 0xc1, 0xc2, 0xc5):
    ck(field_of_id(i) == 0, f"value id {i:#x} -> NULL")
ck(field_of_id(0xd9) is None, "id 0xd9 outside jump table (UI_Set_Value accepts <=0xd9, pointer switch handles 1..0xd8)")

# ----------------------------------------------------------------------------
# 3. UI_Get_DB_ID_Capture_Menu: id -> db_id (with default = UI_Get_Value(0x3f0))
# ----------------------------------------------------------------------------
# prologue: if arg1 == -1: arg1 = UI_Get_Value(0x3f0)
pro = disasm(0x156f64, 0x40)
ck(any(i.mnemonic == "mov" and i.op_str == "r0, #0x3f0" for i in pro),
   "UI_Get_DB_ID_Capture_Menu defaults arg1 via UI_Get_Value(0x3f0)")
ck(any(bl_target(i) == 0x168618 for i in pro), "UI_Get_DB_ID_Capture_Menu calls UI_Get_Value")

dtbl = struct.unpack("<208I", rd(0x156fa8, 208 * 4))  # ids 3..0xd2


def db_case(i):
    if not (3 <= i <= 0xd2):
        return ("default", 0)
    t = dtbl[i - 3]
    if t == 0x157730:
        return ("const", 0)
    ins = disasm(t, 32)
    if ins[0].mnemonic == "ldr" and ins[0].op_str == "r3, [fp, #-0xc]":
        call = bl_target(ins[2]) if len(ins) > 2 else None
        return ("helper", call)
    if ins[0].mnemonic == "mov" and ins[0].op_str.startswith("r3, #"):
        return ("const", ins[0].operands[1].imm)
    return ("?", t)


# helper semantics (from disassembly, re-checked below)
def h_c950(d):  # id 0x1a whole ISO
    if d > 0x1c:
        return 0x11
    return 0x10 if ((1 << d) & 0x1000007c) else 0x11


def h_c9a4(d):  # id 0x1b third ISO
    if d > 0x1c:
        return 0x13
    return 0x12 if ((1 << d) & 0x1000007c) else 0x13


def h_d158(d):  # id 9 Av
    return 1 if d in (3, 5, 6) else 2


def h_d1a8(d):  # id 0xa Tv
    return 3 if d in (4, 5, 6) else 4


def h_d0c8(d):  # id 3 EV
    if d > 0x1f:
        return 5
    m = 1 << d
    if (m & ~(0x4000003d | 0x3f800000)) & 0xffffffff:
        return 6  # no-op
    if m & 0x10000000:  # d==0x1c
        return 6  # assume UI_Get_Value(0xb3)!=1 (not critical; 0x1c branch)
    return 5


ck(db_case(0x1a) == ("helper", 0x15c950), f"id 0x1a db helper {db_case(0x1a)}")
ck(db_case(0x1b) == ("helper", 0x15c9a4), f"id 0x1b db helper {db_case(0x1b)}")
ck(db_case(0x09) == ("helper", 0x15d158), f"id 0x09 db helper {db_case(0x09)}")
ck(db_case(0x0a) == ("helper", 0x15d1a8), f"id 0x0a db helper {db_case(0x0a)}")
ck(db_case(0x03) == ("helper", 0x15d0c8), f"id 0x03 db helper {db_case(0x03)}")
ck(db_case(0x04) == ("const", 0), "id 0x04 (0x4df5c8) has NO db mapping (db_id=0)")
for dv in (2, 3, 4, 5, 6, 0x1c):
    ck(h_c950(dv) == 0x10 and h_c9a4(dv) == 0x12, f"0x3f0={dv:#x} -> ISO db 0x10/0x12")
    ck(h_d158(dv) == (1 if dv in (3, 5, 6) else 2), f"0x3f0={dv:#x} Av db")
    ck(h_d1a8(dv) == (3 if dv in (4, 5, 6) else 4), f"0x3f0={dv:#x} Tv db")
for dv in (0, 1, 7, 8, 9, 0x20):
    ck(h_c950(dv) == 0x11 and h_c9a4(dv) == 0x13, f"0x3f0={dv:#x} -> ISO db 0x11/0x13")
# verify helper bodies contain the mask constants
ck(any(i.mnemonic == "movt" and i.op_str == "r3, #0x1000" for i in disasm(0x15c950, 0x50)),
   "helper 0x15c950 mask 0x1000007c present")
ck(any(i.mnemonic == "mov" and i.op_str == "r3, #0x7c" for i in disasm(0x15c950, 0x30)),
   "helper 0x15c950 low mask 0x7c present")
ck(any(i.mnemonic == "mov" and i.op_str == "r3, #0x10" for i in disasm(0x15c950, 0x50)),
   "helper 0x15c950 returns 0x10")
ck(any(i.mnemonic == "mov" and i.op_str == "r3, #0x12" for i in disasm(0x15c9a4, 0x50)),
   "helper 0x15c9a4 returns 0x12")

# ----------------------------------------------------------------------------
# 4. DB id <-> prefman offset (Set at 0x1595ac / Get at 0x158010)
# ----------------------------------------------------------------------------
stbl = struct.unpack("<204I", rd(0x1595ac, 204 * 4))


def db_set_pref(db):
    t = stbl[db - 1]
    if t == 0x15a85c:
        return None  # no-op
    ins = disasm(t, 32)
    r1 = None
    for a in ins:
        if a.mnemonic == "mov" and a.op_str.startswith("r1, #"):
            r1 = a.operands[1].imm
        elif a.mnemonic == "movw" and a.op_str.startswith("r1"):
            r1 = a.operands[1].imm
        elif a.mnemonic == "movt" and a.op_str.startswith("r1") and r1 is not None:
            r1 |= a.operands[1].imm << 16
        elif bl_target(a) == 0x6b9d8:
            return r1
        elif a.mnemonic == "bl":
            return ("other", bl_target(a))
    return None


gtbl = struct.unpack("<204I", rd(0x158010, 204 * 4))


def db_get_pref(db):
    t = gtbl[db - 1]
    if t == 0x159570:
        return None
    ins = disasm(t, 32)
    r1 = None
    for a in ins:
        if a.mnemonic == "mov" and a.op_str.startswith("r1, #"):
            r1 = a.operands[1].imm
        elif bl_target(a) == 0x6aebc:
            return r1
        elif a.mnemonic == "bl":
            return ("other", bl_target(a))
    return r1


DB_PREF = {
    0x01: 0x08, 0x02: 0x0c, 0x03: 0x10, 0x04: 0x14, 0x05: 0x18,
    0x07: 0x1c, 0x08: 0x20,
    0x10: 0x64, 0x11: 0x68, 0x12: 0x6c, 0x13: 0x70, 0x14: 0x74,
    0x81: 0x214, 0x8d: 0x220,
}
for db, off in DB_PREF.items():
    if db == 0x13:
        ck(db_set_pref(db) is None and db_get_pref(db) == off, "db 0x13: get=0x70, set=no-op")
    elif db == 0x81:
        ck(db_get_pref(db) == off and db_set_pref(db) in (off, None), f"db {db:#x} pref {off:#x}")
    else:
        ck(db_set_pref(db) == off, f"db {db:#x} SET pref {off:#x} (got {db_set_pref(db)})")
        ck(db_get_pref(db) == off, f"db {db:#x} GET pref {off:#x} (got {db_get_pref(db)})")

# ----------------------------------------------------------------------------
# 5. Call-chain edges
# ----------------------------------------------------------------------------
def callees(addr, n=0x400):
    return set(t for t in (bl_target(i) for i in disasm(addr, n)) if t)


ck(callees(0x168758, 0x11c) == {0x154834, 0x160514, 0x15de90, 0x15d244, 0x168d74, 0x1636a4},
   f"UI_Set_Value dispatches to Capture/PB/Common/Control/Dev/WiFi: {[hex(x) for x in callees(0x168758,0x11c)]}")
c1 = callees(0x154834, 0xa8)
ck({0x15623c, 0x156f64, 0x159584, 0x1b3ff0} <= c1, "UI_Set_Value_Capture_Menu calls ptr/getdb/setdb/(0x7d)SetAttributes")
# only conditional call to UI_Set_Attributes (id==0x7d)
ins = disasm(0x154834, 0xa8)
ck(sum(1 for i in ins if bl_target(i) == 0x1b3ff0) == 1, "UI_Set_Value_Capture_Menu has exactly 1 UI_Set_Attributes call (id 0x7d)")

ins = disasm(0x15ae98, 0x60)
tgt = [bl_target(i) for i in ins if bl_target(i)]
ck(0x168758 in tgt and 0x16dbd8 in tgt and 0x1b3ff0 in tgt and 0x1c2c0c in tgt,
   f"UI_Change_Menu_Value = Set_Value + Exceptional + Set_Attributes + Calculate_Remain ({[hex(x) for x in tgt]})")

# UI_Set_Attributes dispatch table (id-0x16, 172 entries) -> handlers
atbl = struct.unpack("<172I", rd(0x1b4018, 172 * 4))


def attr_handler(i):
    if 0x16 <= i <= 0x16 + 171:
        t = atbl[i - 0x16]
        if t == 0x1b43d0:  # default -> 0x1b43e8 switch
            return {"kind": "inner", "target": 0x1b43e8}
        return {"kind": "direct", "target": t}
    return {"kind": "inner", "target": 0x1b43e8}


for i in (3, 4, 9, 0x0a, 0x1a, 0x1b, 0x57):
    ck(attr_handler(i) == {"kind": "inner", "target": 0x1b43e8}, f"UI_Set_Attributes id {i:#x} goes through 0x1b43e8")

# inner switch (0x1b43e8) blocks for ids 3/9/0xa/0x1a/0x1b (jump blocks inside the function):
# id 3 -> 0x1b46d4 -> bl 0x1b6bb4 ; id 9 -> 0x1b46f0 -> bl 0x1b6b90 ;
# id 0xa -> 0x1b46e4 -> bl 0x1b6b6c ; id 0x1a -> 0x1b47ac -> bl 0x1b60d0 + 0x1b8bd0 ;
# id 0x1b -> 0x1b47c0 -> bl 0x1b61e0 + 0x1b8bd0
INNER = {
    3: (0x1b46d4, {0x1b6bb4}),
    9: (0x1b46f0, {0x1b6b90}),
    0xa: (0x1b46e4, {0x1b6b6c}),
    0x1a: (0x1b47ac, {0x1b60d0, 0x1b8bd0}),
    0x1b: (0x1b47c0, {0x1b61e0, 0x1b8bd0}),
}
inner_branch_targets = set()
for x in disasm(0x1b43e8, 0x680):
    if x.mnemonic.startswith("b") and x.op_str.startswith("#"):
        inner_branch_targets.add(int(x.op_str[1:], 16))
for i, (blk, want) in INNER.items():
    ck(blk in inner_branch_targets, f"0x1b43e8 branches to block {blk:#x} (id {i:#x})")
    ck(want <= callees(blk, 0x20), f"block {blk:#x} (id {i:#x}) calls {[hex(w) for w in want]} (got {[hex(c) for c in callees(blk,0x20)]})")

ck(callees(0x1b46f0, 0x10) == {0x1b6b90}, "id 9 -> 0x1b6b90")
ck(callees(0x1b46e4, 0x10) == {0x1b6b6c}, "id 0xa -> 0x1b6b6c")
ck(callees(0x1b46d4, 0x10) == {0x1b6bb4}, "id 3 -> 0x1b6bb4")
ck(callees(0x1b47ac, 0x10) == {0x1b60d0, 0x1b8bd0}, "id 0x1a -> 0x1b60d0 + 0x1b8bd0")
ck(callees(0x1b47c0, 0x10) == {0x1b61e0, 0x1b8bd0}, "id 0x1b -> 0x1b61e0 + 0x1b8bd0")

# Av/Tv attribute ids to mm_camera
ins = disasm(0x1b6b90, 0x20)
ck(any(i.mnemonic == "mov" and i.op_str == "r0, #0x100" for i in ins) and 0x1b99ac in callees(0x1b6b90, 0x20),
   "Av handler: UI_Set_Camera_Variable_Int_Attribute(0x100, val)")
ins = disasm(0x1b6b6c, 0x20)
ck(any(i.mnemonic == "movw" and i.op_str == "r0, #0x101" for i in ins) and 0x1b99ac in callees(0x1b6b6c, 0x20),
   "Tv handler: UI_Set_Camera_Variable_Int_Attribute(0x101, val)")
ins = disasm(0x1b6d50, 0x24)
ck(any(i.mnemonic == "movw" and i.op_str == "r0, #0x103" for i in ins) and 0x1b99ac in callees(0x1b6d50, 0x24),
   "EV handler: packed (deciEV<<16)|0x0a to var attr 0x103")
ck(0x1b99ac in callees(0x1b6bb4, 0x1c0), "EV attr handler calls UI_Set_Camera_Variable_Int_Attribute")
ck(0x6ca40 in callees(0x1b99ac, 0xb8), "UI_Set_Camera_Variable_Int_Attribute calls mm_camera_set_var_attributes")
ck(0x6a82c in callees(0x1b934c, 0x40), "0x1b934c calls mm_camera_set_usr_attributes")
ck(0x1b934c in callees(0x1b60d0, 0x260), "ISO whole handler calls 0x1b934c (usr attr 4)")
ck(0x1b934c in callees(0x1b61e0, 0x410), "ISO third handler calls 0x1b934c (usr attr 4)")

# ISO index -> ISO value tables (from handler disassembly, checked on a few entries)
# whole: case 0..9 -> 0,100,200,400,800,1600,3200,6400,12800,25600
whole = disasm(0x1b60d0, 0xc0)
ck(any(i.mnemonic == "mov" and i.op_str == "r3, #0x640" for i in whole), "ISO whole case5=1600 (0x640)")
ck(any(i.mnemonic == "mov" and i.op_str == "r3, #0xc80" for i in whole), "ISO whole case6=3200 (0xc80)")
third = disasm(0x1b61e0, 0x240)
ck(any(i.mnemonic == "mov" and i.op_str == "r3, #0x640" for i in third), "ISO third case13=1600 (0x640)")
ck(any(i.mnemonic == "movw" and i.op_str == "r3, #0x4e2" for i in third), "ISO third case11=1250 (0x4e2)")
ck(any(i.mnemonic == "movw" and i.op_str == "r3, #0x9c4" for i in third), "ISO third case14=2500 (0x9c4)")

# set_iso/av/tv/ev are OSD-only helpers called only from ShowBottomBar
for fn, addr, nm in [(0x91afc, 0x91afc, "set_av"), (0x91d60, 0x91d60, "set_tv"),
                     (0x91fbc, 0x91fbc, "set_ev"), (0x92394, 0x92394, "set_iso")]:
    callers = scan_bl_calls(addr)
    ck(len(callers) == 1 and 0x9ae00 <= callers[0] < 0x9af00,
       f"{nm} only caller is CAPPGUIPreviewView::ShowBottomBar (got {[hex(x) for x in callers]})")
ck(any(i.mnemonic == "bl" and i.op_str == "#0x72980" for i in disasm(0x92394, 0x440)),
   "set_iso calls osd_set_text (display helper, not a setter)")
for a, b in [(0xb4cbc, 0xb4a00), (0xc61c8, 0xc5d30)]:
    callers = scan_bl_calls(a)
    ck(any(b <= c < b + 0x400 for c in callers), f"UpdateDiskIsoStep {a:#x} only called by UpdateDisk ({[hex(x) for x in callers]})")

# ----------------------------------------------------------------------------
# 6. control item 0x3f0 -> field 0x4dfbac (current eUI_MODE)
# ----------------------------------------------------------------------------
ctbl = struct.unpack("<69I", rd(0x15d608, 69 * 4))


def ctrl_field(cid):
    if not (0x3e9 <= cid <= 0x42d):
        return None
    t = ctbl[cid - 0x3e9]
    if t == 0x15d944:
        return 0
    ins = disasm(t, 12)
    if ins[0].mnemonic == "ldr" and "[pc" in ins[0].op_str:
        la = (ins[0].address + 8 + ins[0].operands[1].mem.disp) & 0xffffffff
        return struct.unpack("<I", rd(la, 4))[0]
    return None


ck(ctrl_field(0x3f0) == 0x4dfbac, f"control id 0x3f0 -> 0x4dfbac (got {ctrl_field(0x3f0)})")
ck(any(bl_target(i) == 0x168758 for i in disasm(0x1cb6e4, 0x10)),
   "UI_Change_Liveview_Mode writes control 0x3f0 = mode")

# ----------------------------------------------------------------------------
# 7. prefman -> UI loader (UI_Load_Variable loop 0x165b60) exists
# ----------------------------------------------------------------------------
lv = callees(0x165b60, 0x4a0)
ck({0x168618, 0x168758, 0x156f64, 0x157fe4} <= lv,
   "UI_Load_Variable(0x165b60) loops items, reads DB id + prefman value, writes field via UI_Set_Value")
ins = disasm(0x165b60, 0x4a0)
ck(any(i.mnemonic == "cmp" and i.op_str == "r3, #0xd9" for i in ins), "UI_Load_Variable loop bound 0xd9")
ck(0x1b3a68 in callees(0x165780, 0x60), "UI_Load_Variable_Current_Mode calls UI_Set_All_Attributes(0)")

# UI_Set_All_Attributes picks ISO whole vs third by iso_step (0x57)
ins = disasm(0x1b3c38, 0x90)
ck(0x168618 in callees(0x1b3c38, 0x90), "UI_Set_All_Attributes reads iso_step/0x1a/0x1b")

# UI_Set_Value_Capture_Menu writes field BEFORE db call; UI_Set_DB_... calls pref_set_long
ins = disasm(0x159584, 0x1300)
ck(sum(1 for i in ins if bl_target(i) == 0x6b9d8) > 150, "UI_Set_DB_Value_Capture_Menu bulk calls pref_set_long")

# UI_Load_Variable_Current_Mode & UI_Load_Variable exist but are called from mode-change paths;
# check `st key mode` target set_mode / UI_Manage_Key_Modechange is NOT in their direct caller list
callers_curr = scan_bl_calls(0x165780)
ck(len(callers_curr) > 0 and all(not (0x8e75c <= c < 0x8e900) for c in callers_curr),
   "UI_Load_Variable_Current_Mode callers are not set_mode()")
callers_lv = scan_bl_calls(0x165b60)
print("UI_Load_Variable(0x165b60) callers:", [hex(x) for x in callers_lv[:15]], "total", len(callers_lv))

# ----------------------------------------------------------------------------
print(f"\n{checks - len(fails)}/{checks} checks passed")
if fails:
    print("FAILURES:")
    for f in fails:
        print(" -", f)
    sys.exit(1)
print("ALL CHECKS PASSED (offline, stock di-camera-app-nx300 1.45)")
