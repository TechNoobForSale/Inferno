/*
 * One short RAM test at a chosen speed and signal timing, included by
 * inferno_mif.c.
 *
 * SPDX-License-Identifier: GPL-2.0
 *
 * Bad signal timing corrupts whatever uses the RAM, so nothing else may. All
 * CPUs stop with interrupts off (stop_machine), the test runs only when no
 * storage request is under way and nobody else (sound, modem, ...) has used the
 * RAM for 2 ms, and the test memory is mapped uncached, so the
 * caches keep holding the code, the stacks and everybody's unsaved lines. The
 * speed is reached and left inside that stop: Android never runs on it.
 *
 *   write "shot MHZ UV PASSES [cCHANNEL.REG:MASK:VALUE ...]"   (hex, PHY regs)
 *   " dN:VALUE" and " pN:VALUE" replace words of the DREX and PHY speed rows
 *   read  /proc/inferno_shot
 */
#include <linux/stop_machine.h>
#include <linux/vmalloc.h>
#include <linux/mm.h>
#include <linux/clk.h>
#include <linux/genhd.h>
#include <linux/blkdev.h>
#include <linux/cpumask.h>

#define VA_CCORE	0xffffffc000841c64UL	/* exynos7_devfreq_ccore_set_freq */
#define VA_PRESET	0xffffffc000840b1cUL	/* exynos7_devfreq_mif_preset */
#define D_CMU_MIF	0x78
#define D_VTMON		0xe0
#define SAFE_LEVEL	4	/* the switching PLL, 800 MHz */
#define SHOT_CPUS	8
#define SHOT_ORDER	4	/* 64 KB blocks */
#define SHOT_BLOCKS	16	/* per CPU, 1 MB */
#define SHOT_WORDS	(SZ_256K / 8)	/* per pass */
#define SHOT_REGS	24
#define SHOT_DISKS	4
#define SHOT_WORDS_MAX	8

struct shot_reg {
	void __iomem *addr;
	u32 mask, val, old;
	bool resync;
};

struct shot_tally {
	u32 lane[2];		/* wrong bits, even and odd bytes */
	u32 dq, beat;		/* which data lines, which beats of 16 */
	u32 in_ram, reading;	/* wrong again when read again, or right then */
	u32 passes;
	u32 seen, late[2], early[2], other[2];	/* words whose lane belongs 8 beats on or back */
	u64 want, got, pa;	/* the first one */
};

static struct {
	/* read by all, written while the RAM runs stock */
	int regs, words;
	struct shot_reg reg[SHOT_REGS];
	struct { u32 *at, val; } word[SHOT_WORDS_MAX];
	unsigned int mhz;
	unsigned int passes;
	struct mif_row row;
	/* moves between the CPUs during the test, rewritten for each */
	atomic_t arrived ____cacheline_aligned;
	atomic_t warm, done;
	int go, over, back;
	/* results */
	int err ____cacheline_aligned;
	u32 warm_bad, us, dll, disp, foreign, during, quiet_at;	/* transfers of others */
	struct shot_tally t[SHOT_CPUS] ____cacheline_aligned;
} sh;

static struct page *shot_block[SHOT_CPUS * SHOT_BLOCKS];
static u64 *shot_mem[SHOT_CPUS];
static struct block_device *shot_disk[SHOT_DISKS];
static struct clk *shot_bus0;
static void __iomem *disp_status;	/* power domain of the display */

/*
 * Who else is on the RAM? With all CPUs spinning in their caches at stock speed,
 * every transfer the memory controller counts belongs to somebody else.
 */
