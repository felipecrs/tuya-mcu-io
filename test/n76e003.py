"""An N76E003 / MS51XB9AE for test_n76e003.py, running the real binaries.

The 8051 instruction set with the clock counts of datasheet table 30-1, and
only the peripherals the port uses, as the datasheet (rev 1.10) describes them:
UART0 from Timer 3, Timer 0, interrupts, ports, timed access, IAP, the
watchdog, idle mode and the resets. Anything else raises, so the firmware
cannot lean on something this does not model.

It is a model from the datasheet, not the chip: see ports/n76e003/README.md.
One thing is left out on purpose: the N76E003 also clears the watchdog on
entering and leaving Idle. The MS51 manual does not say that chip does, so the
firmware has to feed it without that help.
"""
import random

FSYS = 16_000_000
MS = FSYS // 1000
LDROM_SIZE = 4096
APROM_SIZE = 12 * 1024          # the smaller chip, the MS51XB9AE
XRAM_SIZE = 768                 # the smaller chip, the N76E003
PAGE = 128
# The watchdog at its shortest: 64 * 256 clocks of a LIRC that is 35 % fast
WDT_CLOCKS = int(64 * 256 / 13_500 * FSYS)

# SFR addresses
P0, SP, DPL, DPH, PCON, TCON, TMOD, TL0, TH0 = 0x80, 0x81, 0x82, 0x83, 0x87, 0x88, 0x89, 0x8A, 0x8C
P1, SCON, SBUF, CHPCON, P2, IAPTRG, IAPUEN, IAPAL, IAPAH = 0x90, 0x98, 0x99, 0x9F, 0xA0, 0xA4, 0xA5, 0xA6, 0xA7
IE, WDCON, IAPFD, IAPCN, P0M1, P0M2, P1M1, P1M2 = 0xA8, 0xAA, 0xAE, 0xAF, 0xB1, 0xB2, 0xB3, 0xB4
T3CON, RL3, RH3, TA, PSW, ACC, B = 0xC4, 0xC5, 0xC6, 0xC7, 0xD0, 0xE0, 0xF0
MODELLED = {P0, SP, DPL, DPH, PCON, TCON, TMOD, TL0, TH0, P1, SCON, SBUF, CHPCON, P2, IAPTRG,
            IAPUEN, IAPAL, IAPAH, IE, WDCON, IAPFD, IAPCN, P0M1, P0M2, P1M1, P1M2, T3CON, RL3,
            RH3, TA, PSW, ACC, B}
TA_PROTECTED = {CHPCON, IAPTRG, IAPUEN, WDCON}


def _clock_table():
    """Datasheet table 30-1"""
    t = [0] * 256

    def put(ops, n):
        for op in ops:
            t[op] = n

    for base in (0x20, 0x30, 0x40, 0x50, 0x60, 0x90):     # ADD ADDC ORL ANL XRL SUBB, A,x
        put([base + 4], 2), put([base + 5], 3), put([base + 6, base + 7], 4), put(range(base + 8, base + 16), 2)
    for base in (0x00, 0x10):                             # INC DEC
        put([base + 4], 1), put([base + 5], 4), put([base + 6, base + 7], 5), put(range(base + 8, base + 16), 3)
    put([0x42, 0x43, 0x52, 0x53, 0x62, 0x63], 4)
    put([0x00, 0xE4, 0xF4, 0x23, 0x33, 0x03, 0x13, 0xC4, 0xA3, 0xD4, 0xC3, 0xD3, 0xB3], 1)
    put([0xA4, 0x84], 4)
    put(range(0xE8, 0xF0), 1), put([0xE5], 3), put([0xE6, 0xE7], 4), put([0x74], 2)
    put(range(0xF8, 0x100), 1), put(range(0xA8, 0xB0), 4), put(range(0x78, 0x80), 2)
    put([0xF5], 2), put(range(0x88, 0x90), 3), put([0x85], 4), put([0x86, 0x87], 5), put([0x75], 3)
    put([0xF6, 0xF7], 3), put([0xA6, 0xA7], 4), put([0x76, 0x77], 3), put([0x90], 3)
    put([0x93, 0x83], 4)
    put([0xE2, 0xE3], 5), put([0xE0], 4), put([0xF2, 0xF3], 6), put([0xF0], 5)
    put([0xC0], 4), put([0xD0], 3)
    put(range(0xC8, 0xD0), 2), put([0xC5], 3), put([0xC6, 0xC7], 4), put([0xD6, 0xD7], 5)
    put([0xC2, 0xD2, 0xB2], 4)
    put([0x82, 0xB0, 0x72, 0xA0, 0xA2], 3), put([0x92], 4)
    put(range(0x11, 0x100, 0x20), 4), put([0x12], 4), put([0x22, 0x32], 5)    # ACALL LCALL RET RETI
    put(range(0x01, 0x100, 0x20), 3), put([0x02], 4), put([0x80, 0x73, 0x60, 0x70, 0x40, 0x50], 3)
    put([0x20, 0x30, 0x10, 0xB5], 5), put([0xB4], 4), put(range(0xB8, 0xC0), 4), put([0xB6, 0xB7], 6)
    put(range(0xD8, 0xE0), 4), put([0xD5], 5)
    return t


