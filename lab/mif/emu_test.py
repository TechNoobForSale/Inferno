#!/usr/bin/env python3
"""Runs inferno_mif.ko against the real GPU772 kernel code in an emulator.

usage: emu_test.py Image kallsyms.txt inferno_mif.ko      (needs unicorn, pyelftools)

The kernel's own frequency switch, timing preset and PLL code run unmodified.
Only the outside world is modelled: registers, mutexes, regulator, clock tree.
"""
import re, struct, sys
from elftools.elf.elffile import ELFFile
from unicorn import *
from unicorn.arm64_const import *

BASE = 0xffffffc000205000
IO, MOD, HEAP, STACK, RET = (0xffffff8000000000, 0xffffffbffc000000,
                             0xffffffc010000000, 0xffffffc020000000, 0xffffffc030000000)
img = open(sys.argv[1], 'rb').read()
sym = {}
for l in open(sys.argv[2]):
    a, t, n = l.split()[:3]
    sym.setdefault(n, int(a, 16))
X = [UC_ARM64_REG_X0 + i for i in range(29)]

u = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
u.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
u.mem_map(0xffffffc000200000, 0x1a00000); u.mem_write(BASE, img)
u.mem_map(MOD, 0x100000); u.mem_map(HEAP, 0x100000)
u.mem_map(STACK, 0x100000); u.mem_map(RET, 0x1000)
for a in range(STACK, STACK + 0x100000, 0x4000): u.mem_write(a + 8, b'\xff' * 8)     # thread_info.addr_limit
r64 = lambda a: struct.unpack('<Q', u.mem_read(a, 8))[0]
r32 = lambda a: struct.unpack('<I', u.mem_read(a, 4))[0]
w64 = lambda a, v: u.mem_write(a, struct.pack('<Q', v & (1 << 64) - 1))
w32 = lambda a, v: u.mem_write(a, struct.pack('<I', v & 0xffffffff))
def cstr(a):
    s = b''
    while (c := bytes(u.mem_read(a, 1))) != b'\0': s += c; a += 1
    return s.decode()

# ---- hardware model -------------------------------------------------------
regs, log, seq = {}, [], []
S = dict(mux='pll', uv=806250, time=0, lockmax=1800, spin=0, locked={}, cl=True, now=None, irq=False, heap=0)
PLL = 0x10570150
MR = dict(auto=0xc0, mr23=[0xc0] * 4, start=[None] * 4, stop=[None] * 4, out=[0] * 4)     # the RAM chips' oscillator, 1.1 GHz
def pll_mhz():
    c = regs[PLL]; return 24 * (c >> 16 & 0x3ff) / ((c >> 8 & 63) << (c & 7)) / 2
def mmio_r(uc, off, size, ud):
    if off == PLL:
        c = regs[PLL]
        ok = c >> 31 and pll_mhz() <= S['lockmax']
        if c >> 31 and not ok:
            S['spin'] += 1
            if S['spin'] > 50: S['spin'] = 0; S['irq'] = True
        return c | (1 << 29 if ok else 0)
    if off & 0xffff == 0x48 and off & 0xfff00000 in (0x10800000, 0x10900000, 0x10a00000, 0x10b00000) and off & 0xf0000 in (0x30000, 0x60000):
        return int(S['time'] * pll_mhz() / 2) & 0xffffffff          # counter at half MIF
    if off in (0x10570414, 0x10571008): return 0
    if off & 0xfffff == 0x51000: return 1 << 20
    if off & 0xfffff == 0x54 and 0x10800000 <= off < 0x10c00000: return MR['out'][(off >> 20) - 0x108]
    return regs.get(off, 0)