#define QUIET_SLICE	50	/* us */
static const struct { const char *name; u16 off; } quiet_domain[] = {	/* PMU, status words */
	{ "aud", 0x4004 }, { "cam0", 0x4044 }, { "cam1", 0x4064 }, { "disp", 0x4084 },
	{ "g3d", 0x4104 }, { "isp0", 0x4144 }, { "isp1", 0x4184 }, { "mfc", 0x41a4 },
	{ "mscl", 0x41c4 }, { "vpp", 0x41e4 },
	{ "wifi_phy", 0x071c }, { "modem_phy", 0x0724 },	/* bit 0 = its link has power */
};
static struct {
	unsigned int slices, busy_dev, busy_cpu, longest;
	u32 dev, cpu, own, cycles, disk;
	u32 dom[ARRAY_SIZE(quiet_domain)];
	atomic_t arrived;
	int over;
} qt;
static void __iomem *pmu;

static int (*mif_preset)(void *data, int level, int set) = (void *)VA_PRESET;
static void (*ccore_set)(int old, int level) = (void *)VA_CCORE;

/* ---- the test itself, everything it needs is cached ------------------- */
static inline u64 shot_word(u64 *x, int kind, int i)
{
	*x = *x * 6364136223846793005ULL + 1442695040888963407ULL;
	switch (kind) {
	case 1:		/* all lines flip on every beat */
		return ((*x >> 48) * 0x0001000100010001ULL) ^ 0xffff0000ffff0000ULL;
	case 2:		/* one lone beat, the hardest shape */
		return (i & 1 ? ~0ULL : 0) ^ (0xffffULL << ((*x >> 60) & 3) * 16);
	default:
		return *x ^ *x >> 29;
	}
}

static noinline void shot_pass(int slot, u32 n, struct shot_tally *t)
{
	const u64 seed = (n + 1) * 0x9e3779b97f4a7c15ULL ^ (u64)slot << 56;
	const int kind = n % 3;
	u64 *m = shot_mem[slot] + (n & 3) * SHOT_WORDS;
	u64 x = seed, back[2] = { 0, 0 };
	int i;

	for (i = 0; i < SHOT_WORDS; i += 2) {
		u64 a = shot_word(&x, kind, i), b = shot_word(&x, kind, i + 1);

		m[i] = a;
		m[i + 1] = b;
	}
	dsb();
	x = seed;
	for (i = 0; i < SHOT_WORDS; i++) {
		u64 want = shot_word(&x, kind, i), got = m[i], d = got ^ want;
		u64 before = back[i & 1], y = x, after;
		int k;

		back[i & 1] = want;
		if (likely(!d))
			continue;
		shot_word(&y, kind, i + 1);
		after = shot_word(&y, kind, i + 2);
		for (k = 0; k < 2; k++) {
			u64 lane = 0x00ff00ff00ff00ffULL << k * 8;

			if (!(d & lane))
				continue;
			if (!((got ^ after) & lane))
				t->late[k]++;
			else if (i > 1 && !((got ^ before) & lane))
				t->early[k]++;
			else
				t->other[k]++;
		}
		if (!t->dq) {
			t->want = want;
			t->got = got;
			t->pa = (n & 3) * SZ_256K + i * 8;	/* offset, for now */
		}
		for (k = 0; k < 64; k++) {
			if (!(d >> k & 1))
				continue;
			t->lane[k >> 3 & 1]++;
			t->dq |= 1 << (k & 15);
			t->beat |= 1 << ((i * 4 + k / 16) & 15);
		}
		if (ACCESS_ONCE(m[i]) == want)
			t->reading++;
		else
			t->in_ram++;
		if (t->lane[0] + t->lane[1] > 2000) {
			t->seen += i;
			sh.over = 1;
			break;
		}
	}
	if (i == SHOT_WORDS)
		t->seen += i;
	t->passes++;
}

/* ---- speed changes with everything stopped ---------------------------- */
static bool shot_wait(void __iomem *reg, u32 mask, u32 want)
{
	int i;

	for (i = 0; i < 1000; i++) {
		if ((readl(reg) & mask) == want)
			return true;
		udelay(1);
	}
	return false;
}

