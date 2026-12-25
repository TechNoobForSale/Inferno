/*
 * Inferno MIF step module for Exynos 7420, GPU772 lab kernel only.
 *
 * SPDX-License-Identifier: GPL-2.0
 *
 * Runs the memory above 1552 MHz for testing, until told otherwise. It does not
 * switch the clock itself: it lends the kernel's own switch routine a different
 * top row (PLL, DREX, PHY, voltage), calls it for "level 0 to level 0" with the
 * driver's lock held, and puts Samsung's rows back before the lock is released.
 * So the kernel's tables always hold stock values between steps, and whatever
 * moves the memory afterwards (thermal, suspend, reboot, rmmod) lands on stock.
 *
 * Interface: /proc/inferno_mif
 *   write "hold"          keep devfreq on its top level (stock 1552)
 *         "keep"          "release" by itself once this open file is closed
 *         "set MHZ UV"    apply a step
 *         "stock"         back to stock clock, timings and voltage
 *         "cap KHZ"       hold devfreq on one of Samsung's lower levels, 0 = off
 *         "gpucap 0"      stop the GPU driver limiting the RAM to 1464 MHz from
 *                         700 MHz GPU on; "gpucap 1" puts that rule back
 *         "heat 0"        let the RAM stay fast up to its own heat level 4 instead
 *                         of 3, "heat 1" is Samsung's rule again
 *         "refresh 1"     never refresh the RAM slower than normal, which the kernel
 *                         does while it is cool; "refresh 0" is Samsung's rule again
 *         "lanes W0..W3 R0..R3"  write and read delay offsets per channel for the
 *                         steps after this, hex, two byte lanes each (0x80 = minus)
 *         "shift N"       the same offset for all lanes, through the kernel's table
 *         "rl 32|36"      read latency for the next step or shot, 32 is Samsung's
 *         "ramv UV"       the RAM chips' own supply, at most 1168750, 0 = back
 *         "vref CH N"     the write reference of a channel's RAM chips for the next
 *                         steps, N times 0.4 % of their supply up or down
 *         "quiet MS"      does anything but the CPUs use the RAM? (/proc/inferno_quiet)
 *         "hop N LEVEL"   N times down to a random level up to LEVEL and back
 *         "shot ..."      one short test with everything else stopped, mif_shot.h
 *         "release"       stock, and let devfreq scale again
 *   read                  live registers, voltage and the counted clock
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kallsyms.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/mutex.h>
#include <linux/hrtimer.h>
#include <linux/ktime.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/pm_qos.h>
#include <linux/workqueue.h>
#include <linux/suspend.h>
#include <linux/reboot.h>
#include <linux/regulator/consumer.h>
#include <linux/device.h>
#include <linux/i2c.h>
#include <linux/clk.h>
#include <linux/mfd/samsung/core.h>
#include <linux/mfd/samsung/s2mps15.h>
#include <mach/apm-exynos.h>
#include "mif_rows.h"

#define STOCK_KHZ	1552000
#define STOCK_PLL	3104000000UL
#define MAX_MHZ		2200	/* typing guard, not a chip limit */
#define MIN_UV		775000
#define MAX_UV		950000	/* Samsung's table ends at 900000, the PMIC node at 1000000 */
#define ID_MIF		3

/* GPU772 addresses. No KASLR; checked against kallsyms and contents at load. */
#define VA_DATA_PTR	0xffffffc001a36648UL	/* data_mif */
#define VA_MIF_CLK	0xffffffc001543280UL	/* devfreq_mif_clk[], {name, clk} */
#define VA_OPP		0xffffffc001543800UL	/* devfreq_mif_opp_list[] */
#define VA_DREX		0xffffffc0015413c0UL	/* dfs_drex_mif_table[] */
#define VA_PHY		0xffffffc001541700UL	/* dfs_phy_mif_table[] */
#define VA_PLL		0xffffffc00160bf10UL	/* mif_pll in exynos7420_pll_clks[] */
#define VA_PLL_ROWS	0xffffffc00153fe48UL	/* table_mif[] */
#define VA_PKBDEV	0xffffffc001700c18UL	/* pkbdev, the GPU driver's device */
#define VA_GPU_MAX_QOS	0xffffffc001714d30UL	/* exynos5_g3d_mif_max_qos */
#define KB_PLATFORM	0x1d50
#define PF_MIF_MAX	0x1a0			/* 1464000, 0 = no rule */
#define PF_MIF_MAX_BASE	0x1a4			/* from this GPU clock on */
#define VA_HEAT		0xffffffc001542758UL	/* devfreq_mif_thermal_work */
#define HT_LEVELS	0x78			/* u32[8], from the RAM chips' MR4 */
#define VA_UV_OFFSET	0xffffffc001540530UL	/* Zero kernel's per level undervolt */

