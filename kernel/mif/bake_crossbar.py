#!/usr/bin/env python3
"""The crossbar between CPU, GPU and RAM runs at 668 instead of 532 MHz while the RAM is at its highest level.

usage: bake_crossbar.py [--name TEXT] Image Image.out kallsyms.txt LLVM_BIN_DIR

Image must come from bake.py --fast --capped (gpu/bake_gpu.py and heat/bake_heat.py may have changed it too). The start, sleep and
all other RAM levels keep Samsung's clocks, so 668 MHz comes on together with the RAM step after the boot, and somebody who limits
the RAM to 1552 MHz has 532 MHz again. Every place is compared with its old content first, so any other image is refused.
"""
import argparse, hashlib, os, struct, subprocess, sys, tempfile

BASE = 0xffffffc000205000
CAVE, CAVE_END = 0xffffffc00020f740, 0xffffffc00020f800
ROW, WAY = 0xffffffc001543c38, 0xffffffc001543f28                     # aclk_ccore_532[0], Samsung's own unused source list for BUS1_PLL
CALL = 0xffffffc0008433f0                                             # exynos7_devfreq_mif_set_freq(): the crossbar goes up, last step
BUS1_CLK, BUS1_CON = 0xffffffc001543308, 0xffffff80f8100120          # devfreq_mif_clk[8].clk, the PLL's register

ap = argparse.ArgumentParser(usage=__doc__)
ap.add_argument('--name')
ap.add_argument('files', nargs=4)
arg = ap.parse_args()
src, out, kallsyms, llvm = arg.files
I = bytearray(open(src, 'rb').read()); orig = bytes(I)
def get(va, n): return bytes(I[va - BASE:va - BASE + n])
def put(va, old, new, what):
    assert len(old) == len(new) and get(va, len(old)) == old, '%s: unexpected content at %#x: %s' % (what, va, get(va, len(old)).hex())
    I[va - BASE:va - BASE + len(new)] = new
def text(va): return bytes(I[va - BASE:I.index(0, va - BASE)])
q = lambda *v: struct.pack('<%dQ' % len(v), *v)
sym = {}
for l in open(kallsyms):
    a, _, n = l.split()[:3]
    sym.setdefault(n, int(a, 16))

# ---- the image has a RAM step, and starts below it ------------------------
top, = struct.unpack('<Q', get(0xffffffc001543808, 8))
assert 1744000 <= top <= 1904000 and get(0xffffffc001543820, 8) == q(1552000), 'no RAM step in this image'
assert get(0xffffffc001547b90, 8) == q(1552000), 'the image must start at 1552 MHz (--capped)'

# ---- the table ------------------------------------------------------------
assert get(WAY, 24) == q(WAY + 16, 1) + struct.pack('<2I', 22, 8) and text(struct.unpack('<Q', get(BUS1_CLK - 8, 8))[0]) == b'bus1_pll'
assert get(ROW + 32, 32) == q(1, 532000000, 0, 0xffffffc001543f10)
put(ROW, q(0, 532000000, 0, 0xffffffc001543f10), q(0, 668000000, 0, WAY), 'crossbar row 0')
assert get(0xffffffc00129b5f8, 16) == q(0xffffff80f8100000, 0x10570), 'mapping of the clock registers'

# ---- the code -------------------------------------------------------------
here = os.path.dirname(os.path.abspath(__file__))
ext = {n: sym[n] for n in ('clk_prepare', 'clk_enable', 'clk_disable', 'clk_unprepare', '__udelay')}
ext.update(ccore_set_freq=sym['exynos7_devfreq_ccore_set_freq.isra.4'], bus1_clk=BUS1_CLK)
with tempfile.TemporaryDirectory() as d:
    R = lambda *c: subprocess.run([os.path.join(llvm, c[0]), *c[1:]], check=True, capture_output=True, text=True).stdout
    R('clang', '-target', 'aarch64-linux-gnu', '-c', '-DBUS1_CON=%#x' % BUS1_CON, here + '/cave_crossbar.S', '-o', d + '/c.o')
    R('ld.lld', '-Ttext=%#x' % CAVE, '-e', '%#x' % CAVE, *['--defsym=%s=%#x' % x for x in ext.items()], d + '/c.o', '-o', d + '/c.elf')
    R('llvm-objcopy', '-O', 'binary', '-j', '.text', d + '/c.elf', d + '/c.bin')
    code = open(d + '/c.bin', 'rb').read()
assert CAVE + len(code) <= CAVE_END and get(CAVE - 16, CAVE_END - CAVE + 16) == bytes(CAVE_END - CAVE + 16), 'the padding is in use'
put(CAVE, bytes(len(code)), code, 'padding')
bl = lambda va, to: struct.pack('<I', 0x94000000 | to - va >> 2 & 0x3ffffff)
put(CALL, bl(CALL, ext['ccore_set_freq']), bl(CALL, CAVE), 'crossbar call')

# ---- the name, as in gpu/bake_gpu.py --------------------------------------
if arg.name:
    name = arg.name.encode(); assert b' ' not in name[:8] and len(name) < 60
    uts, banner = 0xffffffc0012c06fe, 0xffffffc000a88078
    old = text(uts); assert old.startswith(b'3.10.61-')
    put(uts, get(uts, 65), name.ljust(65, b'\0'), 'name')
    line = text(banner); size = len(line) + 1; assert line.count(old) == 1
    while I[banner - BASE + size] == 0 and size < 150: size += 1
    line = line.replace(old, name); assert len(line) < size, 'name too long'
    put(banner, get(banner, size), line.ljust(size, b'\0'), 'name')

open(out, 'wb').write(I)
print('%d bytes changed, %d of new code, crossbar 668 MHz with the RAM at %d MHz' % (sum(a != b for a, b in zip(I, orig)), len(code), top // 1000))
print(hashlib.sha256(I).hexdigest(), out)