/* What the kernel's own switch does around clk_set_parent(). */
static bool shot_mux(int pll)
{
	void __iomem *topc = (void __iomem *)F64(D_TOPC);
	u32 v = readl(topc + 0x214) & ~BIT(20);
	bool ok;
	int i;

	writel(v | pll << 20, topc + 0x214);
	ok = shot_wait(topc + 0x1008, 7 << 16, 0);
	for (i = 0; i < 4; i++)
		ok &= shot_wait(((void __iomem **)(data + D_CMU_MIF))[i] + 0x1000,
				7 << 16, 0);
	return shot_wait(topc + 0x414, 0xf << 24, 0) && ok;
}

static bool shot_pll(int m)
{
	u32 con = readl(pll_con) & ~(PLL_PMS_MASK | PLL_EN);

	writel(con | PMS(3, m, 0), pll_con);
	writel(con | PMS(3, m, 0) | PLL_EN, pll_con);
	return shot_wait(pll_con, PLL_LOCK, PLL_LOCK);
}

static void shot_leave(void)
{
	int i;

	mif_preset(data, SAFE_LEVEL, 1);
	shot_mux(0);
	for (i = sh.regs; i-- > 0;)	/* not before: the fast speed needs them */
		writel(sh.reg[i].old, sh.reg[i].addr);
	shot_pll(388);
	mif_preset(data, 0, 0);
	shot_mux(1);
}

/* data beats, read and write, of all channels: port 0 = other blocks, 1 = CPUs */
static u32 quiet_beats(int port)
{
	u32 n = 0;
	int i;

	for (i = port; i < 8; i += 2)
		n += readl(ppmu[i] + 0x34) + readl(ppmu[i] + 0x38);
	return n;
}

/* the counters stand still while the driver reads them, start them again */
static void quiet_start(void)
{
	int i;

	for (i = 0; i < 8; i++)
		writel((readl(ppmu[i] + 4) & ~6) | 1, ppmu[i] + 4);	/* no reset */
}

/* All CPUs spin: is anybody else on the RAM? The lock sound reads every 50 us. */
static bool quiet_now(void)
{
	u32 n;

	quiet_start();
	n = quiet_beats(0);
	udelay(2000);
	sh.quiet_at = quiet_beats(0);
	sh.foreign = sh.quiet_at - n;
	return !sh.foreign;
}

static int shot_enter(void)
{
	int i;

	sh.disp = readl(disp_status);
	if (sh.disp & 0xf)		/* it reads the RAM on its own */
		return -EHOSTDOWN;
	for (i = 0; i < SHOT_DISKS; i++)
		if (shot_disk[i] && part_in_flight(&shot_disk[i]->bd_disk->part0))
			return -EBUSY;
	if (!quiet_now())
		return -EBUSY;
	for (i = 0; i < 4; i++) {
		if (!(readl(((void __iomem **)(data + D_CMU_MIF))[i] + 0x1000) & BIT(20)))
			return -ENXIO;
		/* no timing correction running in the background */
		if (readl(((void __iomem **)(data + D_VTMON))[i] + 0x14) & (BIT(28) | BIT(17)))
			return -ENXIO;
	}
	mif_preset(data, SAFE_LEVEL, 1);
	if (!shot_mux(0)) {
		mif_preset(data, 0, 0);
		shot_mux(1);
		return -ETIMEDOUT;
	}
	for (i = 0; i < sh.regs; i++)	/* in case we stop here */
		sh.reg[i].old = readl(sh.reg[i].addr);
	if (!shot_pll(sh.mhz / 4)) {
		shot_leave();
		return -EIO;
	}
	step.mhz = sh.mhz * 1000 != STOCK_KHZ || read_latency != 32 ? sh.mhz : 0;
	step.uv = 0;
	step.row = sh.row;
	lend();
	for (i = 0; i < sh.words; i++)
		*sh.word[i].at = sh.word[i].val;
	mif_preset(data, 0, 0);
	take_back();
	for (i = 0; i < sh.regs; i++) {
		struct shot_reg *r = &sh.reg[i];

		r->old = readl(r->addr);
		writel((r->old & ~r->mask) | (r->val & r->mask), r->addr);
		if (r->resync)			/* a pulse, makes the PHY take new offsets */
			writel(r->old, r->addr);
	}
	shot_mux(1);
	return 0;
}