def direct(ch, v):
    kind, mr = v >> 24, v >> 10 & 7 | (v >> 16 & 7) << 3
    assert mr in {0: (2, 11, 13, 22, 23), 3: (0, 1), 9: (4, 18, 19)}[kind], (hex(v), mr)    # nothing else may be touched
    assert not regs.get(0x10890014 + ch * 0x100000, 0) & 0x10020000 or v in (0x09001000, 0x09101000) or kind == 0
    if kind == 3:
        op = v >> 2 & 0xff
        if op == 0x4b: MR['start'][ch], MR['stop'][ch] = S['time'], None
        elif op == 0x4d: assert MR['mr23'][ch] == 0, 'stop with automatic stop set'; MR['stop'][ch] = S['time']
        else: raise AssertionError('unknown MPC')
    elif kind == 9 and mr == 4: MR['out'][ch] = 1
    elif kind == 9:
        n = MR['mr23'][ch]; ns = ((S['time'] if MR['stop'][ch] is None else MR['stop'][ch]) - MR['start'][ch]) * 1000
        if n: ns = min(ns, {0: n * 16, 1: 2048, 2: 4096, 3: 8192}[n >> 6] / S['khz_mhz']() * 1000)
        c = int(ns * 1.1) & 0xffff; MR['out'][ch] = c >> 8 if mr == 19 else c & 255
    elif mr == 23: MR['mr23'][ch] = v >> 2 & 0xff
def mmio_w(uc, off, size, v, ud):
    if off & 0xff0fffff == 0x10000010 and 0x10800000 <= off < 0x10c00000: direct((off >> 20) - 0x108, v)
    if off == PLL:
        assert S['mux'] == 'bus0', 'PLL touched while the memory runs from it'
        v &= ~(1 << 29)
    regs[off] = v
u.mmio_map(IO + 0x10000000, 0x1000000, lambda uc, o, s, d: mmio_r(uc, o + 0x10000000, s, d), None,
           lambda uc, o, s, v, d: mmio_w(uc, o + 0x10000000, s, v, d), None)
u.mmio_map(0xffffff80f8100000, 0x10000, lambda uc, o, s, d: mmio_r(uc, o + 0x10570000, s, d), None,   # the kernel's fixed mapping
           lambda uc, o, s, v, d: mmio_w(uc, o + 0x10570000, s, v, d), None)

# ---- objects the driver would have built at boot --------------------------
DATA, CLK, VDD, TAB, PLLS = HEAP + 0x1000, HEAP + 0x3000, HEAP + 0x7000, 0xffffffc00153fe48, 0xffffffc00160bf10
VA = dict(ptr=0xffffffc001a36648, clk=0xffffffc001543280, opp=0xffffffc001543800, drex=0xffffffc0015413c0,
          phy=0xffffffc001541700, off=0xffffffc001540530)
w64(VA['ptr'], DATA); w64(DATA + 0x10, VDD); w64(DATA + 0x18, 806250); w64(DATA + 0x120, 1552000)
w64(DATA + 0x70, IO + 0x10570000)
for i in range(4):
    w64(DATA + 0x78 + 8 * i, IO + 0x10850000 + i * 0x100000)
    w64(DATA + 0xa0 + 8 * i, IO + 0x10800000 + i * 0x100000)
    w64(DATA + 0xc0 + 8 * i, IO + 0x10820000 + i * 0x100000)
    w64(DATA + 0xe0 + 8 * i, IO + 0x10890000 + i * 0x100000)
    regs[0x108203ec + i * 0x100000] = 0x1616
w32(DATA + 0x108, 1); w32(DATA + 0x118, 13); w32(DATA + 0x11c, 837500); w32(DATA + 0x12c, 2)
w64(DATA + 0x148, sym['exynos7_devfreq_mif_set_freq'])
for i in range(29): w64(VA['clk'] + 16 * i + 8, CLK + 0x100 * i)
for i, v in enumerate([837500, 812500, 756250, 700000, 662500] + [650000] * 8): w64(VA['opp'] + 24 * i + 16, v)
w32(VA['off'], 31250)               # the owner's undervolt at the top level
regs[PLL] = 1 << 31 | 388 << 16 | 3 << 8

# ---- load the module ------------------------------------------------------
elf = ELFFile(open(sys.argv[3], 'rb')); secs = list(elf.iter_sections()); at = {}; p = MOD
for i, s in enumerate(secs):
    if s['sh_flags'] & 2 and s['sh_size']:
        p = (p + 0xfff) & ~0xfff; at[i] = p
        u.mem_write(p, s.data() if s['sh_type'] != 'SHT_NOBITS' else bytes(s['sh_size'])); p += s['sh_size']
