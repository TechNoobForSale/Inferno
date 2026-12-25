/*
 * Read-only dump of the Exynos 7420 LPDDR4 PHY, GPU772 lab kernel only.
 *
 * SPDX-License-Identifier: GPL-2.0
 *
 * Shows what the bootloader's training left behind: delays, offsets and the
 * width of each byte lane's window. Writes no register. Uses the mappings of
 * the kernel's own MIF driver. Read /proc/inferno_phy.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kallsyms.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/mutex.h>
#include <linux/io.h>

#define VA_DATA_PTR	0xffffffc001a36648UL	/* data_mif */
#define VA_SET_FREQ	0xffffffc000843034UL
#define D_LOCK		0x28
#define D_TOPC		0x70
#define D_PHY		0xc0
#define D_VTMON		0xe0
#define D_CUR_FREQ	0x120
#define D_SET_FREQ	0x148

static char *data;

/* gaps in the register map */
static bool reserved(int off)
{
	switch (off) {
	case 0x54: case 0x64: case 0x68: case 0x88: case 0x8c: case 0x90:
	case 0xdc: case 0x10c: case 0x11c: case 0x12c: case 0x13c: case 0x14c:
	case 0x15c: case 0x16c: case 0x17c: case 0x18c:
		return true;
	}
	return false;
}

static void block(struct seq_file *m, const char *name, int ch,
		  void __iomem *base, int end)
{
	int off;

	for (off = 0; off < end; off += 4) {
		if (!(off & 0x1f))
			seq_printf(m, "%s%d %03x", name, ch, off);
		if (reserved(off))
			seq_puts(m, " --------");
		else
			seq_printf(m, " %08x", readl(base + off));
		if ((off & 0x1f) == 0x1c)
			seq_puts(m, "\n");
	}
}

static int phy_show(struct seq_file *m, void *unused)
{
	struct mutex *lock = (struct mutex *)(data + D_LOCK);
	int i;

	mutex_lock(lock);	/* no speed switch in between */
	seq_printf(m, "khz=%lu pll=%08x\n", *(unsigned long *)(data + D_CUR_FREQ),
		   readl(*(void __iomem **)(data + D_TOPC) + 0x150));
	for (i = 0; i < 4; i++)
		block(m, "phy", i, ((void __iomem **)(data + D_PHY))[i], 0x260);
	for (i = 0; i < 4; i++)
		seq_printf(m, "vref%d %08x vtmon %08x\n", i,
			   readl(((void __iomem **)(data + D_PHY))[i] + 0x3ec),
			   readl(((void __iomem **)(data + D_VTMON))[i] + 0x14));
	mutex_unlock(lock);
	return 0;
}

static int phy_open(struct inode *i, struct file *f)
{
	return single_open(f, phy_show, NULL);
}

static const struct file_operations phy_fops = {
	.owner = THIS_MODULE,
	.open = phy_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

static int __init inferno_phy_init(void)
{
	if (kallsyms_lookup_name("exynos7_devfreq_mif_set_freq") != VA_SET_FREQ)
		return -ENODEV;
	data = *(char **)VA_DATA_PTR;
	if (!data || *(unsigned long *)(data + D_SET_FREQ) != VA_SET_FREQ)
		return -ENODEV;
	return proc_create("inferno_phy", 0400, NULL, &phy_fops) ? 0 : -ENOMEM;
}

static void __exit inferno_phy_exit(void)
{
	remove_proc_entry("inferno_phy", NULL);
}

module_init(inferno_phy_init);
module_exit(inferno_phy_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("Inferno project");
MODULE_DESCRIPTION("Exynos 7420 LPDDR4 PHY read-out (GPU772)");