static int shot_cpu(void *unused)
{
	int cpu = smp_processor_id(), slot, c, boss = 0, n;
	struct shot_tally t, w;

	memset(&t, 0, sizeof(t));
	memset(&w, 0, sizeof(w));
	for_each_online_cpu(c)
		boss = c;		/* the last one is a big core */
	slot = atomic_inc_return(&sh.arrived) - 1;
	if (slot >= SHOT_CPUS)
		return 0;
	while (atomic_read(&sh.arrived) < num_online_cpus())
		cpu_relax();

	/* at stock: loads code and address translations, and checks the test */
	for (n = 0; n < 4; n++)
		shot_pass(slot, n, &w);
	atomic_inc(&sh.warm);
	if (cpu == boss) {
		while (atomic_read(&sh.warm) < num_online_cpus())
			cpu_relax();
		sh.over = 0;
		sh.err = shot_enter();
		smp_wmb();
		ACCESS_ONCE(sh.go) = sh.err ? 2 : 1;
	} else {
		while (!ACCESS_ONCE(sh.go))
			cpu_relax();
	}
	if (ACCESS_ONCE(sh.go) == 1) {
		for (n = 4; !ACCESS_ONCE(sh.over); n++) {
			shot_pass(slot, n, &t);
			if (cpu == boss && (t.passes >= sh.passes || quiet_beats(0) != sh.quiet_at))
				ACCESS_ONCE(sh.over) = 1;
		}
	}
	atomic_inc(&sh.done);
	if (cpu == boss) {
		while (atomic_read(&sh.done) < num_online_cpus())
			cpu_relax();
		if (!sh.err) {
			sh.dll = readl(((void __iomem **)(data + D_PHY))[0] + 0xb4);
			shot_leave();
			sh.during = quiet_beats(0) - sh.quiet_at;
			if (sh.during)
				sh.err = -EREMOTEIO;	/* somebody met the test speed */
		}
		smp_wmb();
		ACCESS_ONCE(sh.back) = 1;
	} else {
		while (!ACCESS_ONCE(sh.back))
			cpu_relax();
	}
	/* back at stock, now results may go to RAM */
	if (t.dq)
		t.pa = page_to_phys(shot_block[slot * SHOT_BLOCKS + (t.pa >> 16)]) + (t.pa & 0xffff);
	sh.t[slot] = t;
	if (w.dq)
		sh.warm_bad = 1;
	return 0;
}

static int quiet_cpu(void *unused)
{
	int cpu = smp_processor_id(), i;
	u32 dev, cpus, d, c, first_dev, first_cpu, run = 0;
	struct shot_tally w;

	if (cpu != cpumask_first(cpu_online_mask)) {
		atomic_inc(&qt.arrived);
		while (!ACCESS_ONCE(qt.over))
			cpu_relax();
		return 0;
	}
	while (atomic_read(&qt.arrived) < num_online_cpus() - 1)
		cpu_relax();
	for (i = 0; i < ARRAY_SIZE(quiet_domain); i++)
		qt.dom[i] = readl(pmu + quiet_domain[i].off);
	for (i = 0; i < SHOT_DISKS; i++)
		if (shot_disk[i])
			qt.disk += part_in_flight(&shot_disk[i]->bd_disk->part0);
	quiet_start();
	udelay(QUIET_SLICE);		/* our own last cache misses */
	qt.cycles = readl(ppmu[1] + 0x48);
	first_dev = dev = quiet_beats(0);
	first_cpu = cpus = quiet_beats(1);
	for (i = 0; i < qt.slices; i++) {
		udelay(QUIET_SLICE);
		d = quiet_beats(0);
		c = quiet_beats(1);
		qt.busy_dev += d != dev;
		qt.busy_cpu += c != cpus;
		run = d == dev && c == cpus ? run + 1 : 0;
		if (run > qt.longest)
			qt.longest = run;
		dev = d;
		cpus = c;
	}
	qt.dev = dev - first_dev;
	qt.cpu = cpus - first_cpu;
	qt.cycles = readl(ppmu[1] + 0x48) - qt.cycles;
	/* proof that the counters see traffic: 512 KB of our own */
	memset(&w, 0, sizeof(w));
	shot_pass(0, 0, &w);
	qt.own = quiet_beats(1) - cpus + quiet_beats(0) - dev;
	smp_wmb();
	ACCESS_ONCE(qt.over) = 1;
	return 0;
}

