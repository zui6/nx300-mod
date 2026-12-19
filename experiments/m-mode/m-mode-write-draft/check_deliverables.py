#!/usr/bin/env python3
"""
check_deliverables.py - PC-side consistency checks for the M-mode draft tools.

Checks that hardcoded constants in mmode_probe.c / mmode_inject.c / mmode_logic.py
match the stock 1.45 binary (via disasm_re/offline_verify facts) and that the
C drafts contain no forbidden camera-mutating commands (prefman save, st key,
prefman.sh). Does not touch any camera or network.
"""
import re
import sys

sys.path.insert(0, ".")
import disasm_re as d

fails = []


def ck(c, m):
    if not c:
        fails.append(m)
        print("FAIL:", m)


def read(fn):
    return open(fn, encoding="utf-8").read()


inj = read("mmode_inject.c")
prb = read("mmode_probe.c")
log = read("mmode_logic.py")

# 1) function addresses used by mmode_inject.c must exist in dynsym with right symbol
checks = [
    ("FUNC_UI_SET_DB_CAPTURE", 0x159584, "UI_Set_DB_Value_Capture_Menu"),
    ("FUNC_UI_SET_ATTR", 0x1b3ff0, "UI_Set_Attributes"),
    ("FUNC_UI_SET_EXCEPT", 0x16dbd8, "UI_Set_Exceptional_Value_And_Dim_On_Item_Change"),
]
syms = {a: nm for a, sz, nm in d.funcs}
for macro, addr, nm in checks:
    m = re.search(r"#define\s+%s\s+0x([0-9a-fA-F]+)UL" % macro, inj)
    ck(bool(m) and int(m.group(1), 16) == addr, f"inject {macro} == {addr:#x}")
    ck(addr in syms and nm in syms[addr], f"dynsym {addr:#x} is {nm}")

# 2) field addresses
for macro, addr in [("ADDR_FIELD_ISO_WHOLE", 0x4df648), ("ADDR_FIELD_ISO_THIRD", 0x4df64c),
                    ("ADDR_ISO_ACTUAL", 0x5c3890), ("ADDR_ISO_MAX", 0x5c3894),
                    ("ADDR_MODE_3F0", 0x4dfbac), ("ADDR_ISO_STEP", 0x4df72c),
                    ("ADDR_EV_INDEX", 0x4df5c4), ("ADDR_AV16", 0x4df5e4),
                    ("ADDR_TV16_USER", 0x4df5e8), ("ADDR_TV16_ACTUAL", 0x4df5b8)]:
    m = re.search(r"#define\s+%s\s+0x([0-9a-fA-F]+)UL" % macro, inj)
    ck(bool(m) and int(m.group(1), 16) == addr, f"inject {macro} == {addr:#x}")

# 3) fingerprint word: first instruction of all three called funcs is push {fp,lr} = 0xe92d4800
for a in (0x159584, 0x1b3ff0, 0x16dbd8):
    b = d.data[d.v2o(a):d.v2o(a) + 4]
    w = int.from_bytes(b, "little")
    ck(w == 0xe92d4800, f"first word at {a:#x} == 0xe92d4800 (got {w:#x})")

# 4) no forbidden strings in C drafts (commands / menu navigation), ignoring comments
def strip_c_comments(t):
    t = re.sub(r"/\*.*?\*/", "", t, flags=re.S)
    return re.sub(r"//[^\n]*", "", t)

for fn, txt in (("mmode_inject.c", strip_c_comments(inj)), ("mmode_probe.c", strip_c_comments(prb))):
    for bad in ("prefman save", "prefman.sh", "/usr/bin/st", "st key", "prefman reset",
                "prefman load", "prefman save_file"):
        ck(bad not in txt, f"{fn} code contains forbidden string '{bad}'")
# injector only calls prefman get
ck("PREFMAN_BIN \" get 1 0x%x l" in inj, "inject only calls prefman get")
ck(inj.count("popen(") == 1, "inject has exactly one popen (prefman get helper)")

# 5) logic tables match handler disassembly values
import mmode_logic as ml
ck(ml.ISO_WHOLE[5] == 1600 and ml.ISO_THIRD[13] == 1600, "ISO tables 1600 positions")
ck(ml.FIELD_ADDR[0x1a] == 0x4df648 and ml.FIELD_ADDR[0x1b] == 0x4df64c, "ISO field addrs")
ck(ml.FIELD_ADDR[0x09] == 0x4df5e4 and ml.FIELD_ADDR[0x0a] == 0x4df5e8, "Av/Tv field addrs")
ck(ml.FIELD_ADDR[0x03] == 0x4df5c4 and ml.FIELD_ADDR[0x3f0] == 0x4dfbac, "EV/mode field addrs")
# probe items include key addresses
for a in ("0x4df5b8UL", "0x4df5e4UL", "0x4df5e8UL", "0x4df5c4UL", "0x4df5c8UL",
          "0x4df648UL", "0x4df64cUL", "0x4df72cUL", "0x4dfbacUL", "0x5c3890UL"):
    ck(a in prb, f"probe reads {a}")

# 6) probe must not use ptrace / writev (comments stripped)
prb_code = strip_c_comments(prb)
ck("ptrace" not in prb_code, "mmode_probe.c does not use ptrace")
ck("process_vm_writev" not in prb_code and "__NR_process_vm_writev" not in prb_code,
   "mmode_probe.c does not use process_vm_writev")

if fails:
    print("FAILURES:", len(fails))
    sys.exit(1)
print("check_deliverables: ALL PASSED")
