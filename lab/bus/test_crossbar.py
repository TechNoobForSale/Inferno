#!/usr/bin/env python3
"""Runs crossbar.ko with the kernel's own crossbar and RAM switching code in the emulator.

usage: test_crossbar.py Image kallsyms.txt crossbar.ko      (needs unicorn, pyelftools)
"""
import os, sys
from elftools.elf.elffile import ELFFile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + '/../../kernel')
import emu

image, kallsyms, ko = sys.argv[1:4]
k = emu.Kernel(image, kallsyms); u = k.u
MOD, OUT, TOPC, CCORE = 0xffffffbffc000000, 0xffffffbffd000000, 0xffffff80f8100000, 0xffffff80f8110000
u.mem_map(MOD, 0x10000); u.mem_map(OUT, 0x1000); u.mem_map(TOPC, 0x4000); u.mem_map(CCORE, 0x4000)
for a in range(emu.STACK, emu.STACK + 0x10000, 0x4000): u.mem_write(a + 8, b'\xff' * 8)          # thread_info.addr_limit

# ---- load the module ------------------------------------------------------
elf = ELFFile(open(ko, 'rb')); secs = list(elf.iter_sections()); at, stubs, p = {}, {}, MOD
for i, s in enumerate(secs):
    if s['sh_flags'] & 2 and s['sh_size']:
        at[i] = p; u.mem_write(p, s.data() if s['sh_type'] != 'SHT_NOBITS' else bytes(s['sh_size'])); p = p + s['sh_size'] + 0xfff & ~0xfff
symtab = elf.get_section_by_name('.symtab'); local = {y.name: at[y['st_shndx']] + y['st_value'] for y in symtab.iter_symbols() if y['st_shndx'] in at}
def value(i):
    y = symtab.get_symbol(i)
    if y['st_shndx'] != 'SHN_UNDEF': return at[y['st_shndx']] + y['st_value']
    return stubs.setdefault(y.name, OUT + 16 * len(stubs))
for s in secs:
    if s['sh_type'] != 'SHT_RELA' or s['sh_info'] not in at: continue
    for r in s.iter_relocations():
        P, V, t = at[s['sh_info']] + r['r_offset'], value(r['r_info_sym']) + r['r_addend'], r['r_info_type']
        if t == 257: k.w64(P, V); continue
        ins = k.r32(P)
        if t in (282, 283): d = V - P >> 2; assert -(1 << 25) <= d < 1 << 25; k.w32(P, ins & 0xfc000000 | d & 0x3ffffff)
        elif t == 275: d = (V >> 12) - (P >> 12); k.w32(P, ins & 0x9f00001f | (d & 3) << 29 | (d >> 2 & 0x7ffff) << 5)
        elif t in (277, 278, 284, 285, 286): k.w32(P, ins & ~(0xfff << 10) | (V & 0xfff) >> {277: 0, 278: 0, 284: 1, 285: 2, 286: 3}[t] << 10)
        else: raise SystemExit('relocation %d' % t)

