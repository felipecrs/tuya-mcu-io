"""Static report on an 8051 (Nuvoton N76E003 / MS51) image: how does it handle updates?

usage: python -I analyze51.py IMAGE [LDROM_IMAGE] [--list] [--entries]
       python -I analyze51.py --selftest

IMAGE is an APROM dump (raw or Intel HEX), LDROM_IMAGE the LDROM dump. IMAGE can also
be the ESP32 programmer's single file (the whole flash, then the 5 config bytes), passed
alone. Nothing is executed: the script only decodes bytes.

Reports, per image: TA-protected writes (reset into LDROM, flash enables), IAP
command codes (erase/program), 55 AA frame constants, and every command switch
it can decode (Keil ?C?CCASE tables, compare chains, jump tables).
--list prints the reachable disassembly, --entries the switch targets (for Ghidra).

shortcut: constant tracking is local (no data-flow analysis), so a value built at
run time shows as "?"; read the decompiled function then.
"""
import re
import sys

# ---- decoding ---------------------------------------------------------------
_ROWS = ("1231121111111111", "3231121111111111", "3211221111111111", "3211221111111111",
         "2223221111111111", "2223221111111111", "2223221111111111", "2221232222222222",
         "2221132222222222", "3221221111111111", "2221112222222222", "2221333333333333",
         "2221121111111111", "2221131122222222", "1211121111111111", "1211121111111111")
LEN = [int(c) for row in _ROWS for c in row]

VECTORS = [0] + list(range(3, 0x84, 8))
SFR = {0x81: "SP", 0x82: "DPL", 0x83: "DPH", 0x87: "PCON", 0x88: "TCON", 0x89: "TMOD", 0x98: "SCON",
       0x99: "SBUF", 0x9F: "CHPCON", 0xA4: "IAPTRG", 0xA5: "IAPUEN", 0xA6: "IAPAL", 0xA7: "IAPAH",
       0xA8: "IE", 0xAA: "WDCON", 0xAE: "IAPFD", 0xAF: "IAPCN", 0xC7: "TA", 0xE0: "ACC", 0xF0: "B"}
IAP = {0x00: "APROM byte read", 0x21: "APROM byte program", 0x22: "APROM page erase",
       0x40: "LDROM byte read", 0x61: "LDROM byte program", 0x62: "LDROM page erase",
       0xC0: "CONFIG read", 0xE1: "CONFIG program", 0xE2: "CONFIG erase",
       0x0B: "company ID", 0x0C: "device ID", 0x04: "unique ID"}
CMDS = {0x00: "heartbeat", 0x01: "product info", 0x02: "working mode", 0x03: "Wi-Fi state",
        0x04: "Wi-Fi reset", 0x05: "Wi-Fi mode", 0x06: "DP write", 0x07: "DP report", 0x08: "DP query",
        0x0A: "MCU UPDATE start", 0x0B: "MCU UPDATE data", 0x0E: "Wi-Fi test", 0x1C: "local time",
        0x21: "test", 0x22: "DP report sync", 0x23: "DP report sync ack", 0x24: "RSSI",
        0x2B: "network status", 0x34: "extended", 0x37: "file transfer"}
TA_OPEN = bytes.fromhex("75c7aa75c755")


def name(d):
    return SFR.get(d, "%#04x" % d) if d >= 0x80 else "%#04x" % d


def rel(pc, n, b):
    return (pc + n + (b - 256 if b > 127 else b)) & 0xFFFF


