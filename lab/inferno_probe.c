// SPDX-License-Identifier: GPL-2.0
/*
 * inferno_probe - read-only MIF (DRAM interface) diagnostic for Exynos 7420.
 *
 * For the SM-G928F running Insomniac Kernel Zero GPU772 only. It reads the
 * live MIF PLL configuration and every channel's active DRAM timing set, then
 * prints them. It writes NOTHING to hardware and changes no frequency. Load it,
 * read dmesg, unload it.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/utsname.h>

#define CMU_TOPC_BASE	0x10570000
#define MIF_CON_OFF	0x150	/* PLL145xx CON0 */
#define MUX_SEL_OFF	0x214	/* MUX_SEL_TOPC5  */
#define MUX_STAT_OFF	0x414	/* MUX_STAT_TOPC5 */

static const u32 drex_base[4] = { 0x10800000, 0x10900000, 0x10a00000, 0x10b00000 };
static const u32 phy_base[4]  = { 0x10820000, 0x10920000, 0x10a20000, 0x10b20000 };

/* active timing set 0 (the running set) */
#define DREX_TimingRfcPb	0x20
#define DREX_TimingRow_0	0x34
#define DREX_TimingData_0	0x38
#define DREX_TimingPower_0	0x3C
#define DREX_RdFetch_0		0x4C
#define DREX_EtcControl_0	0x58
#define PHY_DVFS_CON0		0xB8
#define PHY_DVFS_CON1		0xBC
#define PHY_DVFS_CON3		0xC4
#define PHY_ZQ_CON9		0x3EC

static int __init inferno_probe_init(void)
{
	void __iomem *topc;
	u32 con, sel, stat, p, m, s, en, lock;
	unsigned long fout_khz = 0;
	int i;

	pr_info("inferno_probe: kernel=%s\n", init_utsname()->release);

	topc = ioremap(CMU_TOPC_BASE, SZ_64K);
	if (!topc) {
		pr_err("inferno_probe: ioremap CMU_TOPC failed\n");
		return -ENOMEM;
	}
	con  = readl(topc + MIF_CON_OFF);
	sel  = readl(topc + MUX_SEL_OFF);
	stat = readl(topc + MUX_STAT_OFF);
	iounmap(topc);

	p  = (con >> 8)  & 0x3f;
	m  = (con >> 16) & 0x3ff;
	s  = (con >> 0)  & 0x7;
	en   = (con >> 31) & 1;
	lock = (con >> 29) & 1;
	if (p)
		fout_khz = (24000UL * m) / (p << s);	/* kHz */

	pr_info("inferno_probe: MIF_CON=%08x SEL=%08x STAT=%08x\n", con, sel, stat);
	pr_info("inferno_probe: PLL P=%u M=%u S=%u en=%u lock=%u  Fout=%lu.%03lu MHz  -> MIF=%lu.%03lu MHz\n",
		p, m, s, en, lock,
		fout_khz / 1000, fout_khz % 1000,
		(fout_khz / 2) / 1000, (fout_khz / 2) % 1000);
	pr_info("inferno_probe: mux: SEL bit16(pll-out)=%u bit20(mif_pll)=%u  STAT[22:20]=%u STAT[27:24]=%u\n",
		(sel >> 16) & 1, (sel >> 20) & 1,
		(stat >> 20) & 7, (stat >> 24) & 0xf);

	for (i = 0; i < 4; i++) {
		void __iomem *d = ioremap(drex_base[i], SZ_64K);
		void __iomem *ph = ioremap(phy_base[i], SZ_64K);

		if (!d || !ph) {
			pr_err("inferno_probe: ch%d ioremap failed\n", i);
			if (d)  iounmap(d);
			if (ph) iounmap(ph);
			continue;
		}
		pr_info("inferno_probe: ch%d DREX RfcPb=%08x Row0=%08x Data0=%08x Power0=%08x RdFetch0=%08x Etc0=%08x\n",
			i,
			readl(d + DREX_TimingRfcPb),
			readl(d + DREX_TimingRow_0),
			readl(d + DREX_TimingData_0),
			readl(d + DREX_TimingPower_0),
			readl(d + DREX_RdFetch_0),
			readl(d + DREX_EtcControl_0));
		pr_info("inferno_probe: ch%d PHY  CON0=%08x CON1=%08x CON3=%08x ZQ9=%08x\n",
			i,
			readl(ph + PHY_DVFS_CON0),
			readl(ph + PHY_DVFS_CON1),
			readl(ph + PHY_DVFS_CON3),
			readl(ph + PHY_ZQ_CON9));
		iounmap(d);
		iounmap(ph);
	}

	pr_info("inferno_probe: done (read-only, nothing changed). You can rmmod now.\n");
	return 0;
}

static void __exit inferno_probe_exit(void)
{
	pr_info("inferno_probe: unloaded\n");
}

module_init(inferno_probe_init);
module_exit(inferno_probe_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("Inferno project");
MODULE_DESCRIPTION("Read-only Exynos 7420 MIF PLL/timing probe (GPU772)");
