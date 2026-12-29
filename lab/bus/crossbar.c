// SPDX-License-Identifier: GPL-2.0
/*
 * crossbar - the clock of the junction between CPU, GPU and RAM on the Exynos 7420 (Insomniac Kernel Zero 2)
 *
 * All traffic to the RAM goes through the block CCORE. The RAM driver has a table with one CCORE clock for every RAM
 * level. Samsung stops at 532 MHz for the two highest levels. This module changes the entry of the highest level only.
 * Every lower level, the start, sleep and restart keep Samsung's clocks. With 400, 468, 532 and 668 MHz only the source of
 * CCORE changes, no PLL gets another speed, so no other part of the chip runs at another speed.
 *
 * Linux switches a PLL off while nobody uses it, BUS1_PLL (668 MHz) most of the time. So the module switches the PLL on
 * and waits until it is steady before CCORE moves to it, and keeps it on as long as that clock is chosen.
 *
 *   cat /proc/crossbar          clocks and voltage as they are in the hardware. Changes nothing
 *   echo 668 > /proc/crossbar   668 MHz while the RAM is at its highest speed (400, 468, 532 and 668 are possible)
 *   echo 600 > /proc/crossbar   the steps of 4 MHz from 536 to 664 MHz, for tests only: they slow BUS1_PLL down, and camera and
 *                               display use it at times. It is changed while it is off, or not at all (EBUSY). It gets its
 *                               668 MHz back with 668, before sleep and with rmmod
 *   echo 668 925 > /proc/crossbar   the same with more voltage for the RAM controller (vdd_mif) at the highest RAM speed only:
 *                               912, 925 or 937 mV (912.5 and 937.5). Without the second number it keeps the kernel's own, 900 mV.
 *                               937.5 is what Samsung gives the weakest chips at 1552 MHz, more is refused
 *   echo 532 > /proc/crossbar   Samsung's clock again, so does rmmod or a restart
 *
 * It also loads on a kernel that has 668 MHz built in (kernel/mif/bake_crossbar.py). There rmmod brings back 668.
 */
#include <linux/module.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/kallsyms.h>
#include <linux/io.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/suspend.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/regulator/consumer.h>

/* addresses in GPU772 and the kernels made from it, checked at load */
#define VA_DATA		0xffffffc001a36648UL	/* pointer to struct devfreq_data_mif */
#define D_VDD		0x10
#define D_LOCK		0x28
#define D_VOLT_MAX	0x11c			/* the driver never asks for more than this */
#define D_CUR_FREQ	0x120
#define D_SET_FREQ	0x148
#define VA_SET_FREQ	0xffffffc000843034UL
#define VA_SET_VOLT	0xffffffc000842fd8UL	/* exynos7_devfreq_mif_set_volt(data, uV, highest uV) */
#define VA_UV_OFFSET	0xffffffc001540530UL	/* the kernel's own undervolt, one word per level */
#define VA_SWITCH	0xffffffc000841c64UL	/* exynos7_devfreq_ccore_set_freq(old level, new level) */
#define VA_ROWS		0xffffffc001543c38UL	/* aclk_ccore_532[], one row per RAM level */
#define VA_OPP		0xffffffc001543800UL	/* devfreq_mif_opp_list[] */

#define STOCK_HZ	532000000UL
#define FAST_UV		875000			/* least voltage for more than Samsung's clock */

#define CMU_TOPC	0x10570000
#define CMU_CCORE	0x105b0000
#define PLL_ON		(BIT(31) | BIT(29))	/* enabled and locked */

struct sources { int *pair; unsigned int n; };
struct row { u64 level, hz, pll; struct sources *from; };
struct opp_row { u64 level, khz, uv; };

/* Samsung's own four source lists. The one for 668 MHz is in the kernel, but no level uses it */
static const struct { unsigned long hz, from; int clk; u32 con, sel; const char *pll; } way[] = {
	{ 400000000, 0xffffffc001543f40UL, 7, 0x110, 0, "bus0_pll" },	/* a quarter of it */
	{ 468000000, 0xffffffc001543ef8UL, 10, 0x130, 3, "mfc_pll" },
	{ 532000000, 0xffffffc001543f10UL, 9, 0x100, 2, "cci_pll" },
	{ 668000000, 0xffffffc001543f28UL, 8, 0x120, 1, "bus1_pll" },
};
#define STOCK 2
#define FAST 3
#define MOUT_CCORE 22
#define BUS1_CON 0x120
#define BUS1_M 167				/* 24 MHz * 167 / 6 = 668 MHz */