def text(c, pc):
    """One instruction as text; only what the report needs is spelled out."""
    o = c[pc]
    a = c[pc + 1:pc + LEN[o]].ljust(2, b"\0")
    x, y = a[0], a[1]
    low = o & 0x0F
    reg = "@R%d" % (o & 1) if low in (6, 7) else "R%d" % (o & 7)
    if o in (0x02, 0x12):
        return "%s %#06x" % ("LJMP" if o == 2 else "LCALL", x << 8 | y)
    if o & 0x1F in (0x01, 0x11):
        return "%s %#06x" % ("ACALL" if o & 0x10 else "AJMP", ((pc + 2) & 0xF800) | (o >> 5) << 8 | x)
    rels = {0x80: "SJMP", 0x40: "JC", 0x50: "JNC", 0x60: "JZ", 0x70: "JNZ"}
    if o in rels:
        return "%s %#06x" % (rels[o], rel(pc, 2, x))
    if o in (0x10, 0x20, 0x30):
        return "%s %#04x,%#06x" % ({0x10: "JBC", 0x20: "JB", 0x30: "JNB"}[o], x, rel(pc, 3, y))
    if o == 0xB4:
        return "CJNE A,#%#04x,%#06x" % (x, rel(pc, 3, y))
    if o == 0xB5:
        return "CJNE A,%s,%#06x" % (name(x), rel(pc, 3, y))
    if 0xB6 <= o <= 0xBF:
        return "CJNE %s,#%#04x,%#06x" % (reg, x, rel(pc, 3, y))
    if o == 0xD5:
        return "DJNZ %s,%#06x" % (name(x), rel(pc, 3, y))
    if 0xD8 <= o <= 0xDF:
        return "DJNZ %s,%#06x" % (reg, rel(pc, 2, x))
    if o == 0x75:
        return "MOV %s,#%#04x" % (name(x), y)
    if o == 0x85:
        return "MOV %s,%s" % (name(y), name(x))
    if o == 0x90:
        return "MOV DPTR,#%#06x" % (x << 8 | y)
    if o in (0x43, 0x53, 0x63):
        return "%s %s,#%#04x" % ({0x43: "ORL", 0x53: "ANL", 0x63: "XRL"}[o], name(x), y)
    imm = {0x24: "ADD A", 0x34: "ADDC A", 0x44: "ORL A", 0x54: "ANL A", 0x64: "XRL A", 0x74: "MOV A", 0x94: "SUBB A"}
    if o in imm:
        return "%s,#%#04x" % (imm[o], x)
    if o in (0x76, 0x77) or 0x78 <= o <= 0x7F:
        return "MOV %s,#%#04x" % (reg, x)
    if 0x88 <= o <= 0x8F or o in (0x86, 0x87):
        return "MOV %s,%s" % (name(x), reg)
    if 0xA8 <= o <= 0xAF or o in (0xA6, 0xA7):
        return "MOV %s,%s" % (reg, name(x))
    one = {0x22: "RET", 0x32: "RETI", 0x73: "JMP @A+DPTR", 0x93: "MOVC A,@A+DPTR", 0x83: "MOVC A,@A+PC",
           0xA3: "INC DPTR", 0xE0: "MOVX A,@DPTR", 0xF0: "MOVX @DPTR,A", 0xE4: "CLR A", 0x14: "DEC A",
           0x04: "INC A", 0xC3: "CLR C", 0xD3: "SETB C", 0x00: "NOP", 0xF4: "CPL A"}
    if o in one:
        return one[o]
    two = {0x05: "INC %s", 0x15: "DEC %s", 0x25: "ADD A,%s", 0x35: "ADDC A,%s", 0x95: "SUBB A,%s",
           0x45: "ORL A,%s", 0x55: "ANL A,%s", 0x65: "XRL A,%s", 0xE5: "MOV A,%s", 0xF5: "MOV %s,A",
           0xC0: "PUSH %s", 0xD0: "POP %s", 0xC5: "XCH A,%s", 0x42: "ORL %s,A", 0x52: "ANL %s,A",
           0x62: "XRL %s,A"}
    if o in two:
        return two[o] % name(x)
    bits = {0xC2: "CLR", 0xD2: "SETB", 0xB2: "CPL", 0xA2: "MOV C,", 0x92: "MOV _,C"}
    if o in bits:
        return "%s bit %#04x" % (bits[o], x)
    regop = {0x0: "INC %s", 0x1: "DEC %s", 0x2: "ADD A,%s", 0x3: "ADDC A,%s", 0x4: "ORL A,%s", 0x5: "ANL A,%s",
             0x6: "XRL A,%s", 0x9: "SUBB A,%s", 0xC: "XCH A,%s", 0xE: "MOV A,%s", 0xF: "MOV %s,A"}
    if low >= 6 and o >> 4 in regop:
        return regop[o >> 4] % reg
    return "op %02x" % o


# ---- helpers in the Keil runtime --------------------------------------------
# ?C?CCASE: POP DPH / POP DPL / MOV R0,A ... followed by (addr, value) entries
CCASE = bytes.fromhex("d083d082f8e4937012")