/* ---- set-up ----------------------------------------------------------- */
static void shot_free(void)
{
	int i;

	for (i = 0; i < SHOT_CPUS; i++) {
		if (shot_mem[i])
			vunmap(shot_mem[i]);
		shot_mem[i] = NULL;
	}
	for (i = 0; i < ARRAY_SIZE(shot_block); i++) {
		if (shot_block[i])
			__free_pages(shot_block[i], SHOT_ORDER);
		shot_block[i] = NULL;
	}
	for (i = 0; i < SHOT_DISKS; i++) {
		if (shot_disk[i])
			blkdev_put(shot_disk[i], FMODE_READ);
		shot_disk[i] = NULL;
	}
}

/* 8 MB, spread over the whole RAM so that all chips take part */
static int shot_alloc(void)
{
	enum { TRY = 512, PAGES = SHOT_BLOCKS << SHOT_ORDER };
	struct page **got, **map;
	int n, i, j, have = 0, want = ARRAY_SIZE(shot_block);

	if (shot_mem[0])
		return 0;
	BUILD_BUG_ON(offsetof(struct hd_struct, in_flight) -
		     offsetof(struct hd_struct, __dev) != 0x298);
	for (i = 0; i < SHOT_DISKS; i++) {
		struct block_device *b = blkdev_get_by_dev(MKDEV(8, i * 16), FMODE_READ, NULL);

		shot_disk[i] = IS_ERR(b) ? NULL : b;
	}
	got = vzalloc((TRY + PAGES) * sizeof(*got));
	if (!shot_disk[0] || !got) {
		vfree(got);
		shot_free();
		return shot_disk[0] ? -ENOMEM : -ENODEV;
	}
	map = got + TRY;
	for (n = 0; n < TRY; n++) {
		got[n] = alloc_pages(GFP_KERNEL | __GFP_NOWARN | __GFP_NORETRY, SHOT_ORDER);
		if (!got[n])
			break;
	}
	/* one from each eighth of the RAM in turn, whatever is left at the end */
	for (j = 0; have < want && j < want + 8; j++)
		for (i = 0; i < n; i++)
			if (got[i] && (j >= want || (page_to_phys(got[i]) >> 29 & 7) == (j & 7))) {
				shot_block[have++] = got[i];
				got[i] = NULL;
				if (j < want || have == want)
					break;
			}
	for (i = 0; i < n; i++)
		if (got[i])
			__free_pages(got[i], SHOT_ORDER);
	for (i = 0; i < SHOT_CPUS && have == want; i++) {
		for (j = 0; j < SHOT_BLOCKS; j++) {
			struct page *p = shot_block[i * SHOT_BLOCKS + j];
			char *a = page_address(p);

			for (n = 0; n < PAGE_SIZE << SHOT_ORDER; n += 64)
				asm volatile("dc civac, %0" : : "r" (a + n));
			for (n = 0; n < 1 << SHOT_ORDER; n++)
				map[(j << SHOT_ORDER) + n] = p + n;
		}
		dsb();
		shot_mem[i] = vmap(map, PAGES, VM_MAP, pgprot_writecombine(PAGE_KERNEL));
		if (!shot_mem[i])
			have = 0;
	}
	vfree(got);
	if (have == want)
		return 0;
	shot_free();
	return -ENOMEM;
}