static struct row *rows = (struct row *)VA_ROWS;
static struct opp_row *opp = (struct opp_row *)VA_OPP;
static int (*set_volt)(char *data, unsigned long uv, unsigned long most) = (void *)VA_SET_VOLT;
static int (*switch_ccore)(int old, int target) = (void *)VA_SWITCH;
static unsigned long (*enable_lock)(void);	/* the lock of clk_enable() and clk_disable() */
static void (*enable_unlock)(unsigned long flags);
static char *data;
static void __iomem *topc, *ccore;
static struct clk *held;			/* the PLL this module keeps on */
static unsigned int wanted = STOCK_HZ / 1000000, found = STOCK_HZ / 1000000;	/* found: what the kernel has itself */
static u32 own_uv, own_most, wanted_uv;	/* the kernel's voltage at the highest level and its limit, and the one chosen here */
static DEFINE_MUTEX(turn);

static u32 pll_khz(u32 con)
{
	u32 v = readl(topc + con), p = v >> 8 & 0x3f;

	return p ? (u32)((u64)24000 * (v >> 16 & 0x3ff) / p) >> (v & 7) : 0;
}

/* the four PLLs behind the switches of CMU_TOPC, as they arrive at CCORE, BUS0 and BUS1 */
static u32 source_khz(u32 sel)
{
	static const u32 con[] = { 0x110, 0x120, 0x100, 0x130 };
	u32 mux, v = pll_khz(con[sel & 3]);

	if (sel > 11)
		return 0;
	mux = readl(topc + 0x200);
	if (!(mux >> (sel & 3) * 4 & 1))
		v = 24000;				/* the crystal instead of the PLL */
	if (!(sel & 3))
		v >>= mux >> 16 & 3;			/* BUS0_PLL has a divider of its own */
	return v >> (sel >> 2);
}

static u32 clock_khz(int bit)
{
	return source_khz(readl(topc + 0x208) >> bit & 15) / ((readl(topc + 0x600) >> bit & 15) + 1);
}

static int show(struct seq_file *m, void *v)
{
	static const struct { const char *name; u32 con; } pll[] = {
		{ "BUS0", 0x110 }, { "BUS1", 0x120 }, { "CCI", 0x100 }, { "MFC", 0x130 }, { "RAM", 0x150 },
	};
	struct mutex *lock = (struct mutex *)(data + D_LOCK);
	int i;

	mutex_lock(lock);
	seq_printf(m, "RAM %u MHz, wanted %lu, at %d uV\n", pll_khz(0x150) / 2000, *(unsigned long *)(data + D_CUR_FREQ) / 1000,
		   regulator_get_voltage(*(struct regulator **)(data + D_VDD)));
	seq_printf(m, "highest RAM speed gets %llu uV\n", opp[0].uv);
	seq_printf(m, "crossbar %u kHz, its slow part %u kHz, chosen for RAM %llu: %llu MHz\n", clock_khz(0),
		   clock_khz(0) / ((readl(ccore + 0x600) & 7) + 1), opp[0].khz / 1000, rows[0].hz / 1000000);
	seq_printf(m, "INT: BUS0 %u kHz, BUS1 %u kHz\n", clock_khz(8), clock_khz(12));
	for (i = 0; i < ARRAY_SIZE(pll); i++)
		seq_printf(m, "%s_PLL %u kHz%s, ", pll[i].name, pll_khz(pll[i].con),
			   (readl(topc + pll[i].con) & PLL_ON) == PLL_ON ? "" : " OFF");
	seq_printf(m, "\nraw %08x %08x %08x %08x %08x\n", readl(topc + 0x200), readl(topc + 0x204), readl(topc + 0x208),
		   readl(topc + 0x600), readl(ccore + 0x600));
	mutex_unlock(lock);
	return 0;
}

static void release(struct clk *pll)
{
	if (pll) {
		clk_disable_unprepare(pll);
		clk_put(pll);
	}
}

static u32 fast_khz = 668000;		/* what BUS1_PLL has to run at */

static u32 way_khz(int i)
{
	return i == FAST ? fast_khz : way[i].hz / 1000;
}

static bool runs(int i)
{
	return (readl(topc + way[i].con) & PLL_ON) == PLL_ON && source_khz(way[i].sel) == way_khz(i);
}

/* another speed for BUS1_PLL while nobody uses it. Linux goes on thinking that it runs at 668 MHz, so the dividers stay */
static int tune(u32 m)
{
	unsigned long flags;
	int t;
	u32 v;

	for (t = 0; t < 300; t++) {
		flags = enable_lock();
		v = readl(topc + BUS1_CON);
		if ((v >> 16 & 0x3ff) != m && !(v & BIT(31)))
			writel((v & ~(0x3ff << 16)) | m << 16, topc + BUS1_CON);
		v = readl(topc + BUS1_CON);
		enable_unlock(flags);
		if ((v >> 16 & 0x3ff) == m)
			return 0;
		usleep_range(3000, 4000);
	}
	return -EBUSY;
}

