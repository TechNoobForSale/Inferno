#!/usr/bin/env python3
"""Runs crossbar.ko in the emulator on the kernel's complete clock tree, next to a second kernel without the module.

usage: test_crossbar.py Image kallsyms.txt crossbar.ko [steps [seed]]      (needs unicorn, pyelftools)

Both kernels get the same INT levels, RAM levels, power domains and other users of the clocks. After every step each of the clocks in the
chip has to be the same in both, except for the crossbar and the display's scalers, and every single write is checked on the way.
"""
import os, random, re, sys
from elftools.elf.elffile import ELFFile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + '/../../kernel')
import emu, world
from world import INT_KHZ, INT_UV, VPP_MHZ, CCORE, TOPC

image, kallsyms, ko = sys.argv[1:4]; STEPS = int(sys.argv[4]) if len(sys.argv) > 4 else 400
MOD = 0xffffffbffc000000
TOPC2, CON = TOPC + 0x208, TOPC + 0x130
SLOW, FAST = 234 << 16 | 6 << 8 | 1, 150 << 16 | 6 << 8

class Phone(world.World):
    """checks every write to a clock register"""
    module = guard = False; worst = writes = 0
    def __init__(self):
        super().__init__(image, kallsyms)
        up = {}
        for n, h in self.hw.items():
            for p in h.get('parents', []): up.setdefault(p, []).append(n)
        self.up = up
        self.wires = {'mfc_pll', 'dout_sclk_mfc_pll', 'sclk_mfc_pll_a', 'sclk_mfc_pll_b', 'ffac_topc_mfc_pll_div2', 'ffac_topc_mfc_pll_div4', 'mout_mfc_pll_cmuc'}
        def under(n, seen):
            for c in up.get(n, []):
                if c not in seen: seen.add(c); under(c, seen)
            return seen
        self.can = under('mfc_pll', set()); self.xbar = under('mout_aclk_ccore_532', {'mout_aclk_ccore_532'}); self.vpp = under('mout_aclk_vpp0_400', {'mout_aclk_vpp0_400'}) | under('mout_aclk_vpp1_400', {'mout_aclk_vpp1_400'})
        isp = [n for n in self.can if n.startswith('dout_aclk_isp')]                    # Samsung registered their gates in front of the dividers
        self.ends = [n for n in self.can if self.hw[n]['kind'] == 'gate' and n not in self.wires or n not in up and n not in self.wires and n not in isp]
        self.guard = True
    def after(self, a, old, v):
        self.writes += 1; v = self.r32(a)
        if not self.guard: return
        f = self.crossbar(); assert f, 'the crossbar has no clock'; self.worst = max(self.worst, f)
        if f > 532.1: assert self.module and self.origin('dout_aclk_ccore_532')[-1] == 'mfc_pll' and self.uv[self.VR] == 900000 and self.top_now(), ('too fast', f, self.level, self.going)
        if a == TOPC2 and (old ^ v) & 15 and v & 15 == 3 and self.module and v & 15 != self.books(): assert self.r32(CON) >> 29 & 5 == 5, 'the source is not steady yet'
        if self.r32(CON) >> 31 and self.r32(CON) & 0x3ff3f07 == FAST:
            assert self.module
            got = [n for n in self.ends if n not in self.xbar and self.hz(n) and self.origin(n)[-1] == 'mfc_pll']; assert not got, ('somebody gets 600 MHz', got)
        self.scalers()
    def top_now(self): return self.level == 0 and not self.going or self.going and self.going[1] == 0
    def books(self): return [self.known['cci_pll'], self.known['mfc_pll']].index(self.r64(self.clk('mout_aclk_ccore_532') + 0x18)) + 2 if self.r64(self.clk('mout_aclk_ccore_532') + 0x18) in (self.known['cci_pll'], self.known['mfc_pll']) else -1
    def moved(self): self.scalers()
    def scalers(self):
        """Samsung's own table says how much voltage a speed of the scalers needs"""
        if not getattr(self, 'ok', 0) or 'pd-vpp' not in self.power or not hasattr(self, 'vpp'): return
        uv = self.uv[self.VI]; most = max(m for m, x in zip(VPP_MHZ, INT_UV) if x <= uv)
        for n in ('top_aclk_vpp0_400', 'top_aclk_vpp1_400'): f = self.hz(n) / 1e6; assert f <= most + 1, ('scaler too fast', f, most, uv)