/* The driver lock is held and the RAM runs stock. */
static int shot_run(u32 uv)
{
	ktime_t t0;
	int i, ret;

	switch_level0(0, NULL, uv);		/* only the voltage */
	ccore_set(0, SAFE_LEVEL);		/* must not outrun the RAM's own clock */
	ret = clk_prepare_enable(shot_bus0);
	for (i = 0; !ret && i < 100; i++) {
		atomic_set(&sh.arrived, 0);
		atomic_set(&sh.warm, 0);
		atomic_set(&sh.done, 0);
		sh.go = sh.over = sh.back = 0;
		sh.err = 0;
		sh.warm_bad = 0;
		sh.during = 0;
		memset(sh.t, 0, sizeof(sh.t));
		t0 = ktime_get();
		ret = stop_machine(shot_cpu, NULL, cpu_online_mask);
		sh.us = ktime_to_ns(ktime_sub(ktime_get(), t0)) >> 10;
		if (sh.err != -EBUSY)
			break;
		msleep(10);
	}
	if (!ret) {
		clk_disable_unprepare(shot_bus0);
		ret = sh.err;
	}
	ccore_set(SAFE_LEVEL, 0);
	switch_level0(0, NULL, 0);
	return ret;
}

/* Changes nothing, runs at whatever Samsung speed the RAM has. */
static int do_quiet(unsigned int ms)
{
	struct mutex *lock = (struct mutex *)(data + D_LOCK);
	int ret;

	if (!ms || ms > 40)
		return -EINVAL;
	ret = shot_alloc();
	if (ret)
		return ret;
	do_stock();
	mutex_lock(lock);
	memset(&qt, 0, sizeof(qt));
	qt.slices = ms * 1000 / QUIET_SLICE;
	ret = stop_machine(quiet_cpu, NULL, cpu_online_mask);
	mutex_unlock(lock);
	return ret;
}

static bool shot_reg_ok(u32 off)
{
	switch (off) {		/* delays, offsets, per speed settings */
	case 0x20: case 0x30: case 0x50: case 0xb8: case 0xbc: case 0xc4: case 0xc8: case 0xcc:
		return true;
	}
	return false;
}

/* words of the speed rows that matter for latencies */
static u32 *shot_word_at(char table, unsigned int n, u32 val)
{
	if (table == 'd' && (n <= 4 || n == 6 || (n == 11 && (val & ~0xff) == 0x00200800)))
		return drex_row + n;
	if (table == 'p' && (n == 4 || n == 5 || n == 20 || n == 21))
		return phy_row + n;
	return NULL;
}

static int do_shot(const char *s)
{
	struct mutex *lock = (struct mutex *)(data + D_LOCK);
	unsigned int uv, ch, off;
	int used = 0, ret;

	sh.regs = sh.words = 0;
	if (sscanf(s, "shot %u %u %u%n", &sh.mhz, &uv, &sh.passes, &used) < 3)
		return -EINVAL;
	for (s += used; *s == ' '; s += used) {
		struct shot_reg *r = &sh.reg[sh.regs];
		char table;
		u32 val;

		if (s[1] == 'd' || s[1] == 'p') {
			if (sh.words == SHOT_WORDS_MAX ||
			    sscanf(s, " %c%u:%x%n", &table, &off, &val, &used) < 3)
				return -EINVAL;
			sh.word[sh.words].at = shot_word_at(table, off, val);
			sh.word[sh.words].val = val;
			if (!sh.word[sh.words++].at)
				return -EINVAL;
			continue;
		}
		if (sh.regs == SHOT_REGS)
			return -EINVAL;
		if (sscanf(s, " c%u.%x:%x:%x%n", &ch, &off, &r->mask, &r->val, &used) < 4 ||
		    ch > 3 || !shot_reg_ok(off))
			return -EINVAL;
		r->addr = ((void __iomem **)(data + D_PHY))[ch] + off;
		r->resync = off == 0x50;
		if (r->resync && r->mask != BIT(24))
			return -EINVAL;
		sh.regs++;
	}
	if ((*s && *s != '\n') || !held || !sh.passes || sh.passes > 200 ||
	    sh.mhz * 1000 < STOCK_KHZ || sh.mhz > MAX_MHZ || sh.mhz % 4 ||
	    uv < MIN_UV || uv > MAX_UV || uv % 6250 || mif_make_row(sh.mhz, read_latency, &sh.row))
		return -EINVAL;
	ret = shot_alloc();
	if (ret)
		return ret;
	do_stock();
	mutex_lock(lock);
	ret = F64(D_CUR_FREQ) == STOCK_KHZ ? shot_run(uv) : -EAGAIN;
	mutex_unlock(lock);
	return ret;
}