stubs, hooks, local = {}, {}, {}
def stub(n):
    if n not in stubs: stubs[n] = RET + 16 * (len(stubs) + 1); hooks[stubs[n]] = n
    return stubs[n]
symtab = elf.get_section_by_name('.symtab')
def sv(i):
    y = symtab.get_symbol(i)
    if y['st_shndx'] == 'SHN_UNDEF': return stub(y.name)
    return at.get(y['st_shndx'], 0) + y['st_value']
for y in symtab.iter_symbols():
    if y['st_shndx'] in at: local[y.name] = at[y['st_shndx']] + y['st_value']
for s in secs:
    if s['sh_type'] != 'SHT_RELA' or s['sh_info'] not in at: continue
    for r in s.iter_relocations():
        P = at[s['sh_info']] + r['r_offset']; V = sv(r['r_info_sym']) + r['r_addend']; t = r['r_info_type']; ins = r32(P)
        if t == 257: w64(P, V)
        elif t in (283, 282):
            d = V - P >> 2; assert -(1 << 25) <= d < 1 << 25 or V >= RET
            w32(P, ins)
            if V >= RET:                                    # via a trampoline, like the real loader's PLT
                hooks[P] = hooks[V]
            else: w32(P, ins & 0xfc000000 | d & 0x3ffffff)
        elif t == 275:
            d = (V >> 12) - (P >> 12); assert -(1 << 20) <= d < 1 << 20
            w32(P, ins & 0x9f00001f | (d & 3) << 29 | (d >> 2 & 0x7ffff) << 5)
        elif t == 277: w32(P, ins & ~(0xfff << 10) | (V & 0xfff) << 10)
        elif t in (278, 284, 285, 286, 299):
            sh = {278: 0, 284: 1, 285: 2, 286: 3, 299: 4}[t]
            w32(P, ins & ~(0xfff << 10) | ((V & 0xfff) >> sh) << 10)
        elif t in (263, 264, 265, 266, 267, 268, 269):
            sh = {263: 0, 264: 0, 265: 16, 266: 16, 267: 32, 268: 32, 269: 48}[t]
            w32(P, ins & ~(0xffff << 5) | (V >> sh & 0xffff) << 5)
        elif t == 261: w32(P, V - P)
        else: raise SystemExit('relocation %d' % t)

# ---- kernel functions replaced by the model -------------------------------
def fmt(f, args):
    it = iter(args)
    def one(m):
        if m[0] == '%%': return '%'
        v = next(it); c = m[0][-1]; wide = 'l' in m[0]
        if c == 'd': v &= 0xffffffff; return str(v - (1 << 32) if v >> 31 else v)
        if c == 'c': return chr(v & 255)
        if c == 's': return cstr(v)
        v &= (1 << 64) - 1 if wide else 0xffffffff
        return ('%' + re.sub('l', '', m[0][1:])) % v if c == 'x' else str(v)
    return re.sub(r'%%|%0?\d*l*[duxsc]', one, f)
def ga(i): return u.reg_read(X[i])
def varargs(first):
    sp = u.reg_read(UC_ARM64_REG_SP)
    return [ga(i) for i in range(first, 8)] + [r64(sp + 8 * i) for i in range(20)]
def snap():
    d = lambda i, o: regs.get(0x10800000 + i * 0x100000 + o, 0)
    return [(d(i, 0x20) & 255, d(i, 0x34), d(i, 0x38), d(i, 0x3c), d(i, 0x4c), d(i, 0x200c4) & 0xfff) for i in range(4)]