def ccase_table(c, pc):
    """Entries after `LCALL ?C?CCASE` at pc: ({value: target}, default, end)."""
    cases, p = {}, pc + 3
    while p + 3 < len(c):
        addr = c[p] << 8 | c[p + 1]
        if addr == 0:
            return cases, c[p + 2] << 8 | c[p + 3], p + 4
        cases[c[p + 2]] = addr
        p += 3
    return cases, None, p


def is_ccase(c, t):
    return c[t:t + len(CCASE)] == CCASE


# ---- reachability -------------------------------------------------------------
def walk(c, extra=()):
    """Recursive descent from the vectors. Returns ({pc: length}, switches, call sites, jump sites)."""
    seen, switches, calls, jumps = {}, [], {}, {}
    todo = [v for v in VECTORS if v < len(c) and c[v] != 0xFF] + list(extra)
    while todo:
        pc = todo.pop()
        while pc < len(c) and pc not in seen:
            o = c[pc]
            n = LEN[o]
            if o == 0xA5 or pc + n > len(c):
                break
            seen[pc] = n
            a = c[pc + 1:pc + n]
            if o == 0x02:
                jumps.setdefault(a[0] << 8 | a[1], []).append(pc)
                todo.append(a[0] << 8 | a[1])
                break
            if o & 0x1F == 0x01:
                todo.append(((pc + 2) & 0xF800) | (o >> 5) << 8 | a[0])
                break
            if o == 0x12 or o & 0x1F == 0x11:
                t = a[0] << 8 | a[1] if o == 0x12 else ((pc + 2) & 0xF800) | (o >> 5) << 8 | a[0]
                if o == 0x12 and is_ccase(c, t):
                    cases, default, _ = ccase_table(c, pc)
                    switches.append((pc, "Keil CCASE table", cases, default))
                    todo += list(cases.values()) + ([default] if default is not None else [])
                    break
                calls.setdefault(t, []).append(pc)
                todo.append(t)
            elif o == 0x80:
                todo.append(rel(pc, 2, a[0]))
                break
            elif o in (0x40, 0x50, 0x60, 0x70) or 0xD8 <= o <= 0xDF:
                todo.append(rel(pc, 2, a[0]))
            elif o in (0x10, 0x20, 0x30, 0xD5) or 0xB4 <= o <= 0xBF:
                todo.append(rel(pc, 3, a[1]))
            elif o == 0x73:
                # jump table: MOV DPTR,#tbl just before, tbl holds LJMPs or AJMPs
                tbl = next((c[p + 1] << 8 | c[p + 2] for p in range(pc - 3, max(pc - 16, -1), -1)
                            if p in seen and c[p] == 0x90), None)
                if tbl is not None and tbl < len(c):
                    cases, p, i = {}, tbl, 0
                    step = 3 if c[tbl] == 0x02 else 2
                    while p + step <= len(c) and (c[p] == 0x02 if step == 3 else c[p] & 0x1F == 0x01):
                        cases[i] = c[p + 1] << 8 | c[p + 2] if step == 3 else \
                            ((p + 2) & 0xF800) | (c[p] >> 5) << 8 | c[p + 1]
                        p, i = p + step, i + 1
                    if cases:
                        switches.append((pc, "jump table (index = value minus the lowest case)", cases, None))
                        todo += list(cases.values())
                break
            elif o in (0x22, 0x32):
                break
            pc += n
    return seen, switches, calls, jumps


