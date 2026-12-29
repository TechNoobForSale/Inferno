#!/usr/bin/env python3
"""The crossbar between CPU, GPU and RAM runs at 600 instead of 532 MHz while the RAM is at its highest level.

usage: bake_crossbar.py [--name TEXT] [--mhz 600] Image Image.out kallsyms.txt LLVM_BIN_DIR

Image must come from bake.py --fast --capped (gpu/bake_gpu.py and heat/bake_heat.py may have changed it too). The start, sleep and
all other RAM levels keep Samsung's clocks, so 600 MHz comes on together with the RAM step after the boot, and somebody who limits
the RAM to 1552 MHz has 532 MHz again. No table changes: cave_crossbar.S slows BUS1_PLL down while nobody else uses it, and gives
it back before anybody else gets it. Every place is compared with its old content first, so any other image is refused.
"""
import argparse, hashlib, os, struct, subprocess, sys, tempfile

BASE = 0xffffffc000205000
CAVES = {'.text': (0xffffffc000209640, 0xffffffc000209800), '.text.first': (0xffffffc00020f740, 0xffffffc00020f800)}      # unused padding
ROW, CCI = 0xffffffc001543c38, 0xffffffc001543f10                     # aclk_ccore_532[0] and its source
CALLS = 0xffffffc000843288, 0xffffffc0008433f0                        # exynos7_devfreq_mif_set_freq(): the crossbar's two steps
SAME = 0xffffffc00084472c                                             # exynos7_devfreq_mif_target(): compares old and new speed
GO, OUT = SAME + 8, 0xffffffc0008447ec
BUS1_CLK, TOPC, MUX_LOCK = 0xffffffc001543308, 0xffffff80f8100000, 0xffffffc001a36030    # devfreq_mif_clk[8].clk

ap = argparse.ArgumentParser(usage=__doc__)
ap.add_argument('--name')
ap.add_argument('--mhz', type=int, default=600)
ap.add_argument('files', nargs=4)
arg = ap.parse_args()
src, out, kallsyms, llvm = arg.files
assert 536 <= arg.mhz <= 600 and arg.mhz % 4 == 0, '536 to 600 MHz in steps of 4. 668 MHz froze in 3DMark'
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

# ---- the things the new code relies on -------------------------------------
assert text(struct.unpack('<Q', get(BUS1_CLK - 8, 8))[0]) == b'bus1_pll'
assert get(ROW, 32) == q(0, 532000000, 0, CCI) and get(CCI, 24) == q(CCI + 16, 1) + struct.pack('<2I', 22, 9)
assert get(0xffffffc00129b5f8, 16) == q(TOPC, 0x10570), 'mapping of the clock registers'
word = lambda va: struct.unpack('<I', get(va, 4))[0]
assert [word(x) for x in (0xffffffc000833bc0, 0xffffffc000833bc4, 0xffffffc000833be0, 0xffffffc000833bfc)] == [0xf0009015, 0x910002b5, 0x9100c2b5, 0xf9003275], 'lock of the switches'
assert word(sym['__clk_enable'] + 0x34) == 0xb9405260 and word(sym['__clk_enable'] + 0x54) == 0xf9400a60, 'struct clk'

# ---- the code -------------------------------------------------------------
here = os.path.dirname(os.path.abspath(__file__))
names = 'clk_enable_lock clk_enable_unlock samsung_composite_pll_enable samsung_composite_pll_disable _raw_spin_lock_irqsave _raw_spin_unlock_irqrestore __udelay'
ext = {n: sym[n] for n in names.split()}
ext.update(ccore_set_freq=sym['exynos7_devfreq_ccore_set_freq.isra.4'], bus1_ptr=BUS1_CLK, target_go=GO, target_out=OUT)
added = 0
with tempfile.TemporaryDirectory() as d:
    R = lambda *c: subprocess.run([os.path.join(llvm, c[0]), *c[1:]], check=True, capture_output=True, text=True).stdout
    R('clang', '-target', 'aarch64-linux-gnu', '-c', *['-D%s=%#x' % x for x in dict(FAST_M=arg.mhz // 4, TOPC=TOPC, MUX_LOCK=MUX_LOCK).items()], here + '/cave_crossbar.S', '-o', d + '/c.o')
    open(d + '/c.ld', 'w').write('SECTIONS { %s /DISCARD/ : { *(.note*) } }' % ' '.join('%s %#x : { *(%s) }' % (n, a, n) for n, (a, _) in CAVES.items()))
    R('ld.lld', '-T', d + '/c.ld', '-e', 'new_ccore', *['--defsym=%s=%#x' % x for x in ext.items()], d + '/c.o', '-o', d + '/c.elf')
    new = {l.split()[2]: int(l.split()[0], 16) for l in R('llvm-nm', d + '/c.elf').splitlines()}
    for n, (start, end) in CAVES.items():
        R('llvm-objcopy', '-O', 'binary', '-j', n, d + '/c.elf', d + '/c.bin')
        code = open(d + '/c.bin', 'rb').read(); added += len(code)
        assert start + len(code) <= end and get(start - 8, end - start + 8) == bytes(end - start + 8), 'the padding is in use, or too small for %d bytes' % len(code)
        put(start, bytes(len(code)), code, 'padding')
jump = lambda va, to, op: struct.pack('<I', op | to - va >> 2 & 0x3ffffff)
B, BL = 0x14000000, 0x94000000
for va in CALLS: put(va, jump(va, ext['ccore_set_freq'], BL), jump(va, new['new_ccore'], BL), 'crossbar call')
assert word(GO - 4) == 0x540005e0, 'the branch behind the comparison'
put(SAME, struct.pack('<I', 0xeb0002ff), jump(SAME, new['same_level'], B), 'same speed')
ENABLE = ext['samsung_composite_pll_enable']
put(ENABLE, struct.pack('<I', 0xb9407403), jump(ENABLE, new['new_pll_enable'], B), 'PLL on')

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
print('%d bytes changed, %d of new code, crossbar %d MHz with the RAM at %d MHz' % (sum(a != b for a, b in zip(I, orig)), added, arg.mhz, top // 1000))
print(hashlib.sha256(I).hexdigest(), out)