/* struct devfreq_data_mif, offsets from the GPU772 code */
#define D_VDD		0x10
#define D_OLD_VOLT	0x18
#define D_VOLT_OFFSET	0x20
#define D_LOCK		0x28
#define D_TOPC		0x70
#define D_DREX		0xa0
#define D_PHY		0xc0
#define D_MID		0x108
#define D_VOLT_MAX	0x11c
#define D_CUR_FREQ	0x120
#define D_DENSITY	0x12c
#define D_SET_FREQ	0x148
#define F64(off)	(*(unsigned long *)(data + (off)))
#define F32(off)	(*(u32 *)(data + (off)))

#define PLL_EN		BIT(31)
#define PLL_LOCK	BIT(29)
#define PLL_PMS_MASK	0x03ff3f07
#define PMS(p, m, s)	((m) << 16 | (p) << 8 | (s))

struct opp_row { u64 idx, khz, uv; };
struct pll_row { u64 rate; u32 p, m, s, k; };
typedef int (*set_freq_t)(void *data, int target, int old);

static const u32 stock_drex[5] = {
	0x2323, 0x46588652, 0x4732BBE0, 0x404A0336, 0x4E03 };

static char *data;
static struct opp_row *opp = (void *)VA_OPP;
static u32 *drex_row = (void *)VA_DREX;
static u32 *phy_row = (void *)VA_PHY;
static struct pll_row *pll_row;
static void __iomem *pll_con;
static void __iomem *ppmu[8];
static set_freq_t set_freq;

static DEFINE_MUTEX(op_lock);
static union { struct pm_qos_request req; char pad[512]; } qos;
static union { struct pm_qos_request req; char pad[512]; } cap_qos;
static bool held, capped, gpu_rule_off, heat_rule_off, refresh_full;
static struct file *keeper;	/* miflab keeps this open while it works */
static unsigned int applied_mhz;	/* 0 = stock */
static unsigned int hops;
static struct hrtimer lock_guard;
static bool no_lock;
static u32 guard_last, guard_pms;

/*
 * The kernel's PLL code waits for the lock bit without a limit. If a step does
 * not lock within two ticks, give the PLL its stock setting so that it ends.
 */
static enum hrtimer_restart lock_guard_fn(struct hrtimer *t)
{
	u32 con = readl_relaxed(pll_con);

	/* only our own setting; Samsung's lower ones always lock */
	if ((con & PLL_EN) && !(con & PLL_LOCK) && (con & PLL_PMS_MASK) == guard_pms) {
		if (guard_last == con) {
			con = (con & ~(PLL_PMS_MASK | PLL_EN)) | PMS(3, 388, 0);
			writel(con, pll_con);
			writel(con | PLL_EN, pll_con);
			no_lock = true;
			con = 0;
		}
		guard_last = con;
	} else {
		guard_last = 0;
	}
	hrtimer_forward_now(t, ktime_set(0, NSEC_PER_MSEC));
	return HRTIMER_RESTART;
}

/*
 * Delay offsets of the PHY's byte lanes. They belong to one speed: without them a
 * fast step returns wrong data, so they must never change while the RAM runs from
 * the MIF PLL. The kernel announces a new PLL rate exactly when it doesn't.
 */
#define PHY_OFFSETR	0x20
#define PHY_OFFSETW	0x30
#define MAX_LANE	30
static u32 lanes[8];		/* write, read */
static bool lanes_on;
static unsigned int read_latency = 32;
static u32 table_shift;		/* the same for all lanes, through the PHY speed table */

static struct {
	unsigned int mhz;	/* 0 = stock rows */
	u32 uv;
	struct mif_row row;
} step;

static void put_lanes(bool on)
{
	void __iomem **phy = (void __iomem **)(data + D_PHY);
	int i;

	if (!on && !lanes_on)
		return;
	for (i = 0; i < 4; i++) {
		writel(on ? lanes[i] : 0, phy[i] + PHY_OFFSETW);
		writel(on ? lanes[4 + i] : 0, phy[i] + PHY_OFFSETR);
	}
	lanes_on = on;
}

/*
 * MR14 of the RAM chips: the level that tells 0 from 1 when they are written to,
 * 0.4 % of their supply per step, trained by the bootloader. The chips keep two
 * sets of it. The level belongs to set 0, which every speed ends up on, so it can
 * change while the switch passes through set 1. The driver never writes it.
 */
#define MR_READ_14	0x09011800
#define MR_WRITE_14	0x00011800
#define MR13_SET0	(0x90 << 2 | 0x00211400)	/* run on set 1, write to set 0 */
#define MAX_VREF	8
static int vref[4];		/* steps per channel, for a step */
static u8 vref_stock[4][2];	/* by chip */
static bool vref_known, vref_on;

static u32 read_vref(int ch, int chip)
{
	void __iomem *d = ((void __iomem **)(data + D_DREX))[ch];

	writel(MR_READ_14 | chip << 20, d + 0x10);
	return readl(d + 0x54) & 0xff;
}

static void put_vref(bool on)
{
	int ch, chip;

	if (!vref_known || (!on && !vref_on))
		return;
	for (ch = 0; ch < 4; ch++) {
		void __iomem *d = ((void __iomem **)(data + D_DREX))[ch];

		if (!vref[ch])
			continue;
		writel(MR13_SET0, d + 0x10);
		for (chip = 0; chip < 2; chip++)
			writel(MR_WRITE_14 | chip << 20 |
			       (vref_stock[ch][chip] + (on ? vref[ch] : 0)) << 2, d + 0x10);
	}
	vref_on = on;
}