# ---- compare chains -------------------------------------------------------------
def chains(c, seen):
    """A switch compiled to ADD/DEC/XRL + JZ/JNZ/CJNE on A. Track A = value + delta."""
    out, used = [], set()
    for start in sorted(seen):
        o = c[start]
        if start in used or not (o in (0x24, 0x64, 0xB4, 0x14, 0x60, 0x70) or o == 0xE5 or 0xE8 <= o <= 0xEF):
            continue
        pc, delta, cases = start, 0, {}
        while pc in seen and pc not in used:
            o = c[pc]
            x = c[pc + 1] if pc + 1 < len(c) else 0
            used.add(pc)
            nxt = pc + LEN[o]
            if o == 0x24:
                delta += x
            elif o == 0x14:
                delta -= 1
            elif o == 0x04:
                delta += 1
            elif o == 0x60:                              # JZ: A == 0 means value = -delta
                cases[-delta & 0xFF] = rel(pc, 2, x)
            elif o == 0x70:                              # JNZ: the fall-through is the match
                cases[-delta & 0xFF] = nxt
                nxt, delta = rel(pc, 2, x), delta
            elif o == 0x64 and c[nxt] in (0x60, 0x70):   # XRL A,#v ; JZ/JNZ
                y = c[nxt + 1]
                used.add(nxt)
                hit = rel(nxt, 2, y) if c[nxt] == 0x60 else nxt + 2
                cases[(x - delta) & 0xFF] = hit
                delta = None                             # A is now value ^ x: re-read needed
                nxt = nxt + 2 if c[nxt] == 0x60 else rel(nxt, 2, y)
            elif o == 0xB4:                              # CJNE A,#v,next
                cases[(x - delta) & 0xFF] = nxt
                nxt = rel(pc, 3, c[pc + 2])
            elif o == 0xE5 or 0xE8 <= o <= 0xEF:         # reload of the switched value
                delta = 0
            else:
                break
            if delta is None:
                if nxt in seen and (c[nxt] == 0xE5 or 0xE8 <= c[nxt] <= 0xEF):
                    delta = 0
                else:
                    break
            pc = nxt
        if len(cases) >= 3:
            out.append((start, "compare chain", cases, None))
    # SDCC and hand-written chains: CJNE against the constant itself, chained on "not equal"
    for start in sorted(seen):
        pc, cases, var = start, {}, None
        while pc in seen and pc not in used:
            o = c[pc]
            if o == 0x74 and c[pc + 2] == 0xB5:          # MOV A,#v ; CJNE A,dir,next
                v, key, at = c[pc + 1], ("dir", c[pc + 3]), pc + 2
            elif 0xB6 <= o <= 0xBF:                      # CJNE Rn/@Ri,#v,next
                v, key, at = c[pc + 1], ("reg", o), pc
            else:
                break
            if var not in (None, key):
                break
            var = key
            used.add(pc)
            cases[v] = at + 3
            pc = rel(at, 3, c[at + 2])
        if len(cases) >= 3:
            out.append((start, "compare chain", cases, None))
    return out


# ---- report ---------------------------------------------------------------------
def load(path):
    data = open(path, "rb").read()
    if data[:1] != b":":
        return data
    mem, hi = {}, 0
    for line in data.decode("ascii", "replace").split():
        r = bytes.fromhex(line[1:])
        if r[3] == 0:
            mem.update({hi + (r[1] << 8 | r[2]) + i: b for i, b in enumerate(r[4:4 + r[0]])})
        elif r[3] in (2, 4):
            hi = int.from_bytes(r[4:6], "big") << (4 if r[3] == 2 else 16)
    return bytes(mem.get(a, 0xFF) for a in range(max(mem) + 1))


def analyse(c):
    seen, switches, calls, jumps = walk(c)
    r = {"code": c, "seen": seen, "switches": switches + chains(c, seen), "calls": calls}
    ta, iapcn, frame = [], [], []
    for m in re.finditer(re.escape(TA_OPEN), c):
        p = m.end()
        ta.append((p, text(c, p)))
    for pc in sorted(seen):
        o = c[pc]
        a = c[pc + 1:pc + seen[pc]]
        if o == 0x75 and a[0] == 0xAF:
            iapcn.append((pc, a[1]))
        elif (o == 0xF5 and a[0] == 0xAF) or (0x86 <= o <= 0x8F and a[0] == 0xAF) or (o == 0x85 and a[1] == 0xAF):
            iapcn.append((pc, None))
        if (o in (0x74, 0x64, 0xB4, 0x24) or 0x76 <= o <= 0x7F or 0xB6 <= o <= 0xBF) and a[0] in (0x55, 0xAA, 0xAB, 0x56):
            frame.append((pc, text(c, pc)))
        elif o == 0x75 and a[1] in (0x55, 0xAA) and a[0] != 0xC7:
            frame.append((pc, text(c, pc)))
    r["ta"], r["iapcn"], r["frame"] = ta, iapcn, frame
    # IAPCN written from a variable: look for the codes loaded right before calls of that routine
    passed = []
    for pc, code in iapcn:
        if code is None:
            start = max((t for t in calls if t <= pc), default=None)
            for site in calls.get(start, []) + jumps.get(start, []):     # LJMP = tail call
                vals, p = [], site
                for _ in range(6):
                    p = next((q for q in (p - 1, p - 2, p - 3) if seen.get(q) == p - q), None)
                    if p is None or c[p] == 0x12:
                        break
                    if c[p] == 0x75 and c[p + 1] in (0x82, *range(8)):
                        vals.append(c[p + 2])
                    elif 0x78 <= c[p] <= 0x7F or c[p] == 0x74:
                        vals.append(c[p + 1])
                passed.append((site, start, [v for v in vals if v in (0x21, 0x22, 0x61, 0x62, 0xE1, 0xE2, 0x00)]))
    r["passed"] = passed
    return r