# ---- the clock registers as Samsung's tables want them --------------------
ON, LOCK = 1 << 31 | 1 << 29, 1 << 29
def pll(off, m, p, s=0): k.w32(TOPC + off, ON | m << 16 | p << 8 | s)
pll(0x110, 200, 3); pll(0x120, 167, 6); pll(0x100, 133, 6); pll(0x130, 234, 6, 1)               # 1600, 668, 532, 468
TOP = k.r64(0xffffffc001543808); assert TOP > 1552000
def ram(khz): pll(0x150, khz // 4000, 3) if khz % 8000 == 0 or khz == TOP else pll(0x150, khz // 1000, 6, 1)
k.w32(TOPC + 0x200, 0x101 | 2 << 16); k.w32(TOPC + 0x208, 0x8802); k.w32(TOPC + 0x600, 0); k.w32(CCORE + 0x600, 1)
SRC = {7: 0, 8: 1, 9: 2, 10: 3, 11: 4, 12: 5, 13: 6, 14: 7, 15: 8, 16: 9, 17: 10, 18: 11}        # clock number in the driver -> mux value
HZ = {0: 400, 1: 668, 2: 532, 3: 468}
CON, NAME, refs, slow = {0: 0x110, 1: 0x120, 2: 0x100, 3: 0x130}, ['bus0_pll', 'bus1_pll', 'cci_pll', 'mfc_pll'], [1, 0, 1, 0], {'lock': True}
def flip(n, by):
    """what clk_enable() and clk_disable() do with a PLL: Samsung's driver does not wait until it is steady"""
    refs[n] += by; assert refs[n] >= 0, NAME[n]
    con, mux = k.r32(TOPC + CON[n]), k.r32(TOPC + 0x200)
    if refs[n]: k.w32(TOPC + CON[n], con | 1 << 31); k.w32(TOPC + 0x200, mux | 1 << 4 * n)
    else: k.w32(TOPC + 0x200, mux & ~(1 << 4 * n)); k.w32(TOPC + CON[n], con & ~ON)
def steady():
    for n in range(4):
        if refs[n] and slow['lock'] is not None: k.w32(TOPC + CON[n], k.r32(TOPC + CON[n]) | LOCK)
for n in (1, 3): k.w32(TOPC + CON[n], k.r32(TOPC + CON[n]) & ~ON)                                # as on the phone, 29 December
def source(sel):
    assert k.r32(TOPC + CON[sel & 3]) >> 31 and k.r32(TOPC + 0x200) >> 4 * (sel & 3) & 1, 'the crossbar has no clock'
    return (HZ[sel & 3] if sel & 3 != 1 else (k.r32(TOPC + 0x120) >> 16 & 1023) * 4) * 1000000 >> (sel >> 2)
def crossbar(): return source(k.r32(TOPC + 0x208) & 15) // ((k.r32(TOPC + 0x600) & 15) + 1) / 1e6

# ---- the kernel's clock functions, on these registers ---------------------
CLK = 0xffffffc001543280; fast, at_top = [], {'on': False}     # every crossbar clock on the way
for i in range(29): k.w64(CLK + 16 * i + 8, 0xc10c0000 + i)
def num(c): assert 0 <= c - 0xc10c0000 < 29, hex(c); return c - 0xc10c0000
def parent(c, p, *_):
    if num(c) == 22:
        old, new = k.r32(TOPC + 0x208) & 15, SRC[num(p)]
        if old == new: return 0
        flip(new & 3, 1)
        if at_top['on']: assert k.r32(TOPC + CON[new & 3]) & LOCK, 'the source is not steady yet'
        steady(); k.w32(TOPC + 0x208, k.r32(TOPC + 0x208) & ~15 | new); fast.append(crossbar()); flip(old & 3, -1)
    return 0
def rate(c, hz, *_):
    c = num(c)
    if c == 23:
        sel = k.r32(TOPC + 0x208) & 15; src = HZ[sel & 3] * 1000000 >> (sel >> 2); div = -(-src // hz); assert 1 <= div <= 16
        k.w32(TOPC + 0x600, k.r32(TOPC + 0x600) & ~15 | div - 1); fast.append(crossbar())
    else: assert c == 20, c
    return 0
k.hook('clk_set_parent', parent); k.hook('clk_set_rate', rate); k.hook('clk_get_rate', lambda *_: 0)

DATA, OPP, ROWS = k.alloc(0x200), 0xffffffc001543800, 0xffffffc001543c38
k.w64(0xffffffc001a36648, DATA); k.w64(DATA + 0x148, k.sym['exynos7_devfreq_mif_set_freq']); k.w64(DATA + 0x10, 0xdd)
LV = [k.r64(OPP + 24 * i + 8) for i in range(13)]
rows = lambda: bytes(u.mem_read(ROWS, 32 * 13)); stock = rows()
volt = {'uv': 900000, 'stuck': False}
OWN = {0: 900000, 1: 837500, 2: 756250, 3: 700000}
for i in range(13): k.w64(OPP + 24 * i + 16, OWN.get(i, 650000))
k.w32(DATA + 0x11c, 900000); k.w64(DATA + 0x18, 900000); log = []
def set_uv(vdd, uv, most, *_):
    assert vdd == 0xdd and k.own and 500000 <= uv <= 937500 and uv <= most <= uv + 12500, (hex(vdd), uv, most)
    if not volt['stuck']: volt['uv'] = uv
    log.append((uv, crossbar())); return 0

text, said, proc, seen = [], [], {}, []
def cstr(a): return bytes(u.mem_read(a, 256)).split(b'\0')[0].decode()
def seq_printf(m, f, *a):
    import re
    f, out, i = cstr(f), '', 0
    if f.count('%') > 5:                                              # more arguments than registers: the rest is on the stack
        sp = u.reg_read(emu.UC_ARM64_REG_SP); a = list(a) + [k.r64(sp + 8 * j) for j in range(8)]
    for part in re.split(r'(%\d*(?:llu|lu|u|d|s|08x))', f):
        if part.startswith('%'):
            x = a[i]; i += 1
            part = cstr(x) if part == '%s' else ('%08x' if 'x' in part else '%d') % (x & 0xffffffff)
        out += part
    text.append(out); return 0
def remap(pa, size, *_): seen.append('map'); assert size == 0x1000; return {0x10570000: TOPC, 0x105b0000: CCORE}[pa]
def proc_make(name, mode, par, ops, data): assert cstr(name) == 'crossbar' and mode & 0o777 == 0o600; proc['ops'] = ops; return 1
def pll_get(dev, name): return 0xc20c0000 + NAME.index(cstr(name))
def pll_do(by): return lambda c, *_: flip(c - 0xc20c0000, by) or 0
def notifier(on): return lambda nb, *_: proc.update(sleep=on and k.r64(nb)) or 0
def copy(to, src, n): u.mem_write(to, bytes(u.mem_read(src, n))); return 0
def sscanf(s, f, *a):
    n = 0
    for v in cstr(s).split()[:cstr(f).count('%')]:
        if not v.isdigit(): break
        k.w32(a[n], int(v) & 0xffffffff); n += 1
    return n
for name, f in dict(printk=lambda *a: said.append(cstr(a[0])) or 0, kallsyms_lookup_name=lambda n, *_: k.sym.get(cstr(n), 0), seq_printf=seq_printf, __ioremap=remap,
                    __iounmap=lambda *_: seen.append('unmap') or 0, proc_create_data=lambda *a: proc_make(*a[:5]), remove_proc_entry=lambda *_: proc.clear() or 0,
                    __copy_from_user=lambda *a: copy(*a[:3]), sscanf=lambda *a: sscanf(*a[:4]), regulator_get_voltage=lambda r, *_: volt['uv'],
                    clk_get=lambda d, n, *_: pll_get(d, n), clk_put=lambda *_: 0, clk_prepare=lambda *_: 0, clk_unprepare=lambda *_: 0, clk_enable=pll_do(1), clk_disable=pll_do(-1),
                    usleep_range=lambda *_: steady() or 0, register_pm_notifier=notifier(True), unregister_pm_notifier=notifier(False),
                    memset=lambda a, c, n, *_: u.mem_write(a, bytes([c & 255]) * n) or a).items():
    if name in stubs: k.hook(stubs[name], f)
def quiet(on):
    def f(*_): quiet.held = on; return 0
    return f
for n in ('DisablePhyCgEn', 'RestorePhyCgEn'): k.hook(n, lambda *_: 0)
k.hook('regulator_set_voltage', lambda *a: set_uv(*a[:3])); k.hook('regulator_get_voltage', lambda *_: volt['uv'])
k.hook('clk_enable_lock', quiet(True)); k.hook('clk_enable_unlock', quiet(False))
k.hook(stubs['mutex_lock'], k.hooks[k.sym['mutex_lock']]); k.hook(stubs['mutex_unlock'], k.hooks[k.sym['mutex_unlock']])

def write(s):
    a = k.alloc(64); u.mem_write(a, s.encode() + b'\0'); at_top['on'] = True; r = k.call(local['store'], 0, a, len(s), 0); at_top['on'] = False; assert not k.own; return r - (1 << 64) if r >> 63 else r
def read(): text.clear(); assert k.call(local['show'], 0, 0) == 0; return ''.join(text)
cur = 1
def go(new):
    """the crossbar part of exynos7_devfreq_mif_set_freq(), in Samsung's order: slower first, faster last"""
    global cur
    safe = 4 if cur <= 4 and new <= 4 else 7; f = 'exynos7_devfreq_ccore_set_freq.isra.4'; steps = []
    def ccore(a, b): k.call(f, a, b); steps.append(crossbar())
    if safe >= cur and safe >= new and not cur <= 4: ccore(cur, safe)
    elif safe >= cur and safe >= new: ccore(cur, safe)
    elif cur <= new: ccore(cur, new)
    if safe >= cur and safe >= new: ccore(safe, new)
    elif cur > new: ccore(cur, new)
    cur = new; k.w64(DATA + 0x120, LV[new]); ram(LV[new]); return steps
WANT = [532, 532, 468, 400, 334, 334, 266, 200, 167, 167, 133, 100, 100]
def bus1(part): return (k.r32(TOPC + 0x120) >> 16 & 1023) * 4 / part
def visit(top):
    for a in range(13):
        for b in range(13):
            if a == b: continue
            go(a); fast.clear(); go(b)
            want = lambda i: top if i == 0 else bus1(668 // WANT[i]) if i in (4, 5, 8, 9) else WANT[i]
            assert crossbar() == want(b), (a, b, crossbar())
            assert max(fast) <= max(want(a), want(b), want(4)), (a, b, fast)
if k.r64(ROWS + 8) == 668000000:                                     # a kernel from bake_crossbar.py: the module loads there too
    visit(668); go(0); assert k.call(local['start']) == 0 and rows() == stock and refs == [1, 1, 0, 0] and '668 MHz' in read()
    for mhz, want in ((532, [1, 0, 2, 0]), (668, [1, 1, 0, 0]), (532, [1, 0, 2, 0])):
        assert write('%d\n' % mhz) == 4 and crossbar() == mhz and refs == want, (mhz, refs)
        visit(mhz); go(0)
    k.call(local['stop']); assert rows() == stock and crossbar() == 668 and refs == [1, 1, 0, 0] and not proc.pop('sleep', 0) and not proc
    print('a kernel with 668 MHz built in: switching to 532 and back works, rmmod brings back 668\nALL PASSED'); sys.exit()
visit(532)
print('stock: %d level changes give %s MHz' % (13 * 12, ' '.join(map(str, WANT))))

go(0); fast.clear(); assert refs == [1, 0, 1, 0]
assert k.call(local['start']) == 0 and rows() == stock and not fast
print('loading changes nothing'); print(read(), end='')
for mhz in (668, 532, 468, 400, 668):
    assert write('%d\n' % mhz) == 4 and crossbar() == mhz and k.r64(ROWS + 8) == mhz * 10**6 and rows()[32:] == stock[32:], (mhz, crossbar())
    visit(mhz); go(0); assert crossbar() == mhz
    n = {400: 0, 468: 3, 532: 2, 668: 1}[mhz]; want = [1, 0, 0, 0]; want[n] += 1 if mhz == 532 else 2; assert refs == want, (mhz, refs)
    print('%d: only the highest level changes, all 156 level changes right' % mhz)
print(read(), end='')
go(1); assert write('532\n') == 4 and rows() == stock and crossbar() == 532; fast.clear()
assert write('668\n') == 4 and not fast and crossbar() == 532; go(0); assert crossbar() == 668
print('while the RAM is slower it waits for the highest level')
keep = rows()
for bad in ('700\n', '0\n', 'x\n', '\n', '66800000000000000000\n'): assert write(bad) < 0 and rows() == keep and crossbar() == 668, bad
write('532\n'); volt['uv'] = 837500; assert write('668\n') == -1 and rows() == stock and crossbar() == 532; volt['uv'] = 900000
slow['lock'] = None; assert write('668\n') == -5 and rows() == stock and crossbar() == 532 and refs == [1, 0, 1, 0]; slow['lock'] = True
pll(0x120, 167, 5); assert write('668\n') == -5 and rows() == stock and crossbar() == 532; pll(0x120, 167, 6); k.w32(TOPC + 0x120, k.r32(TOPC + 0x120) & ~ON)
assert refs == [1, 0, 1, 0]; k.w32(TOPC + 0x200, 0x101 | 1 << 16); assert write('400\n') == -5 and rows() == stock; k.w32(TOPC + 0x200, 0x101 | 2 << 16)
print('nonsense, too little voltage and a source that never gets steady or runs at another speed are refused')
for mhz in (600, 536, 664, 600):
    assert write('%d\n' % mhz) == 4 and crossbar() == mhz and refs == [1, 2, 0, 0] and '\ncrossbar %d kHz' % (mhz * 1000) in read(), (mhz, crossbar())
    visit(mhz) if mhz == 600 else 0; go(0)
go(1); assert write('532\n') == 4; go(4); assert write('640\n') == -16 and crossbar() == 300 and rows()[:32] == stock[:32]     # somebody uses the PLL
go(0); assert write('668\n') == 4 and crossbar() == 668; visit(668); go(0); assert crossbar() == 668
for bad in ('598', '672', '533'): assert write(bad) == -22 and crossbar() == 668
write('600\n'); assert k.call(local['sleep_event'], 0, 3, 0) == 1 and rows() == stock and crossbar() == 532 and k.r32(TOPC + 0x120) >> 16 & 1023 == 167
assert k.call(local['sleep_event'], 0, 4, 0) == 1 and crossbar() == 600; write('668\n')
print('steps of 4 MHz between 532 and 668 work, and the PLL gets its speed back')
# ---- more voltage at the highest level --------------------------------------
top = lambda: (k.r64(OPP + 16), k.r32(DATA + 0x11c), volt['uv'], k.r64(DATA + 0x18))
table = lambda: bytes(u.mem_read(OPP + 24, 24 * 12)); rest = table()
assert write('532\n') == 4 and top() == (900000,) * 4 and not log
for mv, uv in ((925, 925000), (912, 912500), (937, 937500), (900, 900000), (937, 937500)):
    s = '668 %d\n' % mv; assert write(s) == len(s) and top() == (uv,) * 4 and crossbar() == 668 and 'highest RAM speed gets %d uV' % uv in read(), (mv, top())
assert [x[0] for x in log] == [925000, 912500, 937500, 900000, 937500]; log.clear()
assert write('532\n') == 4 and top() == (900000,) * 4 and log == [(900000, 532)]; log.clear()
assert write('600 925\n') == 8 and log == [(925000, 532)] and crossbar() == 600; log.clear()
assert write('668\n') == 4 and log == [(900000, 668)] and top() == (900000,) * 4; log.clear()
print('more voltage comes before the clock and goes after it')
for bad in ('668 950', '668 938', '668 1000', '668 0', '668 875', '668 925000'):
    assert write(bad) == -22 and not log and top() == (900000,) * 4 and crossbar() == 668, bad
k.w32(0xffffffc001540530, 25000); assert write('668 925') == -22 and not log; k.w32(0xffffffc001540530, 0)
write('532\n'); volt['stuck'] = True; assert write('668 925') == -5 and crossbar() == 532 and top() == (900000,) * 4; volt['stuck'] = False; log.clear()
slow['lock'] = None; assert write('668 925') == -5 and crossbar() == 532 and top() == (900000,) * 4; slow['lock'] = True; log.clear()
print('any other voltage is refused, and a failure brings 900 mV back')
go(1); volt['uv'] = 837500; k.w64(DATA + 0x18, 837500); assert write('668 925\n') == 8 and not log and volt['uv'] == 837500 and k.r64(OPP + 16) == 925000
volt['uv'] = 925000; k.w64(DATA + 0x18, 925000); go(0); assert crossbar() == 668 and table() == rest
assert k.call(local['sleep_event'], 0, 3, 0) == 1 and top() == (900000,) * 4 and crossbar() == 532
assert k.call(local['sleep_event'], 0, 4, 0) == 1 and top() == (925000,) * 4 and crossbar() == 668
print('while the RAM is slower only the table changes, sleep has 900 mV and 532 MHz')
assert crossbar() == 668
assert k.call(local['sleep_event'], 0, 3, 0) == 1 and rows() == stock and crossbar() == 532 and refs == [1, 0, 1, 0]
assert k.call(local['sleep_event'], 0, 4, 0) == 1 and crossbar() == 668 and refs == [1, 2, 0, 0]
print('sleep starts at 532 MHz, 668 comes back afterwards')
k.call(local['stop']); assert refs == [1, 0, 1, 0] and not proc.pop('sleep', 0); assert rows() == stock and crossbar() == 532 and top() == (900000,) * 4 and table() == rest and not proc and seen == ['map', 'map', 'unmap', 'unmap']
visit(532); print('rmmod brings Samsung\'s table and clock back')
for a, v in ((ROWS + 8, 533000000), (ROWS + 32 * 4 + 8, 1), (0xffffffc001543f38, 21), (OPP + 8, 1464000)):
    old = k.r64(a); k.w64(a, v); assert k.call(local['start']) >> 31 & 1 and not proc and 'another kernel' in said[-1]; k.w64(a, old)
print('another kernel is refused\nALL PASSED')