/* At stock only, so that what we read is what the bootloader left. */
static int do_vref(int ch, int steps)
{
	struct mutex *lock = (struct mutex *)(data + D_LOCK);
	int i, chip, ret = 0;

	if (ch < 0 || ch > 3 || steps < -MAX_VREF || steps > MAX_VREF)
		return -EINVAL;
	mutex_lock(lock);
	if (vref_on) {
		ret = -EBUSY;
	} else if (!vref_known) {
		for (i = 0; i < 8; i++)
			vref_stock[i / 2][i % 2] = read_vref(i / 2, i % 2);
		vref_known = true;
	}
	for (chip = 0; !ret && chip < 2; chip++) {
		int v = (vref_stock[ch][chip] & 0x3f) + steps;

		/* set twice the same way, or this isn't what we think it is */
		if (read_vref(ch, chip) != vref_stock[ch][chip] || !vref_stock[ch][chip] ||
		    vref_stock[ch][chip] > 0x72 || v < 0 || v > 50)
			ret = -ENODEV;
	}
	if (!ret)
		vref[ch] = steps;
	mutex_unlock(lock);
	return ret;
}

/* The PLL has its new rate, the RAM still runs at 800 MHz or less from the bus PLL. */
static int pll_event(struct notifier_block *nb, unsigned long ev, void *v)
{
	if (ev == POST_RATE_CHANGE) {
		bool fast = step.mhz * 1000 > STOCK_KHZ &&
			    (readl(pll_con) & PLL_PMS_MASK) == PMS(3, step.mhz / 4, 0);

		put_lanes(fast);
		put_vref(fast);
	}
	return NOTIFY_OK;
}

static struct notifier_block pll_nb = { .notifier_call = pll_event };

static struct clk *mif_clk(void)
{
	return *(struct clk **)(VA_MIF_CLK + 8);
}

static int do_lanes(const char *s)
{
	u32 v[8];
	int i;

	if (sscanf(s, "lanes %x %x %x %x %x %x %x %x", &v[0], &v[1], &v[2], &v[3],
		   &v[4], &v[5], &v[6], &v[7]) != 8)
		return -EINVAL;
	for (i = 0; i < 8; i++)
		if (v[i] >> 16 || (v[i] & 0x7f) > MAX_LANE || (v[i] >> 8 & 0x7f) > MAX_LANE)
			return -EINVAL;
	memcpy(lanes, v, sizeof(lanes));
	return 0;
}

/* The Zero kernel subtracts a per level undervolt; undo it so uv is final. */
static u64 opp_uv_for(u32 uv)
{
	s32 off = *(s32 *)VA_UV_OFFSET;

	return off >= -100000 && off <= 150000 ? uv + off : uv;
}

/* What a step changes in the kernel's tables, and what was there before. */
static struct lent {
	struct opp_row opp;
	struct pll_row pll;
	u32 volt_max, drex[16], phy[24];
} was;
static void lend(void)
{
	const struct mif_row *r = &step.row;

	was.opp = opp[0];
	was.pll = *pll_row;
	was.volt_max = F32(D_VOLT_MAX);
	memcpy(was.drex, drex_row, sizeof(was.drex));
	memcpy(was.phy, phy_row, sizeof(was.phy));
	if (step.uv) {
		opp[0].uv = opp_uv_for(step.uv);
		F32(D_VOLT_MAX) = step.uv;
	}
	if (step.mhz) {
		opp[0].khz = step.mhz * 1000;
		pll_row->rate = step.mhz * 2000000UL;
		pll_row->p = 3;
		pll_row->m = step.mhz / 4;
		pll_row->s = 0;
		drex_row[0] = r->rfcpb;
		drex_row[1] = r->row;
		drex_row[2] = r->data;
		drex_row[3] = r->power;
		drex_row[4] = r->fetch;
		drex_row[6] = r->train;
		drex_row[11] = r->mr2;
		phy_row[1] = (was.phy[1] & ~0xff) | table_shift;
		phy_row[4] = r->con1_set1;
		phy_row[5] = r->con1_set0;
		phy_row[12] = r->con3_set1;
		phy_row[13] = r->con3_set0;
	}
}

static void take_back(void)
{
	opp[0] = was.opp;
	*pll_row = was.pll;
	F32(D_VOLT_MAX) = was.volt_max;
	memcpy(drex_row, was.drex, sizeof(was.drex));
	memcpy(phy_row, was.phy, sizeof(was.phy));
}

static void guard_start(void)
{
	no_lock = false;
	guard_last = 0;
	guard_pms = PMS(3, step.mhz ? step.mhz / 4 : 388, 0);
	hrtimer_start(&lock_guard, ktime_set(0, NSEC_PER_MSEC), HRTIMER_MODE_REL);
}

/*
 * Caller holds the driver lock and has checked that level 0 is running. With
 * r = NULL the clock is stock, and so is the voltage unless uv is given.
 */
