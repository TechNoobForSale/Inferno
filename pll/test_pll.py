"""Host-only checks against GPU772. Never contacts a device."""
import hashlib
import os
import re
from pathlib import Path
import struct
import unittest

from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE, UC_HOOK_MEM_READ
from unicorn import UC_PROT_READ, UC_PROT_EXEC
from unicorn.arm64_const import (
    UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
    UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X19, UC_ARM64_REG_X29,
    UC_ARM64_REG_SP, UC_ARM64_REG_LR, UC_ARM64_REG_PC,
)

import build
from decode import decode


SOURCE = Path(os.environ.get("GPU772", "Insomniac-Kernel-Zero-G928F-GPU772.img"))
DATA, DEVICE, PARENT, TOPC = 0x2000000, 0x2001038, 0x2002000, 0x2003000
BUFFER, STACK, STOP = 0x2005000, 0x2007000, 0x2008000
LOCKED = 0xa1840300
PARENT_SEL = 0x110000
SETTLED = 0x100000


def sign_extend(value, width):
    sign = 1 << (width - 1)
    return (value ^ sign) - sign


def references(kernel):
    # GPU772 .text through __start_rodata, then _sinittext through _einittext.
    for start, end in [(0, 0x883000), (0x1045980, 0x108f018)]:
        for pc in range(start, end, 4):
            word = struct.unpack_from("<I", kernel, pc)[0]
            if word & 0x7c000000 == 0x14000000:  # B, BL
                target = pc + 4 * sign_extend(word & 0x3ffffff, 26)
            elif (word & 0xff000010 == 0x54000000 or word & 0x7e000000 == 0x34000000
                  or word & 0x3b000000 == 0x18000000):  # B.cond, CBZ/NZ, literals
                target = pc + 4 * sign_extend((word >> 5) & 0x7ffff, 19)
            elif word & 0x7e000000 == 0x36000000:  # TBZ/NZ
                target = pc + 4 * sign_extend((word >> 5) & 0x3fff, 14)
            elif word & 0x1f000000 == 0x10000000:  # ADR or ADRP
                imm = ((word >> 5) & 0x7ffff) << 2 | ((word >> 29) & 3)
                offset = sign_extend(imm, 21)
                if word >> 31:
                    if (pc & ~4095) + offset * 4096 == 0x2000:
                        yield pc, "page"
                    continue
                target = pc + offset
            else:
                continue
            if 0x2d00 <= target < 0x3000:
                yield pc, hex(target)