# ---- load the module: everything it needs from the kernel is the real function, or its stand-in below ----
class Module:
    def __init__(self, k):
        self.k = k; u = k.u; u.mem_map(MOD, 0x20000); elf = ELFFile(open(ko, 'rb')); secs = list(elf.iter_sections()); at, p = {}, MOD
        for i, s in enumerate(secs):
            if s['sh_flags'] & 2 and s['sh_size']: at[i] = p; u.mem_write(p, s.data() if s['sh_type'] != 'SHT_NOBITS' else bytes(s['sh_size'])); p = p + s['sh_size'] + 0xfff & ~0xfff
        tab = elf.get_section_by_name('.symtab'); self.at = {y.name: at[y['st_shndx']] + y['st_value'] for y in tab.iter_symbols() if y['st_shndx'] in at}
        def value(i):
            y = tab.get_symbol(i); return at[y['st_shndx']] + y['st_value'] if y['st_shndx'] != 'SHN_UNDEF' else k.sym[y.name]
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
        self.out, self.proc, self.hold, self.nap, self.looks, self.clock, self.visit, self.stuck = [], {}, 0, None, 0, 0, None, False
        T = k.text
        def lookup(n, *_): return k.sym.get(T(n), 0)
        def fmt(m, f, *a):
            sp = u.reg_read(emu.UC_ARM64_REG_SP); it = iter(list(a) + [k.r64(sp + 8 * j) for j in range(12)])
            def one(x):
                if x[0] == '%%': return '%'
                v = next(it)
                return T(v) if x[0] == '%s' else '%08x' % (v & 0xffffffff) if 'x' in x[0] else str(v if 'l' in x[0] else (v & 0xffffffff) - (1 << 32 if x[0] == '%d' and v >> 31 & 1 else 0))
            self.out.append(re.sub(r'%%|%(?:llu|lu|u|d|s|08x)', one, T(f))); return 0
        def sleep(us):
            k.pause(us); self.clock += us * 1000; self.looks += 1
            if self.visit and not k.locked and not k.own: v = self.visit; self.visit = None; return v
            return 0
        def tv(ns, *_): u.reg_write(emu.UC_ARM64_REG_X0 + 1, ns % 10**9 // 1000); return ns // 10**9
        def qos(r, v, *_):
            if r != self.at['hold']: k.sent[r] = v & 0xffffffff; return 0
            self.hold = v & 0xffffffff; k.w64(k.DF + 0x350, k.khz); return 0
        def mdelay(ms, *_):
            """Samsung's INT driver reacts to the request, in another thread"""
            if self.stuck or self.hold <= k.khz: return 0
            return self.at_int(self.hold)
        def udelay(us, *_):
            k.pause(us); self.waits += us > 9
            if self.visit and not k.locked and us > 9: v = self.visit; self.visit = None; return v
            return 0
        for n, f in dict(kallsyms_lookup_name=lookup, __ioremap=lambda pa, *_: {0x10570000: TOPC}[pa], __iounmap=lambda *_: 0, proc_create_data=lambda n, m, p, o, d, *_: self.proc.update({T(n): o}) or 1,
                         remove_proc_entry=lambda n, *_: self.proc.pop(T(n)) and 0, seq_printf=fmt, seq_puts=lambda m, s, *_: self.out.append(T(s)) or 0, __copy_from_user=lambda a, b, n, *_: u.mem_write(a, bytes(u.mem_read(b, n))) or 0,
                         register_pm_notifier=lambda nb, *_: self.proc.update(pm=nb) or 0, unregister_pm_notifier=lambda *_: self.proc.pop('pm') and 0, pm_qos_add_request_trace=lambda *a: self.proc.update(qos=(a[3], a[4])) or 0,
                         pm_qos_update_request=qos, pm_qos_remove_request=lambda *_: self.proc.pop('qos') and 0, kthread_create_on_node=lambda f, *_: self.proc.update(thread=f) or k.TASK, wake_up_process=lambda *_: 1,
                         kthread_stop=lambda *_: self.proc.pop('thread') and 0, kthread_should_stop=lambda *_: int(self.looks >= self.goal), usleep_range=lambda a, b, *_: sleep(2000), msleep=mdelay, ktime_get=lambda *_: self.clock,
                         ns_to_timeval=tv, synchronize_sched=lambda *_: 0, __udelay=udelay, __const_udelay=lambda x, *_: udelay(x / 4295)).items():
            if n in k.sym: k.hook(n, f)
        self.goal = self.waits = 0
    def at_int(self, khz):
        """exynos7_devfreq_int_target() in the place of a sleep"""
        k = self.k; a = k.get(16); k.w64(a, khz); k.khz = khz; self.after_int = khz
        return k.sym['exynos7_devfreq_int_target'], (k.DEV, a, 0)
    def call(self, f, *a): r = self.k.call(self.at[f], *a, limit=60000000); return r - (1 << 32) if r >> 31 == 1 else r - (1 << 64) if r >> 63 else r
    def write(self, s): a = self.k.get(16); self.k.u.mem_write(a, s.encode() + b'\0'); return self.call('store', 0, a, len(s), 0)
    def read(self): self.out.clear(); assert self.call('show', 0, 0) == 0; return ''.join(self.out)
    def work(self, looks): self.looks, self.goal = 0, looks; assert self.call('work', 0) == 0

# ---- two phones: a has Samsung's kernel, b the same with the module ----------------------------------------------------------
random.seed(int(sys.argv[5]) if len(sys.argv) > 5 else 600)
a, b = Phone(), Phone(); b.module = True; m = Module(b); wish = 400000
def both(f): f(a); f(b)
def int_to(khz):
    global wish
    wish = khz; a.int_to(khz); b.int_to(max(khz, m.hold))
def same(state):
    """every clock that something is connected to runs alike in both"""
    fast = b.crossbar() > 532.1; lv = INT_KHZ.index(b.khz); moved = b.r32(m.at['moved']) & 255
    for n in a.ends + [x for x in a.hw if a.hw[x]['kind'] == 'gate' and x not in a.can and x not in a.wires]:
        x, y = a.hz(n), b.hz(n)
        if n in a.xbar: assert abs(y - x * (600 / 532 if fast else 1)) < 1e6, (state, n, x, y)
        elif n in a.vpp and moved and x:
            want = {9: 266, 10: 532 / 3, 11: 133}.get(lv, VPP_MHZ[lv]) * 1e6; assert abs(x - VPP_MHZ[lv] * 1e6) < 1e6 and abs(y - want) < 1e6 and y >= x - 1, (state, n, x, y, lv)
        elif n == 'sclk_cci_pll_a' and moved: assert y in (x, 532e6)            # the way of CCI_PLL to the scalers
        else: assert x == y, (state, n, x, y, b.origin(n), a.origin(n))
    assert a.crossbar() == CCORE[a.level], (state, a.crossbar(), a.level)
def free(): return b.users('mfc_pll') == 0 and b.level == 0
SAW = {}
def stock(k):
    """what the module changes, as Samsung has it"""
    lists = [k.r64(0xffffffc0015428c8 + 8 * i) for i in range(21)]; ops = k.r64(k.clk('mfc_pll') + 8)
    uv = []
    for f in INT_KHZ: o = k.call('opp_find_freq_exact', k.DEV, f, 1); uv.append(k.r64(o + 32))
    return lists, uv, k.r64(k.RAM + 0x148), k.where(k.r64(ops + 0x20)), k.r32(TOPC2) & 15, k.r32(CON) & 0x3ff3f07
both(lambda k: k.domain('pd-vpp', True)); both(lambda k: k.domain('pd-disp', True)); int_to(200000); same('start')
before = stock(b); assert before == stock(b) and before[1] == INT_UV and before[5] == SLOW
assert m.call('start') == 0 and stock(b) == before; same('loaded'); print(m.read(), end='')
for bad in ('668\n', '601', 'x', '0', '6000000'): assert m.write(bad) == -22, bad
assert m.write('532\n') == 4 and stock(b) == before
m.stuck = True; assert m.write('600\n') == -16 and stock(b) == before; m.stuck = False; both(lambda k: k.int_to(wish)); same('INT stays low'); print('loading changes nothing, and without a higher INT nothing starts')

assert m.write('600\n') == 4 and m.hold == 0; both(lambda k: k.int_to(wish)); same('on')
now = stock(b); assert now[1][:9] == INT_UV[:9] and now[1][9:] == INT_UV[8:11] and now[0][:8] == before[0][:8] and now[0][10:] == before[0][10:] and now[4] == 2, now
assert b.call('vpp_get_int_freq', 127000) == a.call('vpp_get_int_freq', 127000) == 200000
for need in range(1000, 420000, 1000): assert b.call('vpp_get_int_freq', need) == a.call('vpp_get_int_freq', need)
print('the display still asks for the same INT levels as before')
both(lambda k: k.ram_to(0)); assert b.crossbar() == 600 and a.crossbar() == 532; same('600'); m.work(1100); print(m.read(), end='')
for x in INT_KHZ + INT_KHZ[::-1] + [random.choice(INT_KHZ) for _ in range(60)]: int_to(x); assert b.crossbar() == 600 and b.users('mfc_pll') == 0; same(x)
print('INT at every level: the crossbar keeps 600 MHz, and the scalers are never slower than with Samsung')
for x in [random.randrange(13) for _ in range(150)]: both(lambda k: k.ram_to(x)); assert b.crossbar() == (600 if x == 0 else CCORE[x]); same(x)
print('RAM at every level: 600 MHz only at the highest one')

# ---- others want the source: real ones (video, camera, scaler) and made-up ones, at any time -------------------------------------
gates = [n for n in b.ends if b.hw[n]['kind'] == 'gate' and n not in b.vpp and n not in b.xbar and not any(n in g.split() for g in world.GATES.values())]
muxes = [n for n, h in b.hw.items() if h['kind'] == 'comp_mux' and n in b.can and n not in b.xbar and n not in b.vpp and n not in b.wires and 'pll' not in n]
print('%d switches can choose the source, %d other gates are behind them' % (len(muxes), len(gates)))
def reach(n):
    out, todo = [], [n]
    while todo:
        for c in b.up.get(todo.pop(), []): todo.append(c); out.append(c)
    return [c for c in out if c in gates]
below = {n: reach(n) for n in muxes}
def parent(k, n, p): assert k.call('clk_set_parent', k.clk(n), k.clk(p), limit=20000000) == 0
held, counts, back = [], {}, 0
def step():
    global back
    r = random.random(); was = b.crossbar() == 600
    if r < .25: int_to(random.choice(INT_KHZ[7:] + INT_KHZ)); what = 'INT %d' % wish
    elif r < .40: x = random.choice([0, 0, 0, 1, 2, 3, 5, 9]); both(lambda k: k.ram_to(x)); what = 'RAM %d' % x
    elif r < .62: d = random.choice(list(world.GATES)); on = d not in b.power; both(lambda k: k.domain(d, on)); what = d + (' on' if on else ' off')
    elif r < .80 and not held:                                       # a switch goes to the source, or somewhere else, and something behind it is switched on
        n = random.choice([x for x in muxes if below[x]]); near = [x for x in b.hw[n]['parents'] if x == 'mfc_pll' or x in b.can and 'mfc' in x]; p = random.choice(near if near and random.random() < .8 else b.hw[n]['parents'])
        first = b.source(n); both(lambda k: parent(k, n, p)); g = random.choice(below[n]); held.append((g, n, first)); both(lambda k: k.on(g)); what = n + ' to ' + p + ', ' + g + ' on'
    elif held: g, n, first = held.pop(); both(lambda k: k.on(g, -1)); both(lambda k: parent(k, n, first)); what = g + ' off'
    else: what = 'nothing'
    back += was and b.crossbar() < 532.1 and b.level == 0
    same(what); counts[what.split()[0].split('_')[0]] = counts.get(what.split()[0].split('_')[0], 0) + 1
    if b.users('mfc_pll'): assert b.r32(CON) & 0x3ff3f07 == SLOW
    if random.random() < .5: m.work(26); assert b.crossbar() == (600 if free() else CCORE[b.level]), (what, b.crossbar(), b.level, b.users('mfc_pll')); same('later')
for i in range(STEPS): step()
print('%d random steps %s: %d times somebody took the source while the crossbar had it, always at 468 MHz, and no other clock differed' % (STEPS, counts, back)); assert back
while held: g, n, first = held.pop(); both(lambda k: k.on(g, -1))
for n in muxes: both(lambda k: parent(k, n, 'mout_bus0_pll_cmuc' if 'mout_bus0_pll_cmuc' in b.hw[n]['parents'] else b.hw[n]['parents'][0]))
for d in world.GATES: both(lambda k: k.domain(d, d in ('pd-vpp', 'pd-disp')))
int_to(200000); both(lambda k: k.ram_to(0)); m.work(26); assert b.crossbar() == 600; same('quiet again'); print(m.read(), end='')

int_to(400000); tried = 0; always = {n for n in b.can if b.hw[n]['kind'] == 'gate' and b.hz(n) and not b.users(n)}      # Samsung leaves some gates open without a user
for n in [x for x in muxes if below[x]]:
    for p in [p for p in b.hw[n]['parents'] if p == 'mfc_pll' or p in b.can]:
        for early in (0, 1):                                         # the switch first and then the user, or a user who is there already
            g = below[n][0]; first = b.source(n)
            if not early and always & set(below[n]): continue        # without a clock (this source is off) such a block would hang with Samsung too
            assert b.crossbar() == 600 and not b.users('mfc_pll') and not a.users('mfc_pll'), (n, p)
            for x in ((n, p), g)[::-1 if early else 1]: both(lambda k: k.on(x) if x == g else parent(k, *x))
            same((n, p, g)); u = b.users('mfc_pll'); assert u == a.users('mfc_pll')
            if u: tried += 1; assert b.crossbar() == 532 and b.r32(CON) & 0x3ff3f07 == SLOW and b.r32(CON) >> 31, (n, p, g, b.crossbar()); m.work(26); assert b.crossbar() == 532
            for x in ((n, first), g)[::1 if early else -1]: both(lambda k: k.on(x, -1) if x == g else parent(k, *x))
            assert not b.users('mfc_pll'), (n, p, g); m.work(26); assert b.crossbar() == 600, n; same(n)
print('every switch by itself while the crossbar had 600 MHz: %d ways to the source tried, each user got 468 MHz and the crossbar 532 at once' % tried); assert tried > 60

# ---- somebody comes exactly while the source is on its way to 600 -----------------------------------------------------------------
g = b.clk('sclk_mfc_pll_a'); assert a.call('clk_prepare', a.clk('sclk_mfc_pll_a')) == 0 and b.call('clk_prepare', g) == 0
for n in range(6):
    b.ram_to(1); assert b.crossbar() == 532; m.waits = 0; m.visit = None; real = m.visit
    def later(k=n): m.visit = ('clk_enable', (g,))
    count = [0]; old = b.wait
    def wait(us, k=n, c=count):
        if us > 9 and not b.locked and b.r32(CON) & 0x3ff3f07 == FAST: c[0] += 1; m.visit = ('clk_enable', (g,)) if c[0] == k + 1 else None
    b.wait = wait; b.ram_to(0); b.wait = old
    hit = b.users('mfc_pll') == 1; assert hit == (count[0] > n), (n, count)
    if hit: assert b.crossbar() == 532 and b.r32(CON) & 0x3ff3f07 == SLOW and b.r32(CON) >> 31; b.call('clk_disable', g); m.work(26)
    assert b.crossbar() == 600; m.visit = None
print('somebody who comes while the source is changing gets 468 MHz too')
b.steady = False; b.ram_to(1); b.ram_to(0); assert b.crossbar() == 532 and b.r32(CON) & 0x3ff3f07 == SLOW and not b.r32(CON) >> 31; b.steady = True; m.work(26); assert b.crossbar() == 600
print('a source that never gets steady leaves the crossbar at 532')

# ---- sleep, off, unload ------------------------------------------------------------------------------------------------------------
nb = m.proc['pm']; assert b.r64(nb) == m.at['sleep_event']
assert m.call('sleep_event', nb, 3, 0) == 1 and b.crossbar() == 532 and b.r32(CON) & 0x3ff3f07 == SLOW and not b.r32(CON) >> 31
m.work(60); b.ram_to(1); b.ram_to(0); assert b.crossbar() == 532; same_level = b.level; assert m.call('sleep_event', nb, 4, 0) == 1; m.work(26); assert b.crossbar() == 600
print('sleep starts at 532 MHz, 600 comes back afterwards')
assert m.write('532\n') == 4; both(lambda k: k.int_to(wish)); assert stock(b) == before and b.crossbar() == 532 and 'thread' not in m.proc; both(lambda k: k.ram_to(0)); same('off')
for x in INT_KHZ: int_to(x); same(x)
assert m.write('600\n') == 4 and b.crossbar() == 600; both(lambda k: k.int_to(wish))
m.call('stop'); both(lambda k: k.int_to(wish)); assert stock(b) == before and b.crossbar() == 532 and not m.proc, (m.proc, stock(b), before); same('gone')
print('532 and rmmod bring everything back')
assert m.call('start') == 0; m.write('600\n'); m.stuck = True; b.int_to(200000); assert m.write('532\n') == -16 and b.crossbar() == 532; m.call('stop'); assert not m.proc; int_to(100000); int_to(200000); same('INT stuck at rmmod')

# ---- other kernels, and clocks that somebody changed before -------------------------------------------------------------------------
c = Phone(); c.module = True; n = Module(c); c.domain('pd-vpp', True); c.int_to(200000); clean = stock(c); reg = TOPC + 0x120
def refuse(at, value, code, size=4):
    old = bytes(c.u.mem_read(at, size)); c.guard = False; c.u.mem_write(at, value.to_bytes(size, 'little')); r = n.call('start'); c.u.mem_write(at, old); c.guard = True
    assert r == code and not n.proc and stock(c) == clean, (hex(at), r, n.proc)
row = 0xffffffc001543c38; mfc = c.clk('mfc_pll')
for at, value, size in ((0xffffffc00084472c, 0xd503201f, 4), (0xffffffc001a36648, 0, 8), (0xffffffc001a36660, 0, 8), (c.RAM + 0x148, 0xffffffc000842844, 8), (0xffffffc001543808, 1552000, 8), (0xffffffc001543808, 1912000, 8),
                        (row + 8, 600000000, 8), (row + 24, 0xffffffc001543f00, 8), (0xffffffc0015428c8 + 64, 0xffffffc0015434e8, 8), (0xffffffc001545ca8 + 9 * 32 + 8, 266000000, 8), (0xffffffc0015434e8 + 11 * 32 + 8, 133000000, 8)): refuse(at, value, -19, size)
for at, value in ((TOPC + 0x130, FAST), (reg, 150 << 16 | 6 << 8), (TOPC + 0x100, 0xa0960600)): refuse(at, value, -16)
assert n.call('start') == 0; n.call('stop'); assert stock(c) == clean; print('another kernel, another module or a source with another speed: refused, nothing changed')
print('ALL PASSED')