held = []
def QOS(v): S['cap'] = v
S['khz_mhz'] = pll_mhz
def call(n):
    """returns the value for x0, or None to run the real code"""
    if n in ('mutex_lock', 'mutex_unlock'):
        if n == 'mutex_lock': assert ga(0) not in held, 'deadlock'; held.append(ga(0))
        else: held.remove(ga(0))
        return 0
    if n == '__const_udelay': S['time'] += ga(0) / 0x10c7; return 0
    if n == 'ktime_get': return int(S['time'] * 1000)
    if n == 'kallsyms_lookup_name': return sym.get(cstr(ga(0)), 0)
    if n == '__ioremap': return IO + ga(0)
    if n == 'proc_create_data': return 1
    if n == 'hrtimer_init':
        w64(ga(0) + 0x30, HEAP + 0xa000); w64(HEAP + 0xa000 + 40, stub('ktime_get')); return 0
    if n == 'seq_printf': seq.append(fmt(cstr(ga(1)), varargs(2))); return 0
    if n == 'seq_puts': seq.append(cstr(ga(1))); return 0
    if n == 'printk': log.append('printk ' + fmt(cstr(ga(0)), varargs(1)).strip()); return 0
    if n == '__copy_from_user': u.mem_write(ga(0), bytes(u.mem_read(ga(1), ga(2)))); return 0
    if n == 'sscanf':
        m = re.match(re.escape(cstr(ga(1))).replace('%u', r'(\d+)').replace('\\ ', ' '), cstr(ga(0)))
        if not m: return 0
        for i, x in enumerate(m.groups()): w32(ga(2 + i), int(x))
        return len(m.groups())
    if n == 'strncmp': return int(bytes(u.mem_read(ga(0), ga(2))) != bytes(u.mem_read(ga(1), ga(2))))
    if n == 'memcmp': return int(bytes(u.mem_read(ga(0), ga(2))) != bytes(u.mem_read(ga(1), ga(2))))
    if n == 'memset': u.mem_write(ga(0), bytes([ga(1) & 255]) * ga(2)); return ga(0)
    if n == 'pm_qos_add_request_trace':
        log.append('qos %d' % ga(4))
        if ga(3) == 6: QOS(ga(4) & 0xffffffff)
        return 0
    if n == 'pm_qos_update_request': log.append('qos update %d' % (ga(1) & 0xffffffff)); QOS(ga(1) & 0xffffffff); return 0
    if n == 'regulator_set_voltage':
        S['uv'] = ga(1) & 0xffffffff; log.append('volt %d (mux %s)' % (S['uv'], S['mux'])); return 0
    if n == 'regulator_get_voltage': return S['uv']
    if n == 'exynos7420_cl_dvfs_stop': S['cl'] = False; return 0
    if n == 'exynos7420_cl_dvfs_start': S['cl'] = True; return 0
    if n == 'clk_set_parent':
        c, par = ga(0), ga(1); assert c == CLK + 0x600 and par in (MIF_CLK, CLK + 0x100)
        S['mux'] = 'pll' if par == MIF_CLK else 'bus0'
        if S['mux'] == 'pll':
            assert mmio_r(u, PLL, 4, 0) >> 29 & 1, 'switched to an unlocked PLL'
            S['now'] = (pll_mhz(), S['uv'], snap()); log.append('running %g MHz at %d uV' % S['now'][:2])
        return 0
    if n == 'kmem_cache_alloc_trace' or n == '__kmalloc':
        size = ga(2) if n[0] == 'k' else ga(0); a = HEAP + 0x20000 + S['heap']
        S['heap'] += size + 63 & ~63; u.mem_write(a, bytes(size)); return a
    if n == 'kstrdup': a = HEAP + 0x20000 + S['heap']; S['heap'] += 64; u.mem_write(a, cstr(ga(0)).encode() + b'\0'); return a
    if n == 'clk_register_clkdev': S['clk_' + cstr(ga(1))] = ga(0); return 0
    if n == 'clk_set_rate':
        return None if ga(0) == MIF_CLK else 0               # only the switching divider is modelled
    return 0
for n in ('mutex_lock', 'mutex_unlock', '__const_udelay', 'printk', 'regulator_set_voltage', 'regulator_get_voltage',
          'clk_set_parent', 'clk_set_rate', 'clk_prepare', 'clk_unprepare', 'clk_enable', 'clk_disable',
          'clk_prepare_lock', 'clk_prepare_unlock', 'kmem_cache_alloc_trace', '__kmalloc', 'kstrdup', 'kfree',
          'clk_register_clkdev', 'samsung_clk_add_lookup', 'exynos7_devfreq_ccore_set_freq.isra.4', 'exynos7420_set_clkdiv_sclk_hpm'):
    hooks[sym[n]] = n