class Readback(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.original = SOURCE.read_bytes()
        cls.image = build.build(cls.original)
        cls.kernel = memoryview(cls.image)[build.PAGE:]

    def test_alignment_padding(self):
        kernel = self.original[build.PAGE:build.PAGE + 21056828]
        self.assertEqual(kernel[0x2c88:0x3000], bytes(0x378))
        count = struct.unpack_from("<Q", kernel, 0xc22800)[0]
        self.assertEqual(count, 66077)
        symbols = struct.unpack_from(f"<{count}Q", kernel, 0xba1700)
        start = build.BASE + 0x2d00
        end = build.BASE + 0x3000
        self.assertIn(end, symbols)
        self.assertFalse(any(start <= addr < end for addr in symbols))
        self.assertLess(end, build.BASE + 0x1045980)  # _sinittext
        self.assertEqual(list(references(kernel)), [])
        # All absolute pointers in this interval share their upper six bytes.
        suffix = struct.pack("<Q", start)[2:]
        for match in re.finditer(re.escape(suffix), kernel):
            addr = struct.unpack_from("<Q", kernel, match.start() - 2)[0]
            self.assertFalse(start <= addr < end, hex(match.start() - 2))

    def test_patch_bounds(self):
        self.assertEqual(len(self.image), 29360128)
        self.assertEqual(hashlib.sha256(self.image).hexdigest(),
                         "a05a287b85e957067162dd86a8143d94e41afeefe1ea3b927eb5f60110d179e2")
        for start, end in [(0, 0x3500), (0x3710, 0x133f148), (0x133f150, len(self.image))]:
            self.assertEqual(self.original[start:end], self.image[start:end])
        with self.assertRaises(ValueError):
            build.build(self.image)
        attrs = struct.unpack_from("<Q", self.kernel, 0x133e948)[0] - build.BASE
        entries = struct.unpack_from("<10Q", self.kernel, attrs)
        self.assertEqual(entries[:8], struct.unpack_from("<8Q", self.kernel, 0x133e950))
        self.assertEqual(entries[-1], 0)
        name, mode, show, store = struct.unpack_from("<4Q", self.kernel, entries[8] - build.BASE)
        self.assertEqual((mode, show, store), (0o400, build.BASE + 0x2d00, 0))
        offset = name - build.BASE
        self.assertEqual(self.kernel[offset:offset + 12], b"mif_pll_raw\0")

    def run_callback(self, fault=None):
        cpu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        # All code and registers are read-only to the emulated CPU.
        cpu.mem_map(0, 0x900000, UC_PROT_READ | UC_PROT_EXEC)
        cpu.mem_write(0, bytes(self.kernel[:0x900000]))
        cpu.mem_map(DATA, 0x5000, UC_PROT_READ)
        cpu.mem_map(BUFFER, 0x2000)
        # Exercise GPU772 dev_attr_show and dev_get_drvdata with synthetic
        # device objects. Translate the linked show pointer to emulator space.
        attribute = DATA + 0x800
        cpu.mem_write(attribute + 16, struct.pack("<Q", build.SHOW))
        cpu.mem_write(DEVICE, struct.pack("<Q", PARENT))
        cpu.mem_write(PARENT + 8, struct.pack("<Q", PARENT + 0x100))
        cpu.mem_write(PARENT + 0x198, struct.pack("<Q", 0 if fault == "missing" else DATA))
        cpu.mem_write(DATA + 8, struct.pack("<Q", 0 if fault == "wrong_device" else DEVICE - 0x38))
        cpu.mem_write(DATA + 0x68, bytes([fault != "initializing"]))
        cpu.mem_write(DATA + 0x70, struct.pack("<Q", 0 if fault == "unmapped" else TOPC))
        cpu.mem_write(TOPC + 0x150, struct.pack("<I", LOCKED))
        cpu.mem_write(TOPC + 0x214, struct.pack("<I", PARENT_SEL))
        status = SETTLED | (1 << 24) if fault == "switch" else SETTLED
        cpu.mem_write(TOPC + 0x414, struct.pack("<I", status))
        cpu.mem_write(TOPC + 0x1008, struct.pack("<I", 0x10000 if fault == "pause" else 0))
        cpu.reg_write(UC_ARM64_REG_X0, DEVICE + 0x10)
        cpu.reg_write(UC_ARM64_REG_X1, attribute)
        cpu.reg_write(UC_ARM64_REG_X2, BUFFER)
        cpu.reg_write(UC_ARM64_REG_SP, STACK)
        cpu.reg_write(UC_ARM64_REG_LR, STOP)
        saved = list(range(UC_ARM64_REG_X19, UC_ARM64_REG_X19 + 10)) + [UC_ARM64_REG_X29]
        for reg in saved:
            cpu.reg_write(reg, reg + 100)
        calls = []
        reads = []

        def watch_read(uc, access, address, size, value, user_data):
            self.assertEqual(size, 4)
            self.assertEqual(calls[-1], 0x87bf70)
            reads.append(address - TOPC)
            if fault == "change" and len(reads) == 5:
                uc.mem_write(TOPC + 0x150, bytes(4))
            if fault == "late_pause" and len(reads) == 8:
                uc.mem_write(TOPC + 0x1008, struct.pack("<I", 0x20000))

        def invoke(uc, address, size, user_data):
            if (0x2d00 <= address < 0x2e1c or 0x36f93c <= address <= 0x36f988
                    or 0x37274c <= address <= 0x372764):
                return
            calls.append(address)
            arg = uc.reg_read(UC_ARM64_REG_X0)
            self.assertEqual(uc.reg_read(UC_ARM64_REG_SP) % 16, 0)
            if address in (0x87bf70, 0x87c008):
                self.assertEqual(arg, DATA + 0x28)
                result = int(fault != "busy")
            elif address == 0x29002c:
                self.assertEqual(calls[-2], 0x87c008)
                self.assertEqual(arg, BUFFER)
                self.assertEqual(uc.reg_read(UC_ARM64_REG_X1), 64)
                fmt = uc.mem_read(uc.reg_read(UC_ARM64_REG_X2), len(build.FORMAT))
                self.assertEqual(fmt, build.FORMAT)
                words = tuple(uc.reg_read(r) for r in (UC_ARM64_REG_X3, UC_ARM64_REG_X4, UC_ARM64_REG_X5))
                line = bytes(fmt[:-1]) % words
                uc.mem_write(BUFFER, line)
                result = len(line)
            else:
                self.fail(f"Unexpected branch {address:#x}")
            uc.reg_write(UC_ARM64_REG_X0, result)
            uc.reg_write(UC_ARM64_REG_PC, uc.reg_read(UC_ARM64_REG_LR))

        cpu.hook_add(UC_HOOK_CODE, invoke)
        cpu.hook_add(UC_HOOK_MEM_READ, watch_read, begin=TOPC, end=TOPC + 8191)
        cpu.emu_start(0x36f93c, STOP, count=140)
        self.assertEqual(cpu.reg_read(UC_ARM64_REG_PC), STOP)
        self.assertEqual(cpu.reg_read(UC_ARM64_REG_SP), STACK)
        for reg in saved:
            self.assertEqual(cpu.reg_read(reg), reg + 100)
        locked = fault not in ("missing", "wrong_device", "initializing", "busy")
        self.assertEqual(calls.count(0x87c008), int(locked))
        if not locked or fault == "unmapped":
            self.assertFalse(reads)
        if fault:
            self.assertNotIn(0x29002c, calls)
        else:
            self.assertEqual(reads, [0x1008, 0x414, 0x214, 0x150, 0x150, 0x214, 0x414, 0x1008])
            self.assertEqual(cpu.mem_read(BUFFER, 27), b"a1840300 00110000 00100000\n")
        return struct.unpack("<q", struct.pack("<Q", cpu.reg_read(UC_ARM64_REG_X0)))[0]

    def test_emulated_show(self):
        self.assertEqual(self.run_callback(), 27)
        for fault in ("missing", "wrong_device", "initializing", "unmapped"):
            self.assertEqual(self.run_callback(fault), -19)
        for fault in ("busy", "pause", "late_pause", "switch", "change"):
            self.assertEqual(self.run_callback(fault), -11)

    def test_all_pll_rows(self):
        for row in range(19):
            hz, p, m, s, _ = struct.unpack_from("<QIIII", self.kernel, 0x133ae48 + 24 * row)
            con = 0xa0000000 | (m << 16) | (p << 8) | s
            self.assertEqual(decode(f"{con:08x} 00110000 00100000"), hz)

    def test_invalid_snapshots(self):
        for con, sel, stat in [(LOCKED, PARENT_SEL, SETTLED | (x << 24)) for x in range(1, 16)] + [
                (LOCKED, 1 << 16, SETTLED), (LOCKED, 1 << 20, SETTLED),
                (LOCKED, PARENT_SEL, 0), (LOCKED ^ (1 << 29), PARENT_SEL, SETTLED),
                (LOCKED ^ (1 << 31), PARENT_SEL, SETTLED), (0xa1840000, PARENT_SEL, SETTLED)]:
            with self.assertRaises(ValueError):
                decode(f"{con:08x} {sel:08x} {stat:08x}")
        with self.assertRaises(ValueError):
            decode("partial")


if __name__ == "__main__":
    unittest.main()