def report(label, c):
    r = analyse(c)
    used = len(c.rstrip(b"\xff"))
    print("\n==== %s: %d bytes, %d used, %d instructions reached" % (label, len(c), used, len(r["seen"])))
    if used == 0:
        print("  EMPTY (all 0xFF). A locked chip also reads like this: check CONFIG0 bit 1 (0 = locked)")
        print("  and do NOT erase it, a whole-chip erase destroys the stock firmware.")
        return r
    print("\n-- TA-protected writes (CHPCON.BS/SWRST = reset into LDROM, IAPUEN = flash write enable)")
    for p, t in r["ta"]:
        print("  %#06x  %s" % (p, t))
    print("\n-- IAP command codes")
    for p, code in r["iapcn"]:
        print("  %#06x  IAPCN = %s" % (p, "variable" if code is None else "%#04x %s" % (code, IAP.get(code, "?"))))
    for site, fn, vals in r["passed"]:
        if vals:
            print("  %#06x  calls IAP routine %#06x with %s" % (site, fn, ", ".join("%#04x %s" % (v, IAP[v]) for v in vals)))
    print("\n-- 0x55 / 0xAA constants (frame header)")
    for p, t in r["frame"]:
        print("  %#06x  %s" % (p, t))
    print("\n-- command switches (>= 3 cases that look like Tuya commands)")
    found = 0
    for pc, kind, cases, default in r["switches"]:
        tuya = [v for v in cases if v in CMDS]
        if kind.startswith("jump table"):
            keep = len(cases) >= 4
        else:
            keep = len(tuya) >= 3
        if not keep:
            continue
        found += 1
        print("  at %#06x, %s%s" % (pc, kind, "" if default is None else ", default %#06x" % default))
        for v, t in sorted(cases.items()):
            print("      %#04x %-18s -> %#06x" % (v, "" if kind.startswith("jump") else CMDS.get(v, ""), t))
    if not found:
        print("  none decoded: look at the decompiled output")
    r["handover"] = handover(c)
    if r["handover"]:
        print("\n-- app/bootloader hand-over magic (seen in Tuya's Nuvoton alarm gateway and the DY-RQ400A)")
        for what, at in r["handover"]:
            print("  %-48s at %#06x" % (what, at))
    print("\n-- cases that lead to a reset into LDROM or an APROM erase (within 150 instructions)")
    r["goals"] = goals(r)
    for v, at, what in r["goals"]:
        print("  command %#04x %-18s -> %s at %#06x" % (v, CMDS.get(v, ""), what, at))
    if not r["goals"]:
        print("  none found (a handler may only set a flag that the main loop acts on: read it)")
    return r


def handover(c):
    """RAM words two stock images use to pass control between application and bootloader."""
    found = [("writes 0C 2B 41 78 to RAM (asks for the bootloader)", m.start())
             for m in re.finditer(rb"\x75.\x0c\x75.\x2b\x75.\x41\x75.\x78", c, re.S)]
    found += [("compares RAM with 0B 58 63 C6 (back from bootloader)", m.start())
              for m in re.finditer(rb"\xb4\x0b.{1,6}?\xb4\x58.{1,6}?\xb4\x63.{1,6}?\xb4\xc6", c, re.S)]
    return found


def near(c, seen, start, targets, limit=150):
    """First of `targets` within `limit` instructions of `start`, following jumps and calls."""
    frontier, done = [start], set()
    for _ in range(limit):
        nxt = []
        for pc in frontier:
            if pc in done or pc not in seen:
                continue
            done.add(pc)
            if pc in targets:
                return pc
            o, n = c[pc], seen[pc]
            a = c[pc + 1:pc + n]
            if o in (0x22, 0x32, 0x73):
                continue
            if o in (0x02, 0x12):
                nxt.append(a[0] << 8 | a[1])
            elif o & 0x0F == 0x01:                       # AJMP / ACALL
                nxt.append(((pc + 2) & 0xF800) | (o >> 5) << 8 | a[0])
            elif o in (0x80, 0x40, 0x50, 0x60, 0x70) or 0xD8 <= o <= 0xDF:
                nxt.append(rel(pc, 2, a[0]))
            elif o in (0x10, 0x20, 0x30, 0xD5) or 0xB4 <= o <= 0xBF:
                nxt.append(rel(pc, 3, a[1]))
            if o not in (0x02, 0x80) and o & 0x1F != 0x01:
                nxt.append(pc + n)
        frontier = nxt
    return None