def on_code(uc, addr, size, ud):
    if S['irq']: S['irq'] = False; S['stuck'] = addr; uc.emu_stop(); return
    n = hooks.get(addr)
    if not n: return
    direct = addr < RET and MOD <= addr < MOD + 0x100000       # a bl inside the module
    v = call(n)
    if v is None: return
    uc.reg_write(X[0], v & (1 << 64) - 1)
    uc.reg_write(UC_ARM64_REG_PC, addr + 4 if direct else uc.reg_read(UC_ARM64_REG_LR))
u.hook_add(UC_HOOK_CODE, on_code)

ALLREG = X + [UC_ARM64_REG_X29, UC_ARM64_REG_X30, UC_ARM64_REG_SP, UC_ARM64_REG_NZCV, UC_ARM64_REG_PC]
def run(f, *a, stack=STACK + 0xf0000):
    u.reg_write(UC_ARM64_REG_SP, stack)
    for i, v in enumerate(a): u.reg_write(X[i], v)
    u.reg_write(UC_ARM64_REG_LR, RET); pc = f
    while 1:
        S['stuck'] = 0
        u.emu_start(pc, RET, count=50_000_000)
        if not S['stuck']: break
        at_pc = S['stuck']; ctx = [u.reg_read(r) for r in ALLREG]                  # the timer interrupt arrives
        run(local['lock_guard_fn'], local['lock_guard'], stack=STACK + 0x80000)
        for r, v in zip(ALLREG, ctx): u.reg_write(r, v)
        pc = at_pc
    assert u.reg_read(UC_ARM64_REG_PC) == RET, 'did not return'
    v = u.reg_read(X[0]); return v - (1 << 64) if v >> 63 else v
def write(s):
    u.mem_write(HEAP + 0x9000, s.encode() + b'\0'); del log[:]
    r = run(local['mif_write'], 0, HEAP + 0x9000, len(s), 0); assert not held; return r if r < 0 else 0
def show():
    del seq[:]; run(local['mif_show'], 0, 0); return ''.join(seq)

# the kernel builds the real mif_pll clock itself, as it does at boot
run(sym['samsung_register_comp_pll'], PLLS, 1); MIF_CLK = S['clk_mif_pll']
assert cstr(r64(MIF_CLK)) == 'mif_pll' and r64(PLLS) == MIF_CLK and r32(PLLS + 0x70) == 19
w64(VA['clk'] + 8, MIF_CLK)

tables = lambda: [bytes(u.mem_read(a, n)) for a, n in ((VA['opp'], 312), (VA['drex'] - 0x340, 0x9c0), (TAB, 456), (VA['off'], 52), (DATA + 0x11c, 4))]
before = tables()
def same(): assert tables() == before, 'kernel tables were not restored'

# ---- the scenarios --------------------------------------------------------
w32(DATA + 0x12c, 3); assert run(local['inferno_mif_init']) & 0xffffffff == 2**32 - 203; w32(DATA + 0x12c, 2)   # other dies: refuse
assert run(local['inferno_mif_init']) == 0, log
assert write('set 1600 850000') < 0 and S['now'] is None            # refused without hold
assert write('hold') == 0 and log == ['qos 1552000']
S['cl'] = True
for bad in ('set 1552 837500', 'set 1602 837500', 'set 1804 837500', 'set 1600 906250', 'set 1600 837000', 'set 1600 700000', 'junk'):
    assert write(bad) < 0 and S['now'] is None, bad
stock_row = (0x23, 0x46588652, 0x4732BBE0, 0x404A0336, 0x4E03, 0x60E)
for mhz in list(range(1556, 1801, 4)):
    uv = 837500 if mhz <= 1600 else 875000
    assert write('set %d %d' % (mhz, uv)) == 0, (mhz, log)
    got, v, rows = S['now']; assert (got, v) == (mhz, uv) and not S['cl'], S['now']
    assert rows == [rows[0]] * 4 and rows[0][5] == mhz and rows[0][1] != stock_row[1]
    want = [l for l in log if l.startswith('volt')]; assert want == ['volt %d (mux bus0)' % uv], log
    same()
    if mhz % 48 == 32 or mhz == 1600: print(mhz, 'MHz', uv, 'uV', ' '.join('%X' % x for x in rows[0][:5]))