static int set(unsigned int mhz)
{
	struct mutex *lock = (struct mutex *)(data + D_LOCK);
	struct regulator *vdd = *(struct regulator **)(data + D_VDD);
	struct clk *pll;
	struct row old;
	int i, t, ret = 0;

	for (i = 0; i < ARRAY_SIZE(way) && way[i].hz != mhz * 1000000UL; i++)
		;
	if (i == ARRAY_SIZE(way))
		return -EINVAL;
	pll = clk_get(NULL, way[i].pll);
	if (IS_ERR_OR_NULL(pll))
		return -ENODEV;
	ret = clk_prepare_enable(pll);
	if (ret) {
		clk_put(pll);
		return ret;
	}
	for (t = 0; t < 200 && !runs(i); t++)
		usleep_range(20, 50);

	mutex_lock(lock);
	old = rows[0];
	if (!runs(i)) {
		ret = -EIO;
	} else if (way[i].hz > STOCK_HZ && (opp[0].uv < FAST_UV || (*(unsigned long *)(data + D_CUR_FREQ) == opp[0].khz &&
								    regulator_get_voltage(vdd) < FAST_UV))) {
		ret = -EPERM;
	} else {
		rows[0].hz = way[i].hz;
		rows[0].from = (struct sources *)way[i].from;
		if (*(unsigned long *)(data + D_CUR_FREQ) == opp[0].khz) {
			switch_ccore(0, 0);
			if (!runs(i) || clock_khz(0) != way_khz(i)) {
				rows[0] = old;
				switch_ccore(0, 0);
				ret = -EIO;
			}
		}
	}
	mutex_unlock(lock);
	if (ret) {
		release(pll);
		return ret;
	}
	release(held);
	held = pll;
	if (mhz == found) {				/* Linux looks after it, as without this module */
		release(held);
		held = NULL;
	}
	return 0;
}

/* the voltage of the highest RAM level. All other levels keep theirs */
static int volts(u32 uv)
{
	struct mutex *lock = (struct mutex *)(data + D_LOCK);
	struct regulator *vdd = *(struct regulator **)(data + D_VDD);
	u32 *most = (u32 *)(data + D_VOLT_MAX);
	int ret = 0;

	mutex_lock(lock);
	if (opp[0].uv != uv) {
		u32 old = opp[0].uv;

		opp[0].uv = uv;
		*most = max(uv, own_most);
		if (*(unsigned long *)(data + D_CUR_FREQ) == opp[0].khz) {
			set_volt(data, uv, uv + 12500);
			if (regulator_get_voltage(vdd) != uv) {
				opp[0].uv = old;
				*most = max(old, own_most);
				set_volt(data, old, old + 12500);
				ret = -EIO;
			}
		}
	}
	mutex_unlock(lock);
	return ret;
}

static int clocks(unsigned int mhz)
{
	bool fast = mhz >= 536 && mhz <= 668 && mhz % 4 == 0;
	u32 m = readl(topc + BUS1_CON) >> 16 & 0x3ff;
	int ret;

	if (!fast)
		return set(mhz);
	if (m != mhz / 4) {
		ret = set(STOCK_HZ / 1000000);		/* off the PLL first */
		if (!ret)
			ret = tune(mhz / 4);
		if (ret)
			return ret;
	}
	fast_khz = mhz * 1000;
	return set(668);
}

/* more voltage comes before the clock, less after it. The caller has the turn */
static int choose(unsigned int mhz, u32 uv)
{
	u32 old = opp[0].uv;
	int ret = uv > old ? volts(uv) : 0;

	if (ret)
		return ret;
	ret = clocks(mhz);
	return volts(ret ? old : uv) ?: ret;
}

/* as the kernel has it without this module */
static int restore(void)
{
	int ret = set(STOCK_HZ / 1000000);

	fast_khz = 4000 * BUS1_M;
	if (!ret)
		ret = volts(own_uv);
	return ret ? ret : tune(BUS1_M);
}

/* sleep always starts from Samsung's clocks */
static int sleep_event(struct notifier_block *nb, unsigned long event, void *v)
{
	int ret = 0;

	mutex_lock(&turn);
	if (event == PM_SUSPEND_PREPARE)
		ret = restore();
	else if (event == PM_POST_SUSPEND)
		choose(wanted, wanted_uv);
	mutex_unlock(&turn);
	return ret ? NOTIFY_BAD : NOTIFY_OK;
}