def tuya_switches(r):
    """Switches whose cases are command values. A jump table's keys are indexes: its lowest case is unknown."""
    return [cases for _, kind, cases, _ in r["switches"]
            if not kind.startswith("jump") and sum(v in CMDS for v in cases) >= 3]


def goals(r):
    c, seen = r["code"], r["seen"]
    bs = {p: "reset into LDROM" for p, t in r["ta"] if re.match(r"(ORL|MOV) CHPCON,#", t) and int(t[-4:], 16) & 2}
    erase = {p: "APROM page erase" for p, code in r["iapcn"] if code == 0x22}
    erase.update({site: "APROM page erase" for site, _, vals in r["passed"] if 0x22 in vals})
    what = {**erase, **bs}
    out = []
    for cases in tuya_switches(r):
        hits = [(v, near(c, seen, t, what)) for v, t in sorted(cases.items())]
        hits = [(v, at, what[at]) for v, at in hits if at is not None]
        if hits and len(hits) < len(cases):              # every case reaching it = common exit code
            out += [h for h in hits if h not in out]
    return out


def verdict(app, ld, no_ldrom=False):
    print("\n==== verdict")
    def chpcon(r, bit):
        return ", ".join("%#06x" % p for p, t in r["ta"]
                         if re.match(r"(ORL|MOV) CHPCON,#", t) and int(t[-4:], 16) & bit) or "none"
    def chpcon_other(r):    # value built in a register: cannot be judged here
        return [p for p, t in r["ta"] if re.match(r"(ORL|MOV|ANL) CHPCON,(?!#)", t)]
    def writes(r):
        codes = [code for _, code in r["iapcn"]] + [v for _, _, vals in r["passed"] for v in vals]
        return sorted({v for v in codes if v in (0x21, 0x22, 0x61, 0x62, 0xE1, 0xE2)})
    def updates(r):
        return sorted({v for cases in tuya_switches(r) for v in cases if v in (0x0A, 0x0B)})
    for label, r in (("APROM", app), ("LDROM", ld)):
        if r is None:
            print("  %s: not given" % label)
        elif not r["seen"]:
            print("  %s: empty%s" % (label, ", no bootloader" if label == "LDROM" else ""))
        else:
            print("  %s: handles %s; flash erase/program codes %s" % (
                label, " and ".join("%#04x" % v for v in updates(r)) or "no 0x0A/0x0B that was decoded",
                ", ".join("%#04x" % v for v in writes(r)) or "none"))
            print("         selects LDROM boot (CHPCON.BS) at %s; software reset at %s%s" % (
                chpcon(r, 0x02), chpcon(r, 0x80),
                "; more CHPCON writes with a computed value: read them" if chpcon_other(r) else ""))
            if any(kind.startswith("jump") and len(cases) >= 4 for _, kind, cases, _ in r["switches"]):
                print("         jump tables are not counted here, their lowest case is unknown: read them above")

    # the bottom line, from the facts above
    boot = ld is not None and ld["seen"] and set(writes(ld)) & {0x21, 0x22} and any("0x55" in t for _, t in ld["frame"])
    if not (app["seen"] or ld and ld["seen"]):
        print("\n  => nothing to analyse: no code was read. See above before erasing anything.")
    elif boot:
        print("\n  => LDROM holds a serial bootloader that writes APROM. Decompile it for offset width, packet")
        print("     size and checks, and see which command in APROM resets into it (above).")
    elif ld is None and not no_ldrom:
        print("\n  => LDROM not given, so a bootloader there is not ruled out: pass the -ldrom.bin file too.")
        if chpcon(app, 0x02) != "none":
            print("     The application resets into LDROM, so there probably is one.")
    elif ld is not None and ld["seen"]:
        print("\n  => LDROM has code, but no 55 AA + APROM write was decoded there: decompile it to see what it is.")
    elif updates(app) and 0x22 in writes(app):
        print("\n  => no LDROM code; the application itself handles the update commands and erases APROM.")
    else:
        print("\n  => no serial update path found: no LDROM bootloader, and the application was not seen")
        print("     both handling 0x0A/0x0B and erasing APROM. Confirm in the decompile before relying on it.")
        if updates(app):
            print("     The application DOES answer %s: read that case above, it may hand over to a bootloader."
                  % " and ".join("%#04x" % v for v in updates(app)))