text = show(); print(text)
assert 'step=1800 running=1' in text and 'counted_khz=900' in text
assert write('stock') == 0 and S['now'] == (1552, 806250, [stock_row] * 4) and S['cl']; same()
S['now'] = None; assert write('stock') == 0 and S['now'] is None     # nothing to do twice

# the RAM chips' own count, with and without automatic stop, at stock and at a step
PF, KB = HEAP + 0xb000, HEAP + 0xc000
def osc():
    r = write('osc'); assert r == 0, r
    m = re.search(r'osc_mode=(\d) osc=(\d+) (\d+) (\d+) (\d+)', show()); return [int(x) for x in m.groups()]
for i in range(4): regs[0x10890014 + i * 0x100000] = 0x10020001
for mr23, mode in ((0xc0, 1), (0, 2)):
    MR['mr23'] = [mr23] * 4
    a = osc(); assert write('set 1600 837500') == 0; b = osc(); assert write('stock') == 0
    assert a[0] == b[0] == mode and MR['mr23'] == [mr23] * 4, (a, b, MR)
    print('chip clock from its own count, mode %d: %.1f MHz' % (mode, 1552 * a[1] / b[1])); assert abs(1552 * a[1] / b[1] - 1600) < 1
    assert all(regs[0x10890014 + i * 0x100000] == 0x10020001 for i in range(4))
# the GPU driver's 1464 MHz rule, off and back on
assert write('gpucap 0') == -19
u.mem_write(PF + 0x1a0, struct.pack('<II', 1464000, 700)); w64(0xffffffc001700c18, KB); w64(KB + 0x1d50, PF)
assert write('gpucap 0') == 0 and r32(PF + 0x1a0) == 0 and log == ['qos update 2147483647'] and 'gpu_rule=off' in show()
assert write('gpucap 0') == 0 and write('gpucap 1') == 0 and r32(PF + 0x1a0) == 1464000
assert write('gpucap 0') == 0
# holding one of Samsung's lower levels
assert write('cap 1552000') == -22 and write('cap 100') == -22
def QOS(v):
    S['cap'] = v; w64(DATA + 0x120, min(v, 1552000))
assert write('set 1600 850000') == 0 and write('cap 1464000') == 0 and write('set 1600 850000') == -11
assert write('cap 0') == 0 and write('set 1600 850000') == 0 and write('stock') == 0

S['lockmax'] = 1700                                                   # a PLL that will not lock
assert write('set 1712 875000') == -5, 'no-lock step must fail'
assert S['now'] == (1552, 806250, [stock_row] * 4) and S['cl']; same()
print('no lock at 1712:', [l for l in log if 'running' in l])
S['lockmax'] = 1800

assert write('set 1600 850000') == 0                                  # devfreq leaves by itself, returns, then stock
run(sym['exynos7_devfreq_mif_set_freq'], DATA, 3, 0); assert S['now'][0] == 1026; w64(DATA + 0x120, 1026000)
assert 'running=0' in show() and write('set 1616 850000') == -11
run(sym['exynos7_devfreq_mif_set_freq'], DATA, 0, 3); assert S['now'] == (1552, 806250, [stock_row] * 4), S['now']
w64(DATA + 0x120, 1552000); assert write('stock') == 0
assert write('set 1600 850000') == 0 and S['now'][0] == 1600          # unloading goes back to stock
run(local['pm_event'], 0, 3, 0); assert S['now'][0] == 1552 and r32(PF + 0x1a0) == 1464000
assert write('hold') == 0 and write('set 1600 850000') == 0
run(local['inferno_mif_exit']); assert S['now'] == (1552, 806250, [stock_row] * 4) and not held; same()
print('all emulator checks passed')