static int shot_show(struct seq_file *m, void *unused)
{
	struct shot_tally a, *t;
	int i, k, first = -1;

	mutex_lock(&op_lock);
	memset(&a, 0, sizeof(a));
	for (i = 0; i < SHOT_CPUS; i++) {
		t = &sh.t[i];
		a.lane[0] += t->lane[0];
		a.lane[1] += t->lane[1];
		a.dq |= t->dq;
		a.beat |= t->beat;
		a.in_ram += t->in_ram;
		a.reading += t->reading;
		a.passes += t->passes;
		a.seen += t->seen;
		for (k = 0; k < 2; k++) {
			a.late[k] += t->late[k];
			a.early[k] += t->early[k];
			a.other[k] += t->other[k];
		}
		if (t->dq && first < 0)
			first = i;
	}
	seq_printf(m, "err=%d warm=%u lane0=%u lane1=%u dq=%04x beat=%04x in_ram=%u reading=%u passes=%u us=%u dll=%08x disp=%x\n",
		   sh.err, sh.warm_bad, a.lane[0], a.lane[1], a.dq, a.beat,
		   a.in_ram, a.reading, a.passes, sh.us, sh.dll, sh.disp);
	seq_printf(m, "late=%u,%u early=%u,%u other=%u,%u of %u words\n", a.late[0], a.late[1],
		   a.early[0], a.early[1], a.other[0], a.other[1], a.seen);
	seq_printf(m, "others=%u before, %u during\n", sh.foreign, sh.during);
	if (first >= 0)
		seq_printf(m, "first pa=%lx want=%016lx got=%016lx\n",
			   (unsigned long)sh.t[first].pa, (unsigned long)sh.t[first].want,
			   (unsigned long)sh.t[first].got);
	mutex_unlock(&op_lock);
	return 0;
}

static int quiet_show(struct seq_file *m, void *unused)
{
	int i;

	mutex_lock(&op_lock);
	seq_printf(m, "slices=%u dev_beats=%u dev_slices=%u cpu_beats=%u cpu_slices=%u longest_quiet=%u own_beats=%u cycles=%u disk=%u\n",
		   qt.slices, qt.dev, qt.busy_dev, qt.cpu, qt.busy_cpu, qt.longest, qt.own, qt.cycles, qt.disk);
	for (i = 0; i < ARRAY_SIZE(quiet_domain); i++)
		seq_printf(m, "%s=%x ", quiet_domain[i].name, qt.dom[i]);
	seq_puts(m, "\n");
	mutex_unlock(&op_lock);
	return 0;
}

static int quiet_open(struct inode *i, struct file *f)
{
	return single_open(f, quiet_show, NULL);
}

static const struct file_operations quiet_fops = {
	.owner = THIS_MODULE,
	.open = quiet_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

static int shot_open(struct inode *i, struct file *f)
{
	return single_open(f, shot_show, NULL);
}

static const struct file_operations shot_fops = {
	.owner = THIS_MODULE,
	.open = shot_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

static int shot_init(void)
{
	const char *name = *(const char **)(VA_MIF_CLK + 16);

	if (kallsyms_lookup_name("exynos7_devfreq_mif_preset") != VA_PRESET ||
	    kallsyms_lookup_name("exynos7_devfreq_ccore_set_freq.isra.4") != VA_CCORE ||
	    strcmp(name, "sclk_bus0_pll_mif"))
		return 7;
	shot_bus0 = *(struct clk **)(VA_MIF_CLK + 24);
	pmu = ioremap(0x105c0000, 0x5000);
	disp_status = pmu + 0x4084;
	return pmu ? 0 : 7;
}