def selftest():
    # Keil CCASE: LCALL helper, table {0x0A->0x0100, 0x0B->0x0103}, default 0x0106
    c = bytearray(b"\x22" * 0x200)
    c[0:3] = b"\x02\x00\x10"
    for v in VECTORS[1:]:
        c[v] = 0xFF
    c[0x10:0x13] = b"\x12\x00\x80"
    c[0x13:0x1D] = bytes.fromhex("01000a01030b00000106")
    c[0x80:0x80 + len(CCASE)] = CCASE
    sw = walk(bytes(c))[1]
    assert sw[0][2] == {0x0A: 0x100, 0x0B: 0x103} and sw[0][3] == 0x106, sw
    # compare chain: MOV A,R7; JZ; DEC A; JZ; ADD A,#-9; JZ  ->  cases 0, 1, 10
    d = bytes.fromhex("ef601014600d24f7600922") + b"\x22" * 40
    seen = {0: 1, 1: 2, 3: 1, 4: 2, 6: 2, 8: 2, 10: 1}
    assert sorted(chains(d, seen)[0][2]) == [0, 1, 10], chains(d, seen)
    assert text(bytes.fromhex("75c7aa"), 0) == "MOV TA,#0xaa"
    # jump table: entry 10 erases a page, which does not make it command 0x0A
    j = bytearray(b"\x22" * 0x100)
    for v in VECTORS[1:]:
        j[v] = 0xFF
    j[0:3] = b"\x02\x00\x90"
    j[0x90:0x94] = b"\x90\x00\xa0\x73"  # MOV DPTR,#0x00A0; JMP @A+DPTR
    for i in range(12):
        j[0xA0 + 3 * i:0xA3 + 3 * i] = bytes([0x02, 0, 0xE0 if i == 10 else 0xD0 + i])
    j[0xE0:0xE3] = b"\x75\xaf\x22"  # MOV IAPCN,#0x22
    r = analyse(bytes(j))
    assert len(r["switches"][0][2]) == 12 and r["iapcn"] == [(0xE0, 0x22)], r
    assert not tuya_switches(r) and not goals(r), r["switches"]
    print("selftest ok")


def main(argv):
    if "--selftest" in argv:
        return selftest()
    paths = [a for a in argv if not a.startswith("--")]
    if not paths:
        sys.exit(__doc__)
    images, no_ldrom = [load(p) for p in paths], False
    # the ESP32 programmer saves one file: the whole flash (LDROM at its end), then the 5 config bytes
    if len(images) == 1 and len(images[0]) - 5 in (8 << 10, 16 << 10, 18 << 10, 32 << 10):
        flash, cfg = images[0][:-5], images[0][-5:]
        ldrom = min(7 - (cfg[1] & 7), 4) * 1024
        print("programmer dump: config %s, %s, LDROM %d KB"
              % (cfg.hex(" "), "not locked" if cfg[0] & 2 else "LOCKED (the flash bytes mean nothing)", ldrom // 1024))
        if not cfg[0] & 2:
            print("  => nothing to analyse. Do NOT erase the chip: that destroys the stock firmware.")
            return
        no_ldrom = not ldrom
        images = [flash[:len(flash) - ldrom]] + ([flash[len(flash) - ldrom:]] if ldrom else [])
        paths = ["%s [APROM]" % paths[0], "%s [LDROM]" % paths[0]]
    if "--entries" in argv:
        r = analyse(images[0])
        print("~".join("%x" % t for t in sorted({t for s in r["switches"] for t in s[2].values()} | set(r["calls"]))))
        return
    if "--list" in argv:
        seen = walk(images[0])[0]
        for pc in sorted(seen):
            print("%04x  %s" % (pc, text(images[0], pc)))
        return
    app = report("APROM " + paths[0], images[0])
    ld = report("LDROM " + paths[1], images[1]) if len(images) > 1 else None
    verdict(app, ld, no_ldrom)


if __name__ == "__main__":
    main(sys.argv[1:])
