/* SPDX-License-Identifier: GPL-2.0
 *
 * DREX/PHY timing rows for MIF steps above 1552 MHz (Samsung 8 Gb LPDDR4).
 *
 * The DREX fields count in units of four DRAM clocks. With the JEDEC minimums
 * below, rounded up, the formula gives Samsung's own 1552 MHz row back, except
 * tRP, where Samsung uses 8 units (20.6 ns) and we round 21 ns up to 9.
 * Plain integer code, shared by the module and the host test.
 */
#ifndef INFERNO_MIF_ROWS_H
#define INFERNO_MIF_ROWS_H

struct mif_row {
	unsigned int rfcpb;	/* DREX_TimingRfcPb, both timing sets */
	unsigned int row;	/* DREX_TimingRow */
	unsigned int data;	/* DREX_TimingData */
	unsigned int power;	/* DREX_TimingPower */
	unsigned int fetch;	/* DREX_RdFetch */
	unsigned int con3_set1;	/* PHY_DVFS_CON3, frequency field, set 1 */
	unsigned int con3_set0;	/* PHY_DVFS_CON3, frequency field, set 0 */
};

/* ceil(ps / (4 clocks)) at mhz, but at least min */
static inline unsigned int mif_units(unsigned long long ps, unsigned int mhz,
				     unsigned int min)
{
	unsigned int n = (unsigned int)((ps * mhz + 3999999ULL) / 4000000ULL);

	return n < min ? min : n;
}

/* Returns 0, or -1 when a value does not fit its register field. */
static inline int mif_make_row(unsigned int mhz, struct mif_row *r)
{
	unsigned int rfcpb = mif_units(90000, mhz, 0);
	unsigned int rfc = mif_units(180000, mhz, 0);
	unsigned int rrd = mif_units(10000, mhz, 5);
	unsigned int rp = mif_units(21000, mhz, 0);
	unsigned int rcd = mif_units(18000, mhz, 8);
	unsigned int rc = mif_units(63000, mhz, 0);
	unsigned int ras = mif_units(42000, mhz, 0) + 1;
	unsigned int wtr = mif_units(10000, mhz, 0);
	unsigned int wr = mif_units(18000, mhz, 0);
	unsigned int rtp = mif_units(7500, mhz, 0);
	unsigned int faw = mif_units(40000, mhz, 0);
	unsigned int xsr = mif_units(187500, mhz, 0) + 1;
	unsigned int xp = mif_units(7500, mhz, 3);
	unsigned int mrd = mif_units(14000, mhz, 6);
	unsigned int fetch = mif_units(200000, mhz, 0);

	if (rfcpb > 255 || rfc > 255 || rrd > 15 || rp > 15 || rcd > 15 ||
	    rc > 63 || ras > 63 || wtr > 15 || wr > 15 || rtp > 15 ||
	    faw > 63 || xsr > 1023 || xp > 15 || mrd > 15 || fetch > 255 ||
	    mhz > 0xfff)
		return -1;

	r->rfcpb = rfcpb << 8 | rfcpb;
	r->row = rfc << 24 | rrd << 20 | rp << 16 | rcd << 12 | rc << 6 | ras;
	/* low bits: RL 32 with DBI, WL 14 and turnarounds, as at 1552 */
	r->data = wtr << 28 | wr << 24 | rtp << 20 | 0x2BBE0;
	r->power = faw << 26 | xsr << 16 | xp << 8 | xp << 4 | mrd;
	r->fetch = fetch << 8 | 0x03;
	r->con3_set1 = 0x08000000 | mhz << 12;
	r->con3_set0 = 0x04000000 | mhz;
	return 0;
}

#endif
