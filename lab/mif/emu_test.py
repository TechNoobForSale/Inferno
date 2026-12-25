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
S = dict(mux='pll', uv=806250, time=0, lockmax=2048, spin=0, locked={}, cl=True, now=None, irq=False, buck7=128, heap=0, heat=3,
         set=[2] * 4, mr14={(c, k, f): 0x10 + c + k for c in range(4) for k in range(2) for f in range(2)})
PLL = 0x10570150
def pll_mhz():
    c = regs[PLL]; return 24 * (c >> 16 & 0x3ff) / ((c >> 8 & 63) << (c & 7)) / 2
def mmio_r(uc, off, size, ud):
    if off == PLL:
        c = regs[PLL]
        ok = c >> 31 and pll_mhz() <= S['lockmax']
        if c >> 31 and not ok:
            S['spin'] += 1
            if S['spin'] > 50 and not S.get('stopped'): S['spin'] = 0; S['irq'] = True
        return c | (1 << 29 if ok else 0)
    if off & 0xffff == 0x48 and off & 0xfff00000 in (0x10800000, 0x10900000, 0x10a00000, 0x10b00000) and off & 0xf0000 in (0x30000, 0x60000):
        return int(S['time'] * pll_mhz() / 2) & 0xffffffff          # counter at half MIF
    if off in (0x10570414, 0x10571008): return 0
    if off & 0xffff in (0x34, 0x38) and off & 0xf0000 == 0x30000 and 0x10800000 <= off < 0x10c00000:
        if off & 0xf00000 == 0x800000 and off & 0xffff == 0x34 and S['mux'] == 'pll' and S.get('now') and S['now'][0] == 1808: S['extra'] = S.get('late_traffic', 0)
        extra = S.get('extra', 0) if off & 0xf000ff == 0x800034 else 0
        return int(S['time'] * S.get('traffic', 0)) + extra & 0xffffffff          # the other blocks' port
    if off & 0xfffff == 0x51000: return 1 << 20
    if off & 0xfffff == 0x54 and 0x10800000 <= off < 0x10c00000:
        return S['mr14'][off >> 20 & 3, S['mrr'] >> 20 & 1, 0] if S.get('mrr', 0) & 0xfffff == 0x11800 else S['heat']
    return regs.get(off, 0)
def mmio_w(uc, off, size, v, ud):
    if off == PLL:
        assert S['mux'] == 'bus0', 'PLL touched while the memory runs from it'
        v &= ~(1 << 29)
    if off == 0x10570214:                                    # the module's own switch, everything stopped
        assert S.get('stopped') and S['bus0'] == 2 and S['ccore'] == 4
        new = 'pll' if v >> 20 & 1 else 'bus0'
        if new == 'pll' and S['mux'] == 'bus0':
            assert mmio_r(u, PLL, 4, 0) >> 29 & 1
            S['now'] = (pll_mhz(), S['uv'], snap())
            S.setdefault('hist', []).append(S['now'] + ({k: v for k, v in regs.items() if k & 0xff0ff in (0x20020, 0x20030, 0x200b8)},))
        S['mux'] = new
    if off & 0xfffff == 0x10 and 0x10800000 <= off < 0x10c00000 and v & 0xfff00 == 0x800: S['mr2'] = v
    if off & 0xfffff == 0x10 and 0x10800000 <= off < 0x10c00000:            # mode registers with two sets
        ch, ma, val = off >> 20 & 3, (v >> 16 & 7) << 3 | v >> 10 & 7, v >> 2 & 0xff
        S['mrr'] = v if v >> 24 == 9 else 0
        if v >> 24 == 0 and ma == 13: S['set'][ch] = val >> 6 & 3               # bit 1 = set in use, bit 0 = set written
        if v >> 24 == 0 and ma == 14:
            assert S['mux'] == 'bus0' and S['set'][ch] == 2, 'MR14 written to the set in use'
            S['mr14'][ch, v >> 20 & 1, 0] = val
    if off & 0xff0ff in (0x20020, 0x20030) and v != regs.get(off, 0):       # the PHY may take new delays at once
        assert S['mux'] == 'bus0', 'delays changed while the RAM runs at %g MHz' % pll_mhz()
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
regs[0x10570214] = 0x00111100
w64(VA['clk'] + 16, u_name := HEAP + 0xe080); u.mem_write(u_name, b'sclk_bus0_pll_mif\0')

