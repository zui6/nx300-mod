#!/usr/bin/env python3
"""
disasm_re.py - offline disassembler/annotator for NX300 1.45 di-camera-app-nx300.

Read-only: opens the stock binary from D:/nx300work/camroot/usr/bin/di-camera-app-nx300.
Usage:
  python disasm_re.py <hex_addr> <length>            # dump one range
  python disasm_re.py --sym <name_substring> [...]   # dump symbols matching substring
"""
import sys
from elftools.elf.elffile import ELFFile
from capstone import Cs, CS_ARCH_ARM, CS_MODE_ARM

ELF_PATH = r"D:/nx300work/camroot/usr/bin/di-camera-app-nx300"
data = open(ELF_PATH, "rb").read()
elf = ELFFile(open(ELF_PATH, "rb"))


def v2o(v):
    for seg in elf.iter_segments():
        if seg["p_type"] == "PT_LOAD" and seg["p_vaddr"] <= v < seg["p_vaddr"] + seg["p_filesz"]:
            return seg["p_offset"] + (v - seg["p_vaddr"])
    return None


rel_by_got = {}
for rel in elf.get_section_by_name(".rel.plt").iter_relocations():
    rel_by_got[rel["r_offset"]] = rel["r_info_sym"]
# .rel.dyn may also hold GOT relocations (R_ARM_GLOB_DAT etc.)
rel_by_got_dyn = {}
for rel in elf.get_section_by_name(".rel.dyn").iter_relocations():
    rel_by_got_dyn[rel["r_offset"]] = rel["r_info_sym"]

dynsym = elf.get_section_by_name(".dynsym")
sym_by_addr = {}
funcs = []
for s in dynsym.iter_symbols():
    if s["st_value"] and s["st_info"]["type"] in ("STT_FUNC", "STT_NOTYPE", "STT_OBJECT"):
        sym_by_addr.setdefault(s["st_value"], s.name)
        if s["st_info"]["type"] == "STT_FUNC":
            funcs.append((s["st_value"], s["st_size"], s.name))

md = Cs(CS_ARCH_ARM, CS_MODE_ARM)
md.detail = True


def ror32(x, n):
    n &= 31
    return ((x >> n) | (x << (32 - n))) & 0xFFFFFFFF


def plt_symbol(addr):
    """Emulate the ARM PLT stub at addr, return (name, got)."""
    o = v2o(addr)
    if o is None:
        return None, None
    ins = list(md.disasm(data[o:o + 20], addr))
    if len(ins) < 3:
        return None, None
    try:
        # first insn may be add ip, pc, #imm (or sub/add)
        ip = None
        if ins[0].mnemonic == "add" and ins[0].op_str.startswith("ip, pc"):
            imm = ins[0].operands[2].imm
            ip = (ins[0].address + 8 + imm) & 0xFFFFFFFF
        elif ins[0].mnemonic == "sub" and ins[0].op_str.startswith("ip, pc"):
            imm = ins[0].operands[2].imm
            ip = (ins[0].address + 8 - imm) & 0xFFFFFFFF
        elif ins[0].mnemonic == "ldr" and ins[0].op_str.startswith("ip, [pc"):
            # ldr ip, [pc, #imm]
            disp = ins[0].operands[1].mem.disp
            a = (ins[0].address + 8 + disp) & 0xFFFFFFFF
            oo = v2o(a)
            ip = int.from_bytes(data[oo:oo + 4], "little")
        if ip is None:
            return None, None
        # next insn: add ip, ip, #imm8, #rot   (possibly with lsl)
        if ins[1].mnemonic == "add" and ins[1].op_str.startswith("ip, ip"):
            imm2 = ins[1].operands[2].imm
            if len(ins[1].operands) > 3 and ins[1].operands[3].type != 0:
                # capstone encodes shift as operand 3 with .imm rotate (for rotate imm)
                try:
                    imm2 = ror32(imm2, ins[1].operands[3].imm)
                except Exception:
                    pass
            ip = (ip + imm2) & 0xFFFFFFFF
        # ldr pc, [ip, #imm3]!
        got = None
        for k in (2, 3):
            if k < len(ins) and ins[k].mnemonic == "ldr" and ins[k].op_str.startswith("pc, [ip"):
                got = (ip + ins[k].operands[1].mem.disp) & 0xFFFFFFFF
                break
        if got is None:
            return None, None
        idx = rel_by_got.get(got, rel_by_got_dyn.get(got))
        if idx is None:
            return f"got({got:#x})", got
        return dynsym.get_symbol(idx).name, got
    except Exception as e:
        return None, None


def annotate(ins):
    note = ""
    if ins.mnemonic in ("bl", "blx") and ins.op_str.startswith("#"):
        t = int(ins.op_str[1:], 16)
        if t in sym_by_addr:
            note = "  ; " + sym_by_addr[t]
        elif 0x6a278 <= t < 0x6d058:
            nm, got = plt_symbol(t)
            note = "  ; PLT " + str(nm)
    elif ins.mnemonic in ("b", "bne", "beq", "bgt", "blt", "bge", "ble", "bhi", "bls", "bcs", "bcc", "bmi", "bpl", "bvs", "bvc") and ins.op_str.startswith("#"):
        t = int(ins.op_str[1:], 16)
        note = "  ; -> %#x" % t
        if t in sym_by_addr:
            note += " (" + sym_by_addr[t] + ")"
    elif ins.mnemonic in ("ldr",) and "[pc" in ins.op_str:
        try:
            disp = ins.operands[1].mem.disp
            a = (ins.address + 8 + disp) & 0xFFFFFFFF
            o = v2o(a)
            if o is not None and o + 4 <= len(data):
                val = int.from_bytes(data[o:o + 4], "little")
                note = "  ; [%#x]=%#x" % (a, val)
        except Exception:
            pass
    return note


def dump(label, start, length, max_ins=100000):
    print(f"\n== {label} @ {start:#010x} (len {length}) ==")
    o = v2o(start)
    if o is None:
        print("  <not mapped>")
        return
    for n, i in enumerate(md.disasm(data[o:o + length], start)):
        if n >= max_ins:
            break
        print(f"  {i.address:#010x}: {i.bytes.hex():8s} {i.mnemonic:8s} {i.op_str}{annotate(i)}")


if __name__ == "__main__":
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        sys.exit(1)
    if args[0] == "--sym":
        for pat in args[1:]:
            for a, sz, nm in sorted(funcs):
                if pat.lower() in nm.lower():
                    dump(nm, a, sz if sz else 256)
    elif args[0] == "--list":
        for pat in args[1:]:
            for a, sz, nm in sorted(funcs):
                if pat.lower() in nm.lower():
                    print("%08x %6d %s" % (a, sz, nm))
    else:
        addr = int(args[0], 16)
        length = int(args[1], 16) if len(args) > 1 else 0x100
        label = args[2] if len(args) > 2 else hex(addr)
        dump(label, addr, length)