static void switch_level0(unsigned int mhz, const struct mif_row *r, u32 uv)
{
	step.mhz = r ? mhz : 0;
	step.uv = uv;
	if (r)
		step.row = *r;
	exynos7420_cl_dvfs_stop(ID_MIF, 0);
	lend();
	F64(D_OLD_VOLT) = 0;	/* always write the rail */
	guard_start();
	set_freq(data, 0, 0);
	hrtimer_cancel(&lock_guard);
	take_back();

	/* The voltage loop only knows the stock rows, so it stays off in a step. */
	if (!uv && !F64(D_VOLT_OFFSET))
		exynos7420_cl_dvfs_start(ID_MIF);
}

/* True while the hardware still runs the step we applied. */
static bool step_running(void)
{
	return applied_mhz &&
	       (readl(pll_con) & PLL_PMS_MASK) == PMS(3, applied_mhz / 4, 0);
}

static int do_stock(void)
{
	struct mutex *lock = (struct mutex *)(data + D_LOCK);

	mutex_lock(lock);
	/* If devfreq has moved since, it already went back to stock rows. */
	if (F64(D_CUR_FREQ) == STOCK_KHZ && step_running())
		switch_level0(0, NULL, 0);
	applied_mhz = 0;
	mutex_unlock(lock);
	return 0;
}

static int do_set(unsigned int mhz, u32 uv)
{
	struct mutex *lock = (struct mutex *)(data + D_LOCK);
	struct mif_row r;
	int ret = 0;

	if (!held)
		return -EPERM;
	if (mhz * 1000 <= STOCK_KHZ || mhz > MAX_MHZ || mhz % 4 ||
	    uv < MIN_UV || uv > MAX_UV || uv % 6250 || mif_make_row(mhz, read_latency, &r))
		return -EINVAL;

	mutex_lock(lock);
	if (F64(D_CUR_FREQ) != STOCK_KHZ) {
		ret = -EAGAIN;		/* thermal or a user limit holds it lower */
	} else {
		if (step_running() && applied_mhz == mhz)	/* else the PLL has no news */
			switch_level0(0, NULL, 0);
		switch_level0(mhz, &r, uv);
		if (no_lock) {
			switch_level0(0, NULL, 0);
			applied_mhz = 0;
			ret = -EIO;
		} else if (!lanes_on) {		/* the PLL's news didn't reach us */
			switch_level0(0, NULL, 0);
			applied_mhz = 0;
			ret = -ENXIO;
		} else {
			applied_mhz = mhz;
		}
	}
	mutex_unlock(lock);
	return ret;
}

/*
 * What the finished kernel does all day: from the top level to one of Samsung's
 * lower ones and back, n times, with the kernel's own switch routine. The step
 * stays applied; without one this tests stock.
 */
static int do_hop(unsigned int n, unsigned int lowest)
{
	struct mutex *lock = (struct mutex *)(data + D_LOCK);
	static u32 dice = 1;
	int ret = 0;
	bool ours;

	if (!held || !n || n > 200 || lowest < 1 || lowest > 9)
		return -EINVAL;
	mutex_lock(lock);
	if (F64(D_CUR_FREQ) != STOCK_KHZ || (applied_mhz && !step_running())) {
		mutex_unlock(lock);
		return -EAGAIN;
	}
	ours = applied_mhz;
	exynos7420_cl_dvfs_stop(ID_MIF, 0);
	if (!ours)
		step.mhz = step.uv = 0;
	lend();
	guard_start();
	for (; n && !no_lock; n--) {
		int level;

		dice = dice * 1103515245 + 12345;
		level = 1 + (dice >> 16) % lowest;
		set_freq(data, level, 0);
		hops++;
		udelay(dice >> 8 & 127);
		set_freq(data, 0, level);
	}
	hrtimer_cancel(&lock_guard);
	take_back();
	if (no_lock) {
		switch_level0(0, NULL, 0);
		applied_mhz = 0;
		ret = -EIO;
	} else if (!ours && !F64(D_VOLT_OFFSET)) {
		exynos7420_cl_dvfs_start(ID_MIF);
	}
	mutex_unlock(lock);
	return ret;
}

#include "mif_shot.h"

static int do_hold(void)
{
	int i;

	if (!held) {
		memset(&qos, 0, sizeof(qos));
		pm_qos_add_request(&qos.req, PM_QOS_BUS_THROUGHPUT, STOCK_KHZ);
		held = true;
	}
	for (i = 0; i < 50 && F64(D_CUR_FREQ) != STOCK_KHZ; i++)
		msleep(20);
	return F64(D_CUR_FREQ) == STOCK_KHZ ? 0 : -EAGAIN;
}