CLOCKS = _clock_table()


class Fault(Exception):
    """The firmware did something the chip would not do as it expects"""


class Chip:
    def __init__(self, ldrom, aprom, relay=(1, 5, 1), wdt_on=True):
        self.ldrom = bytearray(ldrom.ljust(LDROM_SIZE, b"\xff"))
        self.flash = bytearray(aprom.ljust(APROM_SIZE, b"\xff"))
        assert len(self.ldrom) == LDROM_SIZE and len(self.flash) == APROM_SIZE
        self.relay = relay              # (port, bit, the level that energizes it)
        self.wdt_on = wdt_on
        self.random = random.Random(1)  # what the RAM holds after power on
        self.now = 0                    # clocks since the start of the test
        self.rx_queue = bytearray()     # bytes on their way to RXD
        self.tx = bytearray()           # bytes that left TXD
        self.external = {}              # (port, bit) -> level something else puts on the pin
        self.forced = {}                # the same, from something stronger than the chip
        self.touched = set()            # (port, bit) ever not input only, the UART aside
        self.relay_log = []             # (ms, the pin can energize the relay)
        self.resets = []                # (ms, cause, "boot" or "app")
        self.cut_after = None           # lose power after so many programmed bytes
        self.wdt_worst = 0              # longest time the watchdog ran unfed, in clocks
        self.fed_at = 0
        self.rx_lost = 0                # bytes that came while the last one was not read
        self.sp_max = 0
        self.power_cycle()

    # ---- resets ----------------------------------------------------------
    def power_cycle(self):
        self.iram = bytearray(self.random.randbytes(256))
        self.xram = bytearray(self.random.randbytes(XRAM_SIZE))
        self.rx_queue.clear()
        self._reset("power on", bs=True)        # CONFIG0.CBS = 0: from LDROM

    def _reset(self, cause, bs):
        self.sfr = bytearray(128)
        for a, v in ((P0, 0xFF), (P1, 0xFF), (P2, 0xFF), (SP, 0x07), (P0M1, 0xFF), (P1M1, 0xFF)):
            self.sfr[a - 0x80] = v
        self.sfr[CHPCON - 0x80] = 0x02 if bs else 0    # BS survives a software reset
        self.bank = "boot" if bs else "app"
        self.code = self.ldrom if bs else self.flash
        self.pc = 0
        self.in_isr = False
        self.idle = False
        self.ta_step, self.ta_at = 0, 0
        self.tx_done_at = self.rx_at = self.t0_at = None
        self.tx_byte = self.rx_buf = 0
        self._unfed()
        self.resets.append((self.now / MS, cause, self.bank))
        self._pins()

    def _unfed(self):
        """The watchdog starts over, fed or reset: note how long it had run"""
        self.wdt_worst = max(self.wdt_worst, self.now - self.fed_at)
        self.fed_at = self.now

    # ---- pins ------------------------------------------------------------
    def _mode(self, port, bit):
        m1, m2 = (P0M1, P0M2) if port == 0 else (P1M1, P1M2)
        return (self.sfr[m1 - 0x80] >> bit & 1) << 1 | (self.sfr[m2 - 0x80] >> bit & 1)

    def input_only(self, port, bit):
        return self._mode(port, bit) == 2

    def drives(self, port, bit):
        """The level the chip holds a pin at (quasi-bidirectional high is weak),
        or None: input only, or open drain not pulling"""
        mode, latch = self._mode(port, bit), self.sfr[(P0 if port == 0 else P1) - 0x80] >> bit & 1
        return None if mode == 2 or mode == 3 and latch else latch

    def _pins(self):
        """Watch the relay pin: does the chip drive it to the level that energizes?"""
        self.touched |= {(p, b) for p in (0, 1) for b in range(8)
                         if self._mode(p, b) != 2 and (p, b) not in ((0, 6), (0, 7))}
        port, bit, level = self.relay
        mode = self._mode(port, bit)
        latch = self.sfr[(P0 if port == 0 else P1) - 0x80] >> bit & 1
        # not input only, and open drain can only pull low
        on = mode != 2 and latch == level and not (mode == 3 and level)
        if not self.relay_log or self.relay_log[-1][1] != on:
            self.relay_log.append((self.now / MS, on))

    def _port_pins(self, addr):
        port = 0 if addr == P0 else 1
        latch, level = self.sfr[addr - 0x80], 0
        for bit in range(8):
            v = latch >> bit & 1
            ext = self.external.get((port, bit))
            mode = self._mode(port, bit)
            if (port, bit) in self.forced:
                v = self.forced[port, bit]
            elif mode == 2:                     # input only; floating reads 1 here
                v = 1 if ext is None else ext
            elif mode != 1 and ext is not None:  # quasi and open drain: either side pulls low
                v &= ext
            level |= v << bit
        return level

    # ---- SFR bus ---------------------------------------------------------
    def _sfr_read(self, a, latch=False):
        if a not in MODELLED:
            raise Fault(f"read of SFR {a:#x}, not modelled")
        if a in (P0, P1) and not latch:
            return self._port_pins(a)
        if a == SBUF:
            return self.rx_buf
        v = self.sfr[a - 0x80]
        if a == PSW:
            v = v & 0xFE | bin(self.sfr[ACC - 0x80]).count("1") & 1
        return v

    def _sfr_write(self, a, v):
        if a not in MODELLED:
            raise Fault(f"write of SFR {a:#x}, not modelled")
        if a in TA_PROTECTED:
            if not (self.ta_step == 2 and self.now - self.ta_at <= 4):
                raise Fault(f"protected SFR {a:#x} written outside the timed access window")
        if a == TA:
            if v == 0xAA:
                self.ta_step, self.ta_at = 1, self.now
            elif v == 0x55 and self.ta_step == 1 and self.now - self.ta_at <= 3:
                self.ta_step, self.ta_at = 2, self.now
            else:
                self.ta_step = 0
            return
        old = self.sfr[a - 0x80]
        self.sfr[a - 0x80] = v
        if a == SBUF:
            if self.tx_done_at is not None:
                raise Fault("SBUF written while a byte is going out")
            self.tx_byte, self.tx_done_at = v, self.now + self._byte_clocks()
        elif a == TCON and v & 0x10 and not old & 0x10:
            self._timer0_start()
        elif a == TCON and not v & 0x10:
            self.t0_at = None
        elif a in (TH0, TL0) and self.sfr[TCON - 0x80] & 0x10:
            self._timer0_start()
        elif a in (P0, P0M1, P0M2, P1, P1M1, P1M2):
            self._pins()
        elif a == PCON and v & 0x01:
            self.idle = True
            self.sfr[a - 0x80] = v & ~0x01
        elif a == PCON and v & 0x02:
            raise Fault("power down")
        elif a == WDCON and v & 0x40:
            self._unfed()
            self.sfr[a - 0x80] = v & ~0x40
        elif a == CHPCON and v & 0x80:
            self._reset("software", bs=bool(v & 0x02))
        elif a == IAPTRG and v & 0x01:
            self._iap()
            self.sfr[a - 0x80] = v & ~0x01

    def _timer0_start(self):
        if self.sfr[TMOD - 0x80] & 0x0F != 0x01:
            raise Fault("only Timer 0 mode 1 is modelled")
        count = self.sfr[TH0 - 0x80] << 8 | self.sfr[TL0 - 0x80]
        self.t0_at = self.now + (0x10000 - count) * 12

    def _byte_clocks(self):
        if self.sfr[SCON - 0x80] & 0xC0 != 0x40:
            raise Fault("UART0 is not in mode 1")
        t3 = self.sfr[T3CON - 0x80]
        if t3 & 0x2F != 0x28:
            raise Fault("Timer 3 is not running undivided as UART0's clock")
        reload = self.sfr[RH3 - 0x80] << 8 | self.sfr[RL3 - 0x80]
        smod = 2 if self.sfr[PCON - 0x80] & 0x80 else 1
        baud = smod / 32 * FSYS / (0x10000 - reload)
        if abs(baud / 9600 - 1) > 0.02:
            raise Fault(f"{baud:.0f} baud")
        for bit, mode in ((6, 1), (7, 0)):
            if self._mode(0, bit) not in (mode, 0) or not self.sfr[P0 - 0x80] >> bit & 1:
                raise Fault(f"P0.{bit} is not set up for the UART")
        return int(10 * FSYS / baud)

    def _iap(self):
        if not self.sfr[CHPCON - 0x80] & 0x01:
            raise Fault("IAP without IAPEN")
        if self.sfr[IE - 0x80] & 0x80:
            raise Fault("IAP with interrupts on")
        cmd = self.sfr[IAPCN - 0x80]
        addr = self.sfr[IAPAH - 0x80] << 8 | self.sfr[IAPAL - 0x80]
        if addr >= APROM_SIZE:
            raise Fault(f"IAP at {addr:#x}, past the APROM")
        if cmd == 0x00:
            self.sfr[IAPFD - 0x80] = self.flash[addr]
            return
        if not self.sfr[IAPUEN - 0x80] & 0x01:
            raise Fault("APROM update without APUEN")
        if cmd == 0x22:
            if self.sfr[IAPFD - 0x80] != 0xFF:
                raise Fault("erase with IAPFD not FFH")
            start = addr & ~(PAGE - 1)
            self.flash[start:start + PAGE] = b"\xff" * PAGE
            self.now += 5 * MS                  # the CPU halts
        elif cmd == 0x21:
            if self.flash[addr] != 0xFF:
                raise Fault(f"programming {addr:#x} twice")
            self.flash[addr] = self.sfr[IAPFD - 0x80]
            self.now += FSYS * 235 // 10_000_000
            if self.cut_after is not None and addr < APROM_SIZE - PAGE:
                self.cut_after -= 1
                if not self.cut_after:
                    self.cut_after = None
                    raise PowerCut
        else:
            raise Fault(f"IAP command {cmd:#x}")

    # ---- memory ----------------------------------------------------------
    def rd(self, a, latch=False):               # direct address
        return self.iram[a] if a < 0x80 else self._sfr_read(a, latch)

    def wr(self, a, v):
        v &= 0xFF
        if a < 0x80:
            self.iram[a] = v
        else:
            self._sfr_write(a, v)

    def bit_read(self, b, latch=False):
        a, n = (0x20 + (b >> 3), b & 7) if b < 0x80 else (b & 0xF8, b & 7)
        return self.rd(a, latch) >> n & 1

    def bit_write(self, b, v):                  # read-modify-write: the latches
        a, n = (0x20 + (b >> 3), b & 7) if b < 0x80 else (b & 0xF8, b & 7)
        old = self.rd(a, latch=True)
        self.wr(a, old | 1 << n if v else old & ~(1 << n))

    def _reg(self, n):
        return (self.sfr[PSW - 0x80] & 0x18) + n

    def _xaddr(self):
        a = self.sfr[DPH - 0x80] << 8 | self.sfr[DPL - 0x80]
        if a >= XRAM_SIZE:
            raise Fault(f"XRAM address {a:#x}")
        return a

    def push(self, v):
        sp = self.sfr[SP - 0x80] + 1
        if sp > 0xFF:
            raise Fault("stack overflow")
        self.sfr[SP - 0x80] = sp
        self.sp_max = max(self.sp_max, sp)
        self.iram[sp] = v & 0xFF

    def pop(self):
        sp = self.sfr[SP - 0x80]
        self.sfr[SP - 0x80] = sp - 1
        return self.iram[sp]

    def fetch(self):
        v = self.code[self.pc]
        self.pc += 1
        return v

    def _branch(self, taken):
        off = self.fetch()
        if taken:
            self.pc = (self.pc + off - 256 * (off > 127)) & 0xFFFF

    # ---- one instruction -------------------------------------------------
    def _flag(self, bit, v):
        s = self.sfr
        s[PSW - 0x80] = s[PSW - 0x80] | 1 << bit if v else s[PSW - 0x80] & ~(1 << bit)

    def _carry(self):
        return self.sfr[PSW - 0x80] >> 7

    def _add(self, x, carry, sub):
        a = self.sfr[ACC - 0x80]
        sign = -1 if sub else 1
        r = a + sign * (x + carry)
        low = (a & 0x0F) + sign * ((x & 0x0F) + carry)
        signed = (a - 256 * (a > 127)) + sign * ((x - 256 * (x > 127)) + carry)
        self._flag(7, not 0 <= r <= 0xFF)
        self._flag(6, not 0 <= low <= 0x0F)
        self._flag(2, not -128 <= signed <= 127)
        self.sfr[ACC - 0x80] = r & 0xFF

    def _operand(self, op):
        """The second operand by the low nibble: #data, direct, @Ri or Rn"""
        n = op & 0x0F
        if n == 4:
            return self.fetch()
        if n == 5:
            return self.rd(self.fetch())
        if n < 8:
            return self.iram[self.iram[self._reg(n - 6)]]
        return self.iram[self._reg(n - 8)]

    def _execute(self, op):
        s, hi, n = self.sfr, op >> 4, op & 0x0F
        acc = s[ACC - 0x80]

        if op & 0x1F in (0x01, 0x11):                   # AJMP, ACALL
            low = self.fetch()
            if op & 0x10:
                self.push(self.pc), self.push(self.pc >> 8)
            self.pc = self.pc & 0xF800 | (op & 0xE0) << 3 | low
        elif n >= 4 and hi in (2, 3):                   # ADD, ADDC
            self._add(self._operand(op), self._carry() if hi == 3 else 0, False)
        elif n >= 4 and hi == 9:                        # SUBB
            self._add(self._operand(op), self._carry(), True)
        elif n >= 4 and hi in (4, 5, 6):                # ORL, ANL, XRL into A
            x = self._operand(op)
            s[ACC - 0x80] = acc | x if hi == 4 else acc & x if hi == 5 else acc ^ x
        elif n in (2, 3) and hi in (4, 5, 6):           # ... into direct
            a = self.fetch()
            x = acc if n == 2 else self.fetch()
            old = self.rd(a, latch=True)
            self.wr(a, old | x if hi == 4 else old & x if hi == 5 else old ^ x)
        elif n >= 4 and hi in (0, 1):                   # INC, DEC
            d = 1 if hi == 0 else -1
            if n == 4:
                s[ACC - 0x80] = (acc + d) & 0xFF
            elif n == 5:
                a = self.fetch()
                self.wr(a, self.rd(a, latch=True) + d)
            elif n < 8:
                i = self.iram[self._reg(n - 6)]
                self.iram[i] = (self.iram[i] + d) & 0xFF
            else:
                r = self._reg(n - 8)
                self.iram[r] = (self.iram[r] + d) & 0xFF
        elif op == 0x00:
            pass
        elif op == 0x02 or op == 0x12:                  # LJMP, LCALL
            target = self.fetch() << 8
            target |= self.fetch()
            if op == 0x12:
                self.push(self.pc), self.push(self.pc >> 8)
            self.pc = target
        elif op in (0x22, 0x32):                        # RET, RETI
            h = self.pop()
            self.pc = h << 8 | self.pop()
            if op == 0x32:
                self.in_isr = False
        elif op in (0x03, 0x13, 0x23, 0x33):            # RR RRC RL RLC
            c = self._carry()
            if op == 0x03:
                s[ACC - 0x80] = (acc >> 1 | acc << 7) & 0xFF
            elif op == 0x13:
                s[ACC - 0x80] = acc >> 1 | c << 7
                self._flag(7, acc & 1)
            elif op == 0x23:
                s[ACC - 0x80] = (acc << 1 | acc >> 7) & 0xFF
            else:
                s[ACC - 0x80] = (acc << 1 | c) & 0xFF
                self._flag(7, acc >> 7)
        elif op in (0x10, 0x20, 0x30):                  # JBC, JB, JNB
            b = self.fetch()
            v = self.bit_read(b, latch=op == 0x10)
            if op == 0x10 and v:
                self.bit_write(b, 0)
            self._branch(v != (op == 0x30))
        elif op in (0x40, 0x50):                        # JC, JNC
            self._branch(self._carry() != (op == 0x50))
        elif op in (0x60, 0x70):                        # JZ, JNZ
            self._branch((acc == 0) != (op == 0x70))
        elif op == 0x80:
            self._branch(True)
        elif op == 0x73:                                # JMP @A+DPTR
            self.pc = (acc + (s[DPH - 0x80] << 8 | s[DPL - 0x80])) & 0xFFFF
        elif op in (0x72, 0xA0, 0x82, 0xB0):            # ORL/ANL C,(/)bit
            v = self.bit_read(self.fetch())
            if op in (0xA0, 0xB0):
                v ^= 1
            c = self._carry()
            self._flag(7, c | v if op in (0x72, 0xA0) else c & v)
        elif op == 0xA2:
            self._flag(7, self.bit_read(self.fetch()))
        elif op == 0x92:
            self.bit_write(self.fetch(), self._carry())
        elif op == 0xB2:
            b = self.fetch()
            self.bit_write(b, not self.bit_read(b, latch=True))
        elif op in (0xC2, 0xD2):
            self.bit_write(self.fetch(), op == 0xD2)
        elif op in (0xB3, 0xC3, 0xD3):                  # CPL, CLR, SETB C
            self._flag(7, not self._carry() if op == 0xB3 else op == 0xD3)
        elif op == 0x74:
            s[ACC - 0x80] = self.fetch()
        elif op == 0x75:
            a = self.fetch()
            self.wr(a, self.fetch())
        elif op in (0x76, 0x77):
            self.iram[self.iram[self._reg(n - 6)]] = self.fetch()
        elif hi == 7 and n >= 8:
            self.iram[self._reg(n - 8)] = self.fetch()
        elif op == 0x85:                                # MOV direct,direct: source first
            src = self.fetch()
            self.wr(self.fetch(), self.rd(src))
        elif hi == 8 and n >= 6:                        # MOV direct,@Ri / Rn
            self.wr(self.fetch(), self._operand(op))
        elif hi == 0xA and n >= 6:                      # MOV @Ri / Rn,direct
            v = self.rd(self.fetch())
            self.iram[self.iram[self._reg(n - 6)] if n < 8 else self._reg(n - 8)] = v
        elif hi == 0xE and n >= 5:                      # MOV A,direct / @Ri / Rn
            s[ACC - 0x80] = self._operand(op)
        elif op == 0xF5:
            self.wr(self.fetch(), acc)
        elif hi == 0xF and n >= 6:                      # MOV @Ri / Rn,A
            self.iram[self.iram[self._reg(n - 6)] if n < 8 else self._reg(n - 8)] = acc
        elif op == 0x90:
            s[DPH - 0x80] = self.fetch()
            s[DPL - 0x80] = self.fetch()
        elif op == 0xA3:
            d = ((s[DPH - 0x80] << 8 | s[DPL - 0x80]) + 1) & 0xFFFF
            s[DPH - 0x80], s[DPL - 0x80] = d >> 8, d & 0xFF
        elif op == 0x93:
            s[ACC - 0x80] = self.code[(acc + (s[DPH - 0x80] << 8 | s[DPL - 0x80])) & 0xFFFF]
        elif op == 0x83:
            s[ACC - 0x80] = self.code[(acc + self.pc) & 0xFFFF]
        elif op == 0xE0:
            s[ACC - 0x80] = self.xram[self._xaddr()]
        elif op == 0xF0:
            self.xram[self._xaddr()] = acc
        elif op == 0xC0:
            self.push(self.rd(self.fetch()))
        elif op == 0xD0:
            v = self.pop()
            self.wr(self.fetch(), v)
        elif hi == 0xC and n >= 5:                      # XCH
            if n == 5:
                a = self.fetch()
                s[ACC - 0x80] = self.rd(a)
                self.wr(a, acc)
            else:
                i = self.iram[self._reg(n - 6)] if n < 8 else self._reg(n - 8)
                s[ACC - 0x80], self.iram[i] = self.iram[i], acc
        elif op in (0xD6, 0xD7):                        # XCHD
            i = self.iram[self._reg(n - 6)]
            v = self.iram[i]
            s[ACC - 0x80], self.iram[i] = acc & 0xF0 | v & 0x0F, v & 0xF0 | acc & 0x0F
        elif op == 0xC4:
            s[ACC - 0x80] = (acc << 4 | acc >> 4) & 0xFF
        elif op == 0xE4:
            s[ACC - 0x80] = 0
        elif op == 0xF4:
            s[ACC - 0x80] = acc ^ 0xFF
        elif op == 0xA4:                                # MUL
            r = acc * s[B - 0x80]
            s[ACC - 0x80], s[B - 0x80] = r & 0xFF, r >> 8
            self._flag(7, 0), self._flag(2, r > 0xFF)
        elif op == 0x84:                                # DIV
            d = s[B - 0x80]
            if d:
                s[ACC - 0x80], s[B - 0x80] = acc // d, acc % d
            self._flag(7, 0), self._flag(2, not d)
        elif op == 0xD4:                                # DA
            r = acc
            if r & 0x0F > 9 or s[PSW - 0x80] & 0x40:
                r += 6
            if r > 0x9F or self._carry():
                r += 0x60
            if r > 0xFF:
                self._flag(7, 1)
            s[ACC - 0x80] = r & 0xFF
        elif op in (0xB4, 0xB5) or hi == 0xB and n >= 6:    # CJNE
            if op == 0xB4:
                a, x = acc, self.fetch()
            elif op == 0xB5:
                a, x = acc, self.rd(self.fetch())
            else:
                a = self.iram[self.iram[self._reg(n - 6)] if n < 8 else self._reg(n - 8)]
                x = self.fetch()
            self._flag(7, a < x)
            self._branch(a != x)
        elif op == 0xD5:                                # DJNZ direct
            a = self.fetch()
            v = (self.rd(a, latch=True) - 1) & 0xFF
            self.wr(a, v)
            self._branch(v)
        elif hi == 0xD and n >= 8:                      # DJNZ Rn
            r = self._reg(n - 8)
            self.iram[r] = (self.iram[r] - 1) & 0xFF
            self._branch(self.iram[r])
        else:
            raise Fault(f"opcode {op:#x}")

    # ---- time ------------------------------------------------------------
    def _events(self):
        """Peripherals catch up with self.now"""
        s = self.sfr
        if self.tx_done_at is not None and self.now >= self.tx_done_at:
            self.tx.append(self.tx_byte)
            self.tx_done_at = None
            s[SCON - 0x80] |= 0x02              # TI
        if self.rx_queue and self.rx_at is None:
            self.rx_at = self.now + 10 * FSYS // 9600
        if self.rx_at is not None and self.now >= self.rx_at:
            b = self.rx_queue.pop(0)
            self.rx_at = self.rx_at + 10 * FSYS // 9600 if self.rx_queue else None
            if s[SCON - 0x80] & 0x10:           # REN: else nobody is listening
                if s[SCON - 0x80] & 0x01:       # the chip drops it, silently
                    self.rx_lost += 1
                else:
                    self.rx_buf = b
                    s[SCON - 0x80] |= 0x01
        if self.t0_at is not None and self.now >= self.t0_at:
            s[TCON - 0x80] |= 0x20              # TF0
            s[TH0 - 0x80] = s[TL0 - 0x80] = 0
            self.t0_at += 0x10000 * 12
        if self.wdt_on and self.now - self.fed_at > WDT_CLOCKS:
            self._reset("watchdog", bs=True)

    def _pending(self):
        """The vector of the interrupt the CPU would take now"""
        s = self.sfr
        ie = s[IE - 0x80]
        if ie & 0x80 and not self.in_isr:
            if ie & 0x02 and s[TCON - 0x80] & 0x20:
                return 0x0B
            if ie & 0x10 and s[SCON - 0x80] & 0x03:
                return 0x23
        return None

    def _interrupt(self):
        vector = self._pending()
        if vector is None:
            return False
        if vector == 0x0B:
            self.sfr[TCON - 0x80] &= ~0x20      # the hardware clears TF0
        self.push(self.pc), self.push(self.pc >> 8)
        self.pc, self.in_isr = vector, True
        self.now += 4                           # the LCALL the hardware makes
        return True

    def _skip(self, limit):
        """Nothing to do until a peripheral says so: go there"""
        ahead = [t for t in (self.tx_done_at, self.rx_at, self.t0_at, limit) if t is not None]
        if self.wdt_on:
            ahead.append(self.fed_at + WDT_CLOCKS + 1)
        self.now = max(self.now, min(ahead))

    def run(self, ms):
        end = self.now + int(ms * MS)
        while self.now < end:
            self._events()
            if self._interrupt():
                self.idle = False
                continue
            if self.idle:
                self._skip(end)
                continue
            before, resets = self.pc, len(self.resets)
            op = self.fetch()
            self.now += CLOCKS[op]
            self._execute(op)
            if self.pc == before and len(self.resets) == resets:    # "while (x);"
                self._events()
                if self._pending() is None:
                    self._skip(end)


class PowerCut(Exception):
    """Raised out of Chip.run() when cut_after is used up"""