static struct notifier_block sleeper = { .notifier_call = sleep_event };

static ssize_t store(struct file *f, const char __user *from, size_t n, loff_t *pos)
{
	static const u32 more[] = { 912500, 925000, 937500 };
	unsigned int mhz, mv, i;
	u32 uv = own_uv;
	char b[16];
	int ret;

	if (n >= sizeof(b) || copy_from_user(b, from, n))
		return -EINVAL;
	b[n] = 0;
	ret = sscanf(b, "%u %u", &mhz, &mv);
	if (ret < 1)
		return -EINVAL;
	if (ret == 2 && mv != own_uv / 1000) {
		for (i = 0; i < ARRAY_SIZE(more) && more[i] / 1000 != mv; i++)
			;
		if (i == ARRAY_SIZE(more) || more[i] < own_uv || *(s32 *)VA_UV_OFFSET)
			return -EINVAL;
		uv = more[i];
	}
	mutex_lock(&turn);
	ret = choose(mhz, uv);
	if (!ret) {
		wanted = mhz;
		wanted_uv = uv;
	}
	mutex_unlock(&turn);
	return ret ? ret : n;
}

static int open(struct inode *i, struct file *f)
{
	return single_open(f, show, NULL);
}

static const struct file_operations ops = {
	.owner = THIS_MODULE, .open = open, .read = seq_read, .write = store, .llseek = seq_lseek, .release = single_release,
};

/* returns the number of the check that failed */
static int check(void)
{
	static const u32 mhz[] = { 532, 532, 468, 400, 334, 334, 266, 200, 167, 167, 133, 100, 100 };
	int i;

	if (kallsyms_lookup_name("exynos7_devfreq_mif_set_freq") != VA_SET_FREQ ||
	    kallsyms_lookup_name("exynos7_devfreq_mif_set_volt") != VA_SET_VOLT ||
	    kallsyms_lookup_name("exynos7_devfreq_ccore_set_freq.isra.4") != VA_SWITCH)
		return 1;
	enable_lock = (void *)kallsyms_lookup_name("clk_enable_lock");
	enable_unlock = (void *)kallsyms_lookup_name("clk_enable_unlock");
	if (!enable_lock || !enable_unlock)
		return 1;
	data = *(char **)VA_DATA;
	if (!data || *(unsigned long *)(data + D_SET_FREQ) != VA_SET_FREQ)
		return 2;
	for (i = 1; i < ARRAY_SIZE(mhz); i++)
		if ((u32)rows[i].level != i || rows[i].hz != mhz[i] * 1000000UL)
			return 3;
	for (i = 0; i < ARRAY_SIZE(way); i++) {
		struct sources *s = (struct sources *)way[i].from;

		if (s->n != 1 || s->pair != (int *)(way[i].from + 16) || s->pair[0] != MOUT_CCORE || s->pair[1] != way[i].clk)
			return 4;
	}
	for (i = STOCK; i < ARRAY_SIZE(way); i++)
		if (rows[0].hz == way[i].hz && (unsigned long)rows[0].from == way[i].from)
			break;
	if (i == ARRAY_SIZE(way) || (u32)rows[0].level || (u32)opp[0].level || opp[0].khz < 1552000 || opp[0].khz > 2000000)
		return 5;
	if (opp[0].uv < 800000 || opp[0].uv > 900000)
		return 6;
	wanted = found = way[i].hz / 1000000;
	own_uv = wanted_uv = opp[0].uv;
	own_most = *(u32 *)(data + D_VOLT_MAX);
	return 0;
}

static int __init start(void)
{
	int bad = check();

	if (bad) {
		pr_err("crossbar: another kernel (%d), nothing changed\n", bad);
		return -ENODEV;
	}
	topc = ioremap(CMU_TOPC, 0x1000);
	ccore = ioremap(CMU_CCORE, 0x1000);
	if (topc && ccore && !register_pm_notifier(&sleeper)) {
		if (proc_create("crossbar", 0600, NULL, &ops))
			return 0;
		unregister_pm_notifier(&sleeper);
	}
	if (topc)
		iounmap(topc);
	if (ccore)
		iounmap(ccore);
	return -ENOMEM;
}

static void __exit stop(void)
{
	remove_proc_entry("crossbar", NULL);
	unregister_pm_notifier(&sleeper);
	if (restore() || set(found))
		pr_err("crossbar: restart the phone, %u MHz did not come back\n", found);
	iounmap(topc);
	iounmap(ccore);
}

module_init(start);
module_exit(stop);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Exynos 7420 CCORE clock at the highest RAM level");