/* khz = 0 lifts the cap. Samsung's own switching does the work. */
static int do_cap(unsigned int khz)
{
	unsigned long want = khz ? khz : STOCK_KHZ;
	int i;

	if (!held || (khz && (khz < 543000 || khz >= STOCK_KHZ)))
		return -EINVAL;
	do_stock();
	if (!capped) {
		memset(&cap_qos, 0, sizeof(cap_qos));
		pm_qos_add_request(&cap_qos.req, PM_QOS_BUS_THROUGHPUT_MAX,
				   khz ? khz : INT_MAX);
		capped = true;
	} else {
		pm_qos_update_request(&cap_qos.req, khz ? khz : INT_MAX);
	}
	for (i = 0; i < 50 && F64(D_CUR_FREQ) != want; i++)
		msleep(20);
	return F64(D_CUR_FREQ) == want ? 0 : -EAGAIN;
}

/*
 * The RAM chips' own supply (VDD2 and VDDQ). The phone's device tree leaves
 * BUCK7 of the power chip out; on Samsung's Espresso 7420 board it is "vdd_mem".
 * Only touched if it reads like an LPDDR4 supply, which has 1060 to 1170 mV.
 */
#define RAM_UV_LOW	1050000
#define RAM_UV_HIGH	1168750
static struct sec_pmic_dev *pmic;
static u32 ram_uv_stock;	/* 0 = never changed */

static int any_device(struct device *dev, void *unused)
{
	return 1;
}

static int read_ram_uv(u32 *uv, u32 *zero)
{
	u32 b1 = 0, b7 = 0;
	int i, mif;

	if (!pmic) {
		struct device_driver *drv = driver_find("sec_pmic", &i2c_bus_type);
		struct device *dev = drv ? driver_find_device(drv, NULL, NULL, any_device) : NULL;

		if (!dev)
			return -ENODEV;
		pmic = dev_get_drvdata(dev);
		put_device(dev);
	}
	if (!pmic)
		return -ENODEV;
	/* two versions of the chip count from 300 or 400 mV; VDD_MIF tells which */
	for (i = 0; i < 20; i++) {
		mif = regulator_get_voltage((struct regulator *)F64(D_VDD));
		if (sec_reg_read(pmic, S2MPS15_REG_B1CTRL2, &b1) ||
		    sec_reg_read(pmic, S2MPS15_REG_B7CTRL2, &b7))
			return -EIO;
		*zero = mif - (b1 & 0xff) * 6250;
		*uv = *zero + (b7 & 0xff) * 6250;
		if (*zero == 300000 || *zero == 400000)
			return 0;
	}
	return -ERANGE;
}

/* uv = 0 goes back to what was there before */
static int do_ram_uv(u32 uv)
{
	u32 now_uv, zero, check;
	int ret;

	if (!uv && !ram_uv_stock)
		return 0;
	if (uv && !held)
		return -EPERM;
	ret = read_ram_uv(&now_uv, &zero);
	if (ret)
		return ret;
	if (now_uv < RAM_UV_LOW || now_uv > RAM_UV_HIGH)
		return -ENODEV;
	if (!uv)
		uv = ram_uv_stock;
	else if (uv > RAM_UV_HIGH || uv % 6250 || uv < (ram_uv_stock ? ram_uv_stock : now_uv))
		return -EINVAL;
	if (!ram_uv_stock)
		ram_uv_stock = now_uv;
	while (now_uv != uv) {
		now_uv += now_uv < uv ? 6250 : -6250;
		ret = sec_reg_write(pmic, S2MPS15_REG_B7CTRL2, (now_uv - zero) / 6250);
		if (ret)
			return ret;
		usleep_range(500, 1000);
	}
	ret = read_ram_uv(&check, &zero);
	if (!ret && check != uv)
		ret = -EIO;
	if (!ret && uv == ram_uv_stock)
		ram_uv_stock = 0;
	return ret;
}

/* What the finished kernel would do for good: a zero turns the rule off. */
static int do_gpu_rule(bool off)
{
	char *kbdev = *(char **)VA_PKBDEV, *pf;
	u32 *max;

	if (off == gpu_rule_off)
		return 0;
	pf = kbdev ? *(char **)(kbdev + KB_PLATFORM) : NULL;
	if (!pf)
		return -ENODEV;
	max = (u32 *)(pf + PF_MIF_MAX);
	if (*max != (off ? 1464000 : 0) || *(u32 *)(pf + PF_MIF_MAX_BASE) != 700)
		return -ENODEV;
	*max = off ? 0 : 1464000;
	gpu_rule_off = off;
	if (off)	/* lift a limit that is active right now */
		pm_qos_update_request((struct pm_qos_request *)VA_GPU_MAX_QOS, INT_MAX);
	return 0;
}

static u32 heat_level(void)
{
	const u32 *lv = (const u32 *)(VA_HEAT + HT_LEVELS);
	u32 max = 0;
	int i;

	for (i = 0; i < 8; i++)
		max = max(max, lv[i]);
	return max;
}

/*
 * From level 4 the RAM chips ask for twice the refresh. The kernel gives them
 * that and also limits the clock to level 1 (1464 MHz). Run its own check, but
 * let "level 1" read as the top clock while the last level seen was 4 or lower.
 * Refresh stays Samsung's. From level 5 the limit works as before.
 */
static work_func_t heat_check;

/*
 * Up to level 2 the same check refreshes the RAM two or four times less often.
 * "refresh 1" keeps it at the normal rate then. More often than that stays.
 */
