// SPDX-License-Identifier: GPL-2.0
/*
 * inferno_probe v2 - read-only MIF diagnostic for Exynos 7420 (GPU772).
 * Creates /proc/inferno_probe; reading it reads the live MIF PLL and every
 * DRAM channel's active timing set. Writes NOTHING to hardware. No dmesg needed.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/utsname.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>

#define CMU_TOPC_BASE	0x10570000
#define MIF_CON_OFF	0x150
#define MUX_SEL_OFF	0x214
#define MUX_STAT_OFF	0x414

static const u32 drex_base[4] = { 0x10800000, 0x10900000, 0x10a00000, 0x10b00000 };
static const u32 phy_base[4]  = { 0x10820000, 0x10920000, 0x10a20000, 0x10b20000 };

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

static int inferno_show(struct seq_file *m, void *v)
{
	void __iomem *topc;
	u32 con, sel, stat, p, mm, s, en, lock;
	unsigned long fout_khz = 0;
	int i;

	seq_printf(m, "kernel=%s\n", init_utsname()->release);

	topc = ioremap(CMU_TOPC_BASE, SZ_64K);
	if (!topc) { seq_puts(m, "ERROR: ioremap CMU_TOPC failed\n"); return 0; }
	con  = readl(topc + MIF_CON_OFF);
	sel  = readl(topc + MUX_SEL_OFF);
	stat = readl(topc + MUX_STAT_OFF);
	iounmap(topc);

	p = (con >> 8) & 0x3f; mm = (con >> 16) & 0x3ff; s = con & 7;
	en = (con >> 31) & 1; lock = (con >> 29) & 1;
	if (p) fout_khz = (24000UL * mm) / (p << s);

	seq_printf(m, "MIF_CON=%08x SEL=%08x STAT=%08x\n", con, sel, stat);
	seq_printf(m, "PLL P=%u M=%u S=%u en=%u lock=%u Fout=%lu.%03lu MHz -> MIF=%lu.%03lu MHz\n",
		p, mm, s, en, lock, fout_khz/1000, fout_khz%1000,
		(fout_khz/2)/1000, (fout_khz/2)%1000);
	seq_printf(m, "mux SEL bit16=%u bit20(mif_pll)=%u STAT[22:20]=%u STAT[27:24]=%u\n",
		(sel>>16)&1, (sel>>20)&1, (stat>>20)&7, (stat>>24)&0xf);

	for (i = 0; i < 4; i++) {
		void __iomem *d = ioremap(drex_base[i], SZ_64K);
		void __iomem *ph = ioremap(phy_base[i], SZ_64K);
		if (!d || !ph) { seq_printf(m, "ch%d ioremap failed\n", i);
			if (d) iounmap(d); if (ph) iounmap(ph); continue; }
		seq_printf(m, "ch%d DREX RfcPb=%08x Row0=%08x Data0=%08x Power0=%08x RdFetch0=%08x Etc0=%08x\n",
			i, readl(d+DREX_TimingRfcPb), readl(d+DREX_TimingRow_0),
			readl(d+DREX_TimingData_0), readl(d+DREX_TimingPower_0),
			readl(d+DREX_RdFetch_0), readl(d+DREX_EtcControl_0));
		seq_printf(m, "ch%d PHY CON0=%08x CON1=%08x CON3=%08x ZQ9=%08x\n",
			i, readl(ph+PHY_DVFS_CON0), readl(ph+PHY_DVFS_CON1),
			readl(ph+PHY_DVFS_CON3), readl(ph+PHY_ZQ_CON9));
		iounmap(d); iounmap(ph);
	}
	seq_puts(m, "done (read-only)\n");
	return 0;
}

static int inferno_open(struct inode *inode, struct file *file)
{
	return single_open(file, inferno_show, NULL);
}

static const struct file_operations inferno_fops = {
	.owner = THIS_MODULE,
	.open = inferno_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

static int __init inferno_init(void)
{
	if (!proc_create("inferno_probe", 0400, NULL, &inferno_fops))
		return -ENOMEM;
	return 0;
}

static void __exit inferno_exit(void)
{
	remove_proc_entry("inferno_probe", NULL);
}

module_init(inferno_init);
module_exit(inferno_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("Inferno project");
MODULE_DESCRIPTION("Read-only Exynos 7420 MIF probe via /proc (GPU772)");