# ---- load the module ------------------------------------------------------
elf = ELFFile(open(sys.argv[3], 'rb')); secs = list(elf.iter_sections()); at = {}; p = MOD
for i, s in enumerate(secs):
    if s['sh_flags'] & 2 and s['sh_size']:
        p = (p + 0xfff) & ~0xfff; at[i] = p
        u.mem_write(p, s.data() if s['sh_type'] != 'SHT_NOBITS' else bytes(s['sh_size'])); p += s['sh_size']
stubs, hooks, local = {}, {}, {}
PHYS, PSIZE = 0x40000000, 56
PAGE0 = 0xffffffbc00000000 + (PHYS >> 12) * PSIZE              # vmemmap
DATA_SYM = dict(cpu_online_mask=0xffffffc000ab4e00, nr_cpu_ids=HEAP + 0xe000, memstart_addr=HEAP + 0xe008, contig_page_data=HEAP + 0xe010)
w32(HEAP + 0xe000, 8); w64(HEAP + 0xe008, PHYS); w64(r64(0xffffffc000ab4e00), 1)
REAL = ('clk_notifier_register', 'clk_notifier_unregister', 'memcpy', 'sscanf', 'strcmp', 'find_next_bit', '__sw_hweight64')                                  # run the kernel's own
NC, BIG, PAGES = 0xffffff9000000000, 0xffffff9100000000, []
u.mem_map(NC, 8 << 20); u.mem_map(BIG, 1 << 20)
for i in range(8): u.mem_map(0xffffffc000000000 + (i << 29) + 0x18000000, 8 << 20)
def stub(n):
    if n in DATA_SYM: return DATA_SYM[n]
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
offs = lambda: [regs.get(0x10820000 + i * 0x100000 + o, 0) for o in (0x30, 0x20) for i in range(4)]
held = []
def QOS(v): S['cap'] = v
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
    if n == 'stop_machine': S['stopped'] = True; return ('jump', ga(0), ga(1))
    if n == '__alloc_pages_nodemask':                        # spread over eight parts of the RAM
        assert ga(1) == 4; k = len(PAGES)
        phys = PHYS + (k * 5 % 8 << 29) + 0x18000000 + (k // 8 << 16); PAGES.append(phys)
        return PAGE0 + ((phys >> 12) - (PHYS >> 12)) * PSIZE
    if n == '__free_pages': PAGES.remove(PHYS + ((ga(0) - PAGE0) // PSIZE << 12)); return 0
    if n == 'vzalloc': assert ga(0) <= 1 << 20; u.mem_write(BIG, bytes(1 << 20)); return BIG
    if n == 'vmap':
        prot = ga(3); assert ga(1) == 256 and prot >> 2 & 7 == 3, hex(prot)                # Normal, not cached
        S['maps'] = S.get('maps', 0) + 1
        ph = [(r64(ga(0) + 8 * i) - PAGE0) // PSIZE for i in range(256)]
        S.setdefault('phys', {})[(S['maps'] - 1) % 8] = [PHYS + (x << 12) for x in ph]
        return NC + ((S['maps'] - 1) % 8 << 20)
    if n == 'vunmap': S['unmapped'] = S.get('unmapped', 0) + 1; return 0
    if n == 'blkdev_get_by_dev':
        if ga(0) != 8 << 20: return -6
        for i in range(0, 0x400, 8): w64(HEAP + 0xe100 + i, HEAP + 0xf000)
        return HEAP + 0xe100
    if n == 'blkdev_put': S['disk_put'] = True; return 0
    if n == 'msleep':                                        # the storage request finishes, then the lock sound
        u.mem_write(HEAP + 0xf000, bytes(0x1000)); S['naps'] = S.get('naps', 0) + 1
        if S['naps'] == 3: S['traffic'] = 0
        return 0
    if n in ('clk_prepare', 'clk_enable', 'clk_disable', 'clk_unprepare') and ga(0) == CLK + 0x100:
        S['bus0'] = S.get('bus0', 0) + (1 if n in ('clk_prepare', 'clk_enable') else -1); return 0
    if n == 'exynos7_devfreq_ccore_set_freq.isra.4': S['ccore'] = ga(1); return 0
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
    if n == 'update_devfreq': log.append('devfreq limit %d' % r64(HEAT + 0xa0)); return 0
    if n == 'mod_delayed_work_on': assert ga(2) == HEAT; return 0
    if n == 'flush_delayed_work': assert ga(0) == HEAT and held in ([], [local['op_lock']]); S['flush'] = S.get('flush', 0) + 1; return 0
    if n == 'regulator_get_voltage': return S['uv']
    if n == 'driver_find': assert cstr(ga(0)) == 'sec_pmic'; return HEAP + 0xe020
    if n == 'driver_find_device': return HEAP + 0xe028
    if n == 'dev_get_drvdata': assert ga(0) == HEAP + 0xe028; return HEAP + 0xe030
    if n == 'sec_reg_read':
        assert ga(0) == HEAP + 0xe030 and ga(1) in (0x1a, 0x26)
        w32(ga(2), (S['uv'] - 300000) // 6250 if ga(1) == 0x1a else S['buck7']); return 0
    if n == 'sec_reg_write':
        assert ga(0) == HEAP + 0xe030 and ga(1) == 0x26 and abs(ga(2) - S['buck7']) == 1
        S['buck7'] = ga(2); S.setdefault('b7', []).append(ga(2) * 6250 + 300000); return 0
    if n == 'exynos7420_cl_dvfs_stop': S['cl'] = False; return 0
    if n == 'exynos7420_cl_dvfs_start': S['cl'] = True; return 0
    if n == 'clk_set_parent':
        c, par = ga(0), ga(1); assert c == CLK + 0x600 and par in (MIF_CLK, CLK + 0x100)
        S['mux'] = 'pll' if par == MIF_CLK else 'bus0'
        if S['mux'] == 'pll':
            assert mmio_r(u, PLL, 4, 0) >> 29 & 1, 'switched to an unlocked PLL'
            S['now'] = (pll_mhz(), S['uv'], snap()); S.setdefault('runs', []).append(S['now'][:2] + (offs(), S['now'][2])); log.append('running %g MHz at %d uV' % S['now'][:2])
        return 0
    if n == 'kmem_cache_alloc_trace' or n == '__kmalloc':
        size = ga(2) if n[0] == 'k' else ga(0); a = HEAP + 0x20000 + S['heap']
        S['heap'] += size + 63 & ~63; u.mem_write(a, bytes(size)); return a
    if n == 'kstrdup': a = HEAP + 0x20000 + S['heap']; S['heap'] += 64; u.mem_write(a, cstr(ga(0)).encode() + b'\0'); return a
    if n == 'clk_register_clkdev': S['clk_' + cstr(ga(1))] = ga(0); return 0
    if n == 'srcu_notifier_chain_register': S['nb'] = ga(1); return 0
    if n == 'srcu_notifier_chain_unregister': assert S.pop('nb') == ga(1); return 0
    if n == '__clk_notify':                                  # struct clk_notifier_data {clk, old, new}
        nd = HEAP + 0xe200; [w64(nd + 8 * i, v) for i, v in enumerate((ga(0), ga(2), ga(3)))]
        assert ga(0) == MIF_CLK and S['mux'] == 'bus0'; nb = S['nb']; u.reg_write(X[2], nd); return ('jump', r64(nb), nb)
    if n == 'clk_set_rate':
        return None if ga(0) == MIF_CLK else 0               # only the switching divider is modelled
    return 0
for n in ('mutex_lock', 'mutex_unlock', '__const_udelay', 'printk', 'regulator_set_voltage', 'regulator_get_voltage',
          'clk_set_parent', 'clk_set_rate', 'clk_prepare', 'clk_unprepare', 'clk_enable', 'clk_disable',
          'clk_prepare_lock', 'clk_prepare_unlock', 'srcu_init_notifier_head', 'srcu_notifier_chain_register', 'srcu_notifier_chain_unregister', 'cleanup_srcu_struct', '__clk_notify', 'kmem_cache_alloc_trace', '__kmalloc', 'kstrdup', 'kfree',
          'update_devfreq', 'mod_delayed_work_on', 'exynos_ss_printk', 'pm_qos_request_active', 'clk_register_clkdev', 'samsung_clk_add_lookup', 'exynos7_devfreq_ccore_set_freq.isra.4', 'exynos7420_set_clkdiv_sclk_hpm'):
    hooks[sym[n]] = n
def on_code(uc, addr, size, ud):
    if S['irq']: S['irq'] = False; S['stuck'] = addr; uc.emu_stop(); return
    n = hooks.get(addr)
    if not n: return
    direct = addr < RET and MOD <= addr < MOD + 0x100000       # a bl inside the module
    if n in REAL and addr != sym[n]:
        if direct: uc.reg_write(UC_ARM64_REG_LR, addr + 4)
        uc.reg_write(UC_ARM64_REG_PC, sym[n]); return
    v = call(n)
    if v is None: return
    if isinstance(v, tuple):
        if direct: uc.reg_write(UC_ARM64_REG_LR, addr + 4)
        uc.reg_write(X[0], v[2]); uc.reg_write(UC_ARM64_REG_PC, v[1]); return
    uc.reg_write(X[0], v & (1 << 64) - 1)
    uc.reg_write(UC_ARM64_REG_PC, addr + 4 if direct else uc.reg_read(UC_ARM64_REG_LR))
for a in [*hooks, *stubs.values()]: hooks.setdefault(a, None); u.hook_add(UC_HOOK_CODE, on_code, begin=a, end=a)
spin = sym['samsung_pll145xx_set_rate']                                  # where a timer interrupt can arrive
u.hook_add(UC_HOOK_CODE, lambda uc, a, n, d: S['irq'] and on_code(uc, a, n, d), begin=spin, end=spin + 0x200)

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
w64(HEAP + 0xe300 + 0x38, 24000000); w64(MIF_CLK + 0x18, HEAP + 0xe300)      # its parent, the 24 MHz crystal

tables = lambda: [bytes(u.mem_read(a, n)) for a, n in ((VA['opp'], 312), (VA['drex'] - 0x340, 0x9c0), (TAB, 456), (VA['off'], 52), (DATA + 0x11c, 4))]
before = tables()
def same(): assert tables() == before, 'kernel tables were not restored'

# ---- the scenarios --------------------------------------------------------
w32(DATA + 0x12c, 3); assert run(local['inferno_mif_init']) & 0xffffffff == 2**32 - 203; w32(DATA + 0x12c, 2)   # other dies: refuse
assert run(local['inferno_mif_init']) == 0, log
assert write('set 1600 850000') < 0 and S['now'] is None            # refused without hold
assert write('hold') == 0 and log == ['qos 1552000']
S['cl'] = True
for bad in ('set 1552 837500', 'set 1602 837500', 'set 2204 837500', 'set 1600 956250', 'set 1600 837000', 'set 1600 700000', 'junk'):
    assert write(bad) < 0 and S['now'] is None, bad
stock_row = (0x23, 0x46588652, 0x4732BBE0, 0x404A0336, 0x4E03, 0x60E)
for mhz in list(range(1556, 1905, 4)):
    uv = 837500 if mhz <= 1600 else 875000
    assert write('set %d %d' % (mhz, uv)) == 0, (mhz, log)
    got, v, rows = S['now']; assert (got, v) == (mhz, uv) and not S['cl'], S['now']
    assert rows == [rows[0]] * 4 and rows[0][5] == mhz and rows[0][1] != stock_row[1]
    want = [l for l in log if l.startswith('volt')]; assert want == ['volt %d (mux bus0)' % uv], log
    same()
    if mhz % 48 == 32 or mhz == 1600: print(mhz, 'MHz', uv, 'uV', ' '.join('%X' % x for x in rows[0][:5]))
text = show(); print(text)
assert 'step=1904 running=1' in text and 'counted_khz=952' in text
assert write('stock') == 0 and S['now'] == (1552, 806250, [stock_row] * 4) and S['cl']; same()
S['now'] = None; assert write('stock') == 0 and S['now'] is None     # nothing to do twice

PF, KB = HEAP + 0xb000, HEAP + 0xc000
# delay offsets: on with the step, gone with it
L = [0x505, 0x606, 0x605, 0x586, 0x303, 0x203, 0x83, 0x304]; ON = 'lanes ' + ' '.join('%x' % x for x in L)
assert write('lanes 1 2 3') == -22 and write(ON.replace('505', '51f')) == -22 and write(ON) == 0 and offs() == [0] * 8
assert write('set 1808 900000') == 0 and offs() == L and 'lanes=0505/0303 0606/0203 ' in show()
assert r64(MIF_CLK + 0x38) == 3616000000 and write('stock') == 0 and offs() == [0] * 8 and S['now'][0] == 1552 and r64(MIF_CLK + 0x38) == 3104000000
assert write('set 1808 900000') == 0 and write(ON.replace('505', '606')) == 0 and offs() == L         # new delays for the same speed
assert write('set 1808 900000') == 0 and offs() == [0x606] + L[1:] and S['now'][0] == 1808 and write(ON) == 0
assert write('set 1824 900000') == 0 and offs() == L and write('stock') == 0
assert write('set 1808 900000') == 0 and offs() == L and write('release') == 0 and offs() == [0] * 8
assert write('hold') == 0 and write('set 1808 900000') == 0 and offs() == [0] * 8 and write('stock') == 0
assert write('shift 16') == -22 and write('shift 5') == 0 and write('set 1808 900000') == 0
assert all(regs[0x108200b8 + i * 0x100000] & 0xff == 5 for i in range(4)) and offs() == [0] * 8
assert write('stock') == 0 and all(regs[0x108200b8 + i * 0x100000] & 0xff == 0 for i in range(4)) and write('shift 0') == 0; same()
# the write reference of one channel: with the step, gone with it, never on the set in use
vr = lambda: [S['mr14'][c, k, 0] for c in range(4) for k in range(2)]; VR = vr()
assert ' '.join('%02x/%02x' % tuple(VR[i:i + 2]) for i in (0, 2, 4, 6)) in show()
assert [write('vref ' + x) for x in ('4 1', '2 9', '2 -9', '2')] == [-22] * 4 and write('vref 2 -3') == 0 and vr() == VR
WANT = VR[:4] + [x - 3 for x in VR[4:6]] + VR[6:]
assert write('set 1936 900000') == 0 and vr() == WANT and write('vref 2 -1') == -16 and '%02x/%02x' % tuple(WANT[4:6]) in show()
assert write('hop 20 9') == 0 and vr() == WANT and write('stock') == 0 and vr() == VR
assert write('set 1936 900000') == 0 and vr() == WANT and write('release') == 0 and vr() == VR and write('hold') == 0
assert write('set 1936 900000') == 0 and vr() == VR and write('stock') == 0; same()
S['mr14'][2, 1, 0] ^= 1; assert write('vref 2 -3') == -19; S['mr14'][2, 1, 0] ^= 1
# hopping: every switch must run Samsung's lower rows and our top row, with and without the offsets
assert write('hop 5 10') == -22 and write('hop 0 9') == -22 and write(ON) == 0
for step in (0, 1872):
    if step: assert write('set 1872 900000') == 0
    S['runs'] = []; assert write('hop 60 9') == 0; same()
    top = [x for x in S['runs'] if x[0] == (step or 1552)]; low = [x for x in S['runs'] if x[0] < 1552]
    print('hop', step or 1552, sorted({x[:2] for x in low}), 'top at', {x[1] for x in top})
    assert len(top) == len(low) == 60 and len({x[0] for x in low}) == 9 and S['runs'][-1] in top
    assert {x[1] for x in top} == {900000 if step else 806250} and all(x[1] <= (900000 if step else 837500) for x in low)
    assert all(x[2] == (L if step else [0] * 8) for x in top) and all(x[2] == [0] * 8 for x in low)
    assert len({str(x[3]) for x in top}) == 1 and S['cl'] == (not step)
assert 'step=1872 running=1' in show() and 'hops=140' in show() and write('stock') == 0 and S['now'][0] == 1552 and offs() == [0] * 8
# read latency 36 reaches the controller, the training unit, the PHY and the chips; 32 is Samsung's
rl = lambda: [(regs[0x10800038 + c] & 63, regs[0x10800000 + TRAIN + c] >> 4 & 31, regs[0x108200bc + c] >> 16 & 63, S['mr2']) for c in range(0, 1 << 22, 1 << 20)]
TRAIN = 0x410
stock_rl = [(32, 20, 32, 0x2008b4)] * 4; assert rl() == stock_rl
assert write('rl 34') == -22 and write('rl 36') == 0 and write('set 1936 950000') == 0 and rl() == [(36, 21, 36, 0x2008b8)] * 4 and S['uv'] == 950000
assert write('set 1936 956250') == -22 and write('hop 5 9') == 0 and rl() == [(36, 21, 36, 0x2008b8)] * 4
assert write('stock') == 0 and rl() == stock_rl and write('rl 32') == 0 and write('set 1936 900000') == 0 and rl() == stock_rl and write('stock') == 0; same()
# the RAM chips' supply: small steps, only upwards from what it was, and back
assert 'vdd_mem_uv=1100000 vdd_mem_stock_uv=1100000 rl=32' in show() and 'b7' not in S
assert [write('ramv %d' % x) for x in (1093750, 1175000, 1101000)] == [-22] * 3 and 'b7' not in S
assert write('ramv 1150000') == 0 and S['b7'] == list(range(1106250, 1150001, 6250)) and 'vdd_mem_uv=1150000 vdd_mem_stock_uv=1100000' in show()
assert write('ramv 1112500') == 0 and S['buck7'] == 130 and write('ramv 0') == 0 and S['buck7'] == 128
assert write('ramv 1168750') == 0 and write('release') == 0 and S['buck7'] == 128 and write('ramv 1125000') == -1 and write('hold') == 0
S['buck7'] = 80; assert write('ramv 1125000') == -19 and S['buck7'] == 80; S['buck7'] = 128      # not a RAM supply
# the GPU driver's 1464 MHz rule, off and back on
assert write('gpucap 0') == -19
u.mem_write(PF + 0x1a0, struct.pack('<II', 1464000, 700)); w64(0xffffffc001700c18, KB); w64(KB + 0x1d50, PF)
assert write('gpucap 0') == 0 and r32(PF + 0x1a0) == 0 and log == ['qos update 2147483647'] and 'gpu_rule=off' in show()
assert write('gpucap 0') == 0 and write('gpucap 1') == 0 and r32(PF + 0x1a0) == 1464000
assert write('gpucap 0') == 0
# the RAM heat rule: the kernel's own check runs, with the limit moved from level 4 to 5
HEAT, CHECK = 0xffffffc001542758, sym['exynos7_devfreq_thermal_monitor']
w64(HEAT + 0x18, CHECK); w32(HEAT + 0x98, 500); w64(HEAT + 0xa0, 1552000); w64(DATA + 8, HEAP + 0xd000)
def poll(level, full=False):
    S['heat'] = level; del log[:]; run(r64(HEAT + 0x18), HEAT); assert not held; same()
    assert [r32(HEAT + 0x78 + 4 * i) for i in range(8)] == [level] * 8
    ref = {1: 0x300174, 2: 0x1800ba, 3: 0xc005d, 4: 0x6002e, 5: 0x30017, 6: 0x30017}[level]   # follows the chips
    if full: ref = min(ref, 0xc005d)
    assert all(regs[0x10800030 + i * 0x100000] == ref for i in range(4)), regs[0x10800030]
    return r64(HEAT + 0xa0)
assert [poll(x) for x in (3, 4, 3)] == [1552000, 1464000, 1552000]               # Samsung's rule
assert write('heat 0') == 0 and r64(HEAT + 0x18) == local['heat_check_moved'] and 'heat_rule=moved heat_level=3' in show()
assert [poll(x) for x in (3, 4, 4)] == [1552000] * 3                             # moved: 4 stays fast
poll(5); assert poll(5) == 1464000 and poll(6) == 1464000                        # hotter: limited after one more look
poll(4); assert poll(4) == 1552000 and poll(3) == 1552000                        # and back
assert write('heat 1') == 0 and r64(HEAT + 0x18) == CHECK and S['flush'] == 2
assert [poll(x) for x in (4, 3)] == [1464000, 1552000]
# refresh never slower than normal, on its own and together with the heat rule
assert [poll(x) for x in (1, 2)] == [1552000] * 2 and write('refresh 1') == 0 and 'heat_rule=stock' in show()
assert [poll(x, True) for x in (1, 2, 3, 4, 3)] == [1552000] * 3 + [1464000, 1552000] and 'refresh=000c005d 000c005d' in show()
assert write('heat 0') == 0 and [poll(x, True) for x in (2, 4, 1)] == [1552000] * 3
assert write('refresh 0') == 0 and [poll(x) for x in (2, 4, 1)] == [1552000] * 3 and write('refresh 1') == 0
assert write('heat 1') == 0 and poll(2, True) == 1552000 and write('refresh 0') == 0 and r64(HEAT + 0x18) == CHECK and poll(2) == 1552000
poll(3); assert write('heat 0') == 0
# holding one of Samsung's lower levels
assert write('cap 1552000') == -22 and write('cap 100') == -22
def QOS(v):
    S['cap'] = v; w64(DATA + 0x120, min(v, 1552000))
assert write('set 1600 850000') == 0 and write('cap 1464000') == 0 and write('set 1600 850000') == -11
assert write('cap 0') == 0 and write('set 1600 850000') == 0 and write('stock') == 0

# ---- one short test with everything stopped --------------------------------
def bad_read(uc, acc, addr, size, val, ud):
    """byte lane 1 of channel 2 reads wrong data (right when read again) once its delay moves by 10 or more"""
    if S['mux'] == 'pll' and S.get('late') and regs[0x10800038] & 63 == 36:             # lane a gets what belongs 8 beats on
        x = bytearray(u.mem_read(addr, 8)); x[::2] = u.mem_read(addr + 16, 8)[::2]; u.mem_write(addr, bytes(x)); return
    if S['mux'] != 'pll' or S['now'][0] == 1552: return
    w = regs.get(0x10a20030, 0) >> 8 & 0xff
    if w >= 20 and not addr & 1: u.mem_write(addr, b'\xaa' * 8); return              # everything wrong
    if w >= 10 and not addr & 0xfff: u.mem_write(addr, bytes([u.mem_read(addr, 1)[0]]) + bytes([u.mem_read(addr + 1, 1)[0] ^ 4]))
u.hook_add(UC_HOOK_MEM_READ, bad_read, begin=NC, end=NC + (8 << 20) - 1)
shown = lambda: (seq.clear(), run(local['shot_show'], 0, 0), ''.join(seq))[2]
def shot(s):
    S['hist'] = []; S['stopped'] = False; S['bus0'] = 0; S['cl'] = True
    r = write(s); S['stopped'] = False
    assert S['bus0'] == 0 and S.get('ccore', 0) == 0 and S['cl'] and S['uv'] == 806250; same()
    if S['hist']: assert S['hist'][-1][:3] == (1552, S['hist'][0][1], [stock_row] * 4), S['hist'][-1]
    assert not any(v for k, v in regs.items() if k & 0xff0ff in (0x20020, 0x20030)), 'offsets left behind'
    return r
for bad in ('shot 1552', 'shot 1540 900000 2', 'shot 1808 956250 2', 'shot 1808 900000 0', 'shot 1808 900000 2 c4.30:ff:1',
            'shot 1808 900000 2 c0.4:ff:1', 'shot 1808 900000 2 junk'):
    assert shot(bad) == -22 and not S['hist'], bad
u.mem_write(HEAP + 0xf000, b'\1' * 0x1000)                             # storage busy at first
assert shot('shot 1808 900000 2 c2.30:ff00:900 c1.20:ff:85\n') == 0; t = shown(); print(t)
(mhz, uv, rows, ph), back = S['hist']
assert (mhz, uv) == (1808, 900000) and rows[0][5] == 1808 and rows[0][1] != stock_row[1]
assert ph[0x10a20030] == 0x900 and ph[0x10920020] == 0x85
assert 'err=0 warm=0 lane0=0 lane1=0' in t and 'passes=2 ' in t
assert len(PAGES) == 128 and len({p >> 29 for p in S['phys'][0]}) == 8
assert shot('shot 1808 900000 1 c2.30:ff00:a00') == 0; t = shown(); print(t)
assert 'late=0,0 early=0,0 other=0,64 of 32768 words' in t
assert 'err=0 warm=0 lane0=0 lane1=64 dq=0400 beat=0001 in_ram=0 reading=64' in t
assert 'first pa=%x ' % S['phys'][0][0] in t
assert shot('shot 1808 900000 9 c2.30:ff00:1400 c2.50:1000000:1000000') == 0; t = shown(); print(t)
assert 'err=0' in t and 'passes=1 ' in t and regs[0x10a20050] == 0 and shot('shot 1808 900000 1 c2.50:ff:1') == -22
assert shot('shot 1552 850000 1') == 0 and S['hist'][0][:3] == (1552, 850000, [stock_row] * 4)
assert write('rl 36') == 0
for f in (1552, 1936):
    assert shot('shot %d 900000 2' % f) == 0 and 'err=0 warm=0 lane0=0' in shown()
    assert S['hist'][0][0] == f and [x[2] & 63 for x in S['hist'][0][2]] == [36] * 4 and rl() == stock_rl
assert write('rl 32') == 0
# one shared write delay through the table's field: there while the test runs, gone after it
S['hist'] = []; assert shot('shot 1744 900000 1 c0.b8:ff:7 c1.b8:ff:7 c2.b8:ff:7 c3.b8:ff:7') == 0
F = [h for h in S['hist'] if h[0] == 1744]; assert F and all(v & 0xff == 7 for h in F for k, v in h[3].items() if k & 0xff0ff == 0x200b8), F
assert all(regs[0x108200b8 + i * 0x100000] & 0xff == 0 for i in range(4)) and S['now'][0] == 1552
S['mr2'] = 0; assert shot('shot 1552 900000 2 d2:4732bbe4 d11:2008b8 p5:2400b0') == 0 and S['hist'][0][2][0][2] == 0x4732bbe4 and rl() == stock_rl
S['late'] = 1; assert shot('shot 1552 900000 1 d2:4732bbe4') == 0; t = shown(); print(t); S['late'] = 0
assert int(re.search(r'late=(\d+),0 early=0,0', t)[1]) > 20
assert [shot('shot 1552 900000 2 ' + x) for x in ('d5:0', 'd11:2108b8', 'p6:0', 'q4:0', 'd2')] == [-22] * 5
S['lockmax'] = 1700; x = shot('shot 1808 900000 1'); assert x == -5 and [h[0] for h in S['hist']] == [1552], (x, S['hist']); S['lockmax'] = 2048
for i in range(4): regs[0x10890014 + i * 0x100000] = 1 << 17                 # background correction on: refuse
assert shot('shot 1808 900000 1') == -6 and not S['hist']
for i in range(4): regs[0x10890014 + i * 0x100000] = 0
assert write('set 1600 850000') == 0 and write('stock') == 0
regs[0x105c4084] = 0xf; assert shot('shot 1808 900000 1') == -112 and not S['hist'] and 'disp=f' in shown(); regs[0x105c4084] = 0
# somebody else on the RAM: before the test it never starts, during the test it ends at once
S['traffic'] = 3; S['naps'] = 0; assert shot('shot 1808 900000 1') == 0 and S['naps'] == 3 and len(S['hist']) == 2; S['traffic'] = 3
regs[0x105c4084] = 0xf; assert shot('shot 1808 900000 1') == -112 and not S['hist']; regs[0x105c4084] = 0; S['traffic'] = 0
S['late_traffic'] = 7; assert shot('shot 1808 900000 200') == -121 and len(S['hist']) == 2; t = shown(); print(t); S['late_traffic'] = S['extra'] = 0
assert 'others=0 before, 7 during' in t and 'passes=1 ' in t and shot('shot 1808 900000 1') == 0 and 'others=0 before, 0 during' in shown()
print('stopped-phone tests passed')

# who uses the RAM: idle, then somebody on the other blocks' port
assert write('quiet 0') == -22 and write('quiet 41') == -22
regs[0x105c4004] = 0xf; regs[0x105c0724] = 1; S['traffic'] = 0
def quiet():
    n = len(S.get('runs', [])); S['stopped'] = False; assert write('quiet 1') == 0 and S['stopped']; S['stopped'] = False
    assert len(S.get('runs', [])) == n; seq.clear(); run(local['quiet_show'], 0, 0); return ''.join(seq)
t = quiet(); print(t); assert 'slices=20 dev_beats=0 dev_slices=0 cpu_beats=0 cpu_slices=0 longest_quiet=20 ' in t and 'aud=f ' in t and 'modem_phy=1' in t and 'wifi_phy=0' in t
S['traffic'] = 3; t = quiet(); print(t); S['traffic'] = 0
assert 'dev_slices=20 cpu_beats=0 cpu_slices=0 longest_quiet=0 ' in t and 'dev_beats=0' not in t
# the tool dies: closing its file must bring everything back
F1, F2 = HEAP + 0xe400, HEAP + 0xe500
def fwrite(f, s): u.mem_write(HEAP + 0x9000, s.encode() + b'\0'); return run(local['mif_write'], f, HEAP + 0x9000, len(s), 0)
assert fwrite(F1, 'keep') == 4 and write(ON) == 0 and write('set 1856 900000') == 0
run(local['mif_close'], 0, F2); assert S['now'][0] == 1856 and offs() == L
run(local['mif_close'], 0, F1); assert S['now'] == (1552, 806250, [stock_row] * 4) and offs() == [0] * 8 and not held; same()
assert write('set 1856 900000') == -1 and write('hold') == 0
run(local['mif_close'], 0, F1); assert write('set 1600 850000') == 0 and write('stock') == 0 and write('heat 0') == 0

S['lockmax'] = 1700                                                   # a PLL that will not lock
assert write('set 1712 875000') == -5, 'no-lock step must fail'
assert S['now'] == (1552, 806250, [stock_row] * 4) and S['cl']; same()
print('no lock at 1712:', [l for l in log if 'running' in l])
S['lockmax'] = 2048

assert write(ON) == 0 and write('set 1600 850000') == 0 and offs() == L     # devfreq leaves by itself, returns, then stock
run(sym['exynos7_devfreq_mif_set_freq'], DATA, 3, 0); assert S['now'][0] == 1026 and offs() == [0] * 8; w64(DATA + 0x120, 1026000)
assert 'running=0' in show() and write('set 1616 850000') == -11
run(sym['exynos7_devfreq_mif_set_freq'], DATA, 0, 3); assert S['now'] == (1552, 806250, [stock_row] * 4), S['now']
assert offs() == [0] * 8
w64(DATA + 0x120, 1552000); assert write('stock') == 0
assert write('set 1600 850000') == 0 and S['now'][0] == 1600          # unloading goes back to stock
run(local['pm_event'], 0, 3, 0); assert S['now'][0] == 1552 and r32(PF + 0x1a0) == 1464000 and r64(HEAT + 0x18) == CHECK
assert write('hold') == 0 and write('set 1600 850000') == 0
run(local['inferno_mif_exit']); assert S['now'] == (1552, 806250, [stock_row] * 4) and not held; same()
assert 'nb' not in S and offs() == [0] * 8 and not PAGES and S['unmapped'] == 8 and S['disk_put']
print('all emulator checks passed')