#define DREX_REFRESH	0x30
#define REFRESH_NORMAL	0x000c005d
#define REFRESH_HALF	0x001800ba
#define REFRESH_QUARTER	0x00300174

static void full_refresh(void)
{
	struct mutex *lock = (struct mutex *)(data + D_LOCK);
	int ch;

	mutex_lock(lock);
	for (ch = 0; ch < 4; ch++) {
		void __iomem *r = ((void __iomem **)(data + D_DREX))[ch] + DREX_REFRESH;
		u32 v = readl(r);

		if (v == REFRESH_HALF || v == REFRESH_QUARTER)
			writel(REFRESH_NORMAL, r);
	}
	mutex_unlock(lock);
}

static void heat_check_moved(struct work_struct *work)
{
	bool lift = heat_rule_off && !capped && heat_level() <= 4;

	if (lift)
		opp[1].khz = STOCK_KHZ;
	heat_check(work);
	if (lift)
		opp[1].khz = 1464000;
	if (refresh_full)
		full_refresh();
}

static int do_heat_rule(bool off, bool full)
{
	struct delayed_work *w = (struct delayed_work *)VA_HEAT;

	if (off == heat_rule_off && full == refresh_full)
		return 0;
	if (!heat_rule_off && !refresh_full) {
		heat_check = (work_func_t)kallsyms_lookup_name("exynos7_devfreq_thermal_monitor");
		if (!heat_check || w->work.func != heat_check)
			return -ENODEV;
		w->work.func = heat_check_moved;
	} else if (!off && !full) {
		w->work.func = heat_check;
	}
	heat_rule_off = off;
	refresh_full = full;
	flush_delayed_work(w);	/* takes effect now; none of our code still runs */
	return 0;
}

static void do_release(void)
{
	do_stock();
	memset(lanes, 0, sizeof(lanes));
	memset(vref, 0, sizeof(vref));
	table_shift = 0;
	read_latency = 32;
	do_ram_uv(0);
	do_gpu_rule(false);
	do_heat_rule(false, false);
	if (capped) {
		pm_qos_remove_request(&cap_qos.req);
		capped = false;
	}
	if (held) {
		pm_qos_remove_request(&qos.req);
		held = false;
	}
}

/*
 * Counts the memory controller's own clock cycles against the system timer.
 * The driver stops and clears this counter ten times a second, so take the
 * median of eleven 1 ms windows. Independent of what the PLL claims.
 */
static u32 count_khz(void __iomem *base)
{
	u32 v[11], x;
	int i, j;

	for (i = 0; i < ARRAY_SIZE(v); i++) {
		unsigned long flags;
		u32 c0, c1;
		ktime_t t0, t1;
		s64 ns;

		local_irq_save(flags);
		c0 = readl(base + 0x48);
		t0 = ktime_get();
		local_irq_restore(flags);
		udelay(1000);
		local_irq_save(flags);
		c1 = readl(base + 0x48);
		t1 = ktime_get();
		local_irq_restore(flags);
		ns = ktime_to_ns(ktime_sub(t1, t0));
		x = c1 > c0 && ns > 0 ? (u32)((u64)(c1 - c0) * 1000000 / ns) : 0;
		for (j = i; j > 0 && v[j - 1] > x; j--)
			v[j] = v[j - 1];
		v[j] = x;
	}
	return v[ARRAY_SIZE(v) / 2];
}

static int mif_show(struct seq_file *m, void *unused)
{
	u32 con, sel, stat, div;
	void __iomem *topc;
	int i;

	mutex_lock(&op_lock);
	topc = (void __iomem *)F64(D_TOPC);
	con = readl(pll_con);
	sel = readl(topc + 0x214);
	stat = readl(topc + 0x414);
	div = ((con >> 8) & 0x3f) << (con & 7);
	seq_printf(m, "step=%u running=%d held=%d devfreq_khz=%lu hops=%u\n",
		   applied_mhz, step_running(), held, F64(D_CUR_FREQ), hops);
	seq_printf(m, "pll_con=%08x p=%u m=%u s=%u lock=%u pll_khz=%u sel=%08x stat=%08x\n",
		   con, (con >> 8) & 0x3f, (con >> 16) & 0x3ff, con & 7,
		   !!(con & PLL_LOCK),
		   div ? ((con >> 16) & 0x3ff) * 12000 / div : 0, sel, stat);
	for (i = 0; i < 4; i++) {
		void __iomem *d = ((void __iomem **)(data + D_DREX))[i];
		void __iomem *p = ((void __iomem **)(data + D_PHY))[i];

		seq_printf(m, "ch%d=%02x %08x %08x %08x %08x con0=%08x con3=%08x\n",
			   i, readl(d + 0x20) & 0xff, readl(d + 0x34),
			   readl(d + 0x38), readl(d + 0x3c), readl(d + 0x4c),
			   readl(p + 0xb8), readl(p + 0xc4));
	}
	seq_printf(m, "vdd_mif_uv=%d asked_uv=%lu undervolt_uv=%d\n",
		   regulator_get_voltage((struct regulator *)F64(D_VDD)),
		   F64(D_OLD_VOLT), *(s32 *)VA_UV_OFFSET);
	i = read_ram_uv(&con, &div);
	seq_printf(m, "vdd_mem_uv=%d vdd_mem_stock_uv=%u rl=%u\n", i ? i : (int)con,
		   ram_uv_stock ? ram_uv_stock : i ? 0 : con, read_latency);
	seq_printf(m, "gpu_rule=%s heat_rule=%s heat_level=%u\n",
		   gpu_rule_off ? "off" : "on", heat_rule_off ? "moved" : "stock",
		   heat_level());
	seq_puts(m, "refresh=");
	for (i = 0; i < 4; i++)
		seq_printf(m, "%08x ", readl(((void __iomem **)(data + D_DREX))[i] + DREX_REFRESH));
	seq_puts(m, "\nlanes=");
	for (i = 0; i < 4; i++) {
		void __iomem *p = ((void __iomem **)(data + D_PHY))[i];

		seq_printf(m, "%04x/%04x ", readl(p + PHY_OFFSETW), readl(p + PHY_OFFSETR));
	}
	mutex_lock((struct mutex *)(data + D_LOCK));
	seq_puts(m, "\nmr14=");
	for (i = 0; i < 8; i++)
		seq_printf(m, "%02x%c", read_vref(i / 2, i % 2), i & 1 ? ' ' : '/');
	mutex_unlock((struct mutex *)(data + D_LOCK));
	seq_puts(m, "\ndll=");	/* PHY delay line: control, lock value in 16:8 */
	for (i = 0; i < 4; i++) {
		void __iomem *p = ((void __iomem **)(data + D_PHY))[i];

		seq_printf(m, "%08x/%08x ", readl(p + 0xb0), readl(p + 0xb4));
	}
	seq_puts(m, "\ncounted_khz=");
	for (i = 0; i < 8; i++)
		seq_printf(m, "%u%c", count_khz(ppmu[i]), i < 7 ? ' ' : '\n');
	mutex_unlock(&op_lock);
	return 0;
}

static ssize_t mif_write(struct file *f, const char __user *ub, size_t n,
			 loff_t *pos)
{
	char buf[640];
	unsigned int mhz, uv;
	int ret = 0, i;

	if (n >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ub, n))
		return -EFAULT;
	buf[n] = 0;

	mutex_lock(&op_lock);
	if (!strncmp(buf, "keep", 4))
		keeper = f;
	else if (!strncmp(buf, "hold", 4))
		ret = do_hold();
	else if (!strncmp(buf, "lanes ", 6))
		ret = do_lanes(buf);
	else if (sscanf(buf, "shift %u", &mhz) == 1) {
		if (mhz > 15)
			ret = -EINVAL;
		else
			table_shift = mhz;
	} else if (sscanf(buf, "rl %u", &mhz) == 1) {
		if (mhz != 32 && mhz != 36)
			ret = -EINVAL;
		else
			read_latency = mhz;
	} else if (sscanf(buf, "vref %u %d", &mhz, &i) == 2)
		ret = do_vref(mhz, i);
	else if (sscanf(buf, "ramv %u", &mhz) == 1)
		ret = do_ram_uv(mhz);
	else if (sscanf(buf, "hop %u %u", &mhz, &uv) == 2)
		ret = do_hop(mhz, uv);
	else if (sscanf(buf, "quiet %u", &mhz) == 1)
		ret = do_quiet(mhz);
	else if (!strncmp(buf, "shot ", 5))
		ret = do_shot(buf);
	else if (!strncmp(buf, "stock", 5))
		ret = do_stock();
	else if (sscanf(buf, "heat %u", &mhz) == 1)
		ret = do_heat_rule(!mhz, refresh_full);
	else if (sscanf(buf, "refresh %u", &mhz) == 1)
		ret = do_heat_rule(heat_rule_off, mhz);
	else if (sscanf(buf, "cap %u", &mhz) == 1)
		ret = do_cap(mhz);
	else if (sscanf(buf, "gpucap %u", &mhz) == 1)
		ret = do_gpu_rule(!mhz);
	else if (!strncmp(buf, "release", 7))
		do_release();
	else if (sscanf(buf, "set %u %u", &mhz, &uv) == 2)
		ret = do_set(mhz, uv);
	else
		ret = -EINVAL;
	mutex_unlock(&op_lock);
	return ret ? ret : n;
}

static int mif_open(struct inode *i, struct file *f)
{
	return single_open(f, mif_show, NULL);
}

/* However miflab ends, the kernel closes its files: back to stock. */
static int mif_close(struct inode *i, struct file *f)
{
	mutex_lock(&op_lock);
	if (f == keeper) {
		do_release();
		keeper = NULL;
	}
	mutex_unlock(&op_lock);
	return single_release(i, f);
}

static const struct file_operations mif_fops = {
	.owner = THIS_MODULE,
	.open = mif_open,
	.read = seq_read,
	.write = mif_write,
	.llseek = seq_lseek,
	.release = mif_close,
};

static int pm_event(struct notifier_block *nb, unsigned long ev, void *v)
{
	if (ev == PM_SUSPEND_PREPARE || ev == PM_HIBERNATION_PREPARE) {
		mutex_lock(&op_lock);
		do_release();
		mutex_unlock(&op_lock);
	}
	return NOTIFY_OK;
}

static int reboot_event(struct notifier_block *nb, unsigned long ev, void *v)
{
	mutex_lock(&op_lock);
	do_release();
	mutex_unlock(&op_lock);
	return NOTIFY_OK;
}

static struct notifier_block pm_nb = { .notifier_call = pm_event };
static struct notifier_block reboot_nb = {
	.notifier_call = reboot_event,
	.priority = 100,	/* before the MIF driver's own, which slows down */
};

/* Refuse to run on anything but the kernel this was written for. */
static int check_kernel(void)
{
	static const struct { const char *name; unsigned long va; } sym[] = {
		{ "exynos7_devfreq_mif_set_freq", 0xffffffc000843034UL },
		{ "exynos7_devfreq_mif_preset", 0xffffffc000840b1cUL },
		{ "samsung_pll145xx_set_rate", 0xffffffc0008330bcUL },
	};
	char *pll = (char *)VA_PLL;	/* struct samsung_composite_pll */
	int i;

	for (i = 0; i < ARRAY_SIZE(sym); i++)
		if (kallsyms_lookup_name(sym[i].name) != sym[i].va)
			return 1;

	data = *(char **)VA_DATA_PTR;
	if (!data || F64(D_SET_FREQ) != sym[0].va)
		return 2;
	if (F32(D_MID) != 1 || F32(D_DENSITY) == 3)
		return 3;	/* not Samsung 8 Gb dies: other tables apply */
	if (opp[0].khz != STOCK_KHZ || opp[1].khz != 1464000 ||
	    memcmp(drex_row, stock_drex, sizeof(stock_drex)) ||
	    phy_row[12] != 0x0860E000 || phy_row[13] != 0x0400060E)
		return 4;

	/* the clock devfreq uses must be this PLL, with this rate table */
	if (*(unsigned long *)pll != *(unsigned long *)(VA_MIF_CLK + 8) ||
	    *(unsigned long *)(pll + 0x68) != VA_PLL_ROWS ||
	    *(u32 *)(pll + 0x70) != 19)
		return 5;
	pll_con = *(void __iomem **)(pll + 0x30);
	pll_row = (struct pll_row *)VA_PLL_ROWS;
	if (pll_row->rate != STOCK_PLL || pll_row->p != 3 ||
	    pll_row->m != 388 || pll_row->s ||
	    ((unsigned long)pll_con & 0xfff) != 0x150)
		return 6;

	set_freq = (set_freq_t)sym[0].va;
	return shot_init();
}

static int __init inferno_mif_init(void)
{
	static const u32 ppmu_pa[8] = {
		0x10830000, 0x10860000, 0x10930000, 0x10960000,
		0x10A30000, 0x10A60000, 0x10B30000, 0x10B60000 };
	int i, bad = check_kernel();

	if (bad) {
		pr_err("inferno_mif: kernel check %d failed, not loading\n", bad);
		return -(200 + bad);	/* dmesg is closed on this ROM, miflab prints it */
	}
	hrtimer_init(&lock_guard, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	lock_guard.function = lock_guard_fn;
	for (i = 0; i < 8; i++) {
		ppmu[i] = ioremap(ppmu_pa[i], SZ_1K);
		if (!ppmu[i])
			goto err;
	}
	if (!proc_create("inferno_mif", 0600, NULL, &mif_fops))
		goto err;
	if (!proc_create("inferno_shot", 0400, NULL, &shot_fops)) {
		remove_proc_entry("inferno_mif", NULL);
		goto err;
	}
	if (!proc_create("inferno_quiet", 0400, NULL, &quiet_fops)) {
		remove_proc_entry("inferno_shot", NULL);
		remove_proc_entry("inferno_mif", NULL);
		goto err;
	}
	clk_notifier_register(mif_clk(), &pll_nb);
	register_pm_notifier(&pm_nb);
	register_reboot_notifier(&reboot_nb);
	return 0;
err:
	while (--i >= 0)
		iounmap(ppmu[i]);
	iounmap(pmu);
	return -ENOMEM;
}

static void __exit inferno_mif_exit(void)
{
	int i;

	remove_proc_entry("inferno_quiet", NULL);
	remove_proc_entry("inferno_shot", NULL);
	remove_proc_entry("inferno_mif", NULL);
	unregister_reboot_notifier(&reboot_nb);
	unregister_pm_notifier(&pm_nb);
	mutex_lock(&op_lock);
	do_release();
	mutex_unlock(&op_lock);
	clk_notifier_unregister(mif_clk(), &pll_nb);
	shot_free();
	iounmap(pmu);
	for (i = 0; i < 8; i++)
		iounmap(ppmu[i]);
}

module_init(inferno_mif_init);
module_exit(inferno_mif_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("Inferno project");
MODULE_DESCRIPTION("Exynos 7420 MIF overclock test steps (GPU772)");
