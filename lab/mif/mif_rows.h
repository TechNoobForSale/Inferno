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
	unsigned int train;	/* DREX_Train_Timing */
	unsigned int mr2;	/* command that writes the RAM chips' MR2 */
	unsigned int con1_set1;	/* PHY_DVFS_CON1, read latency field, set 1 */
	unsigned int con1_set0;	/* PHY_DVFS_CON1, read latency field, set 0 */
};

/* ceil(ps / (4 clocks)) at mhz, but at least min */
static inline unsigned int mif_units(unsigned long long ps, unsigned int mhz,
				     unsigned int min)
{
	unsigned int n = (unsigned int)((ps * mhz + 3999999ULL) / 4000000ULL);

	return n < min ? min : n;
}

/*
 * The read latency (with DBI) is in five places. All of Samsung's rows agree on
 * them: DREX_TimingData bits 5:0, DREX_Train_Timing bits 8:4 = rl / 4 + 12,
 * PHY_DVFS_CON1, and the MR2 code, 5 for 32 and 6 for 36 clocks. The write
 * latency stays 14.
 *
 * Returns 0, or -1 when a value does not fit its register field.
 */
static inline int mif_make_row(unsigned int mhz, unsigned int rl, struct mif_row *r)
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
	    mhz > 0xfff || (rl != 32 && rl != 36))
		return -1;

	r->rfcpb = rfcpb << 8 | rfcpb;
	r->row = rfc << 24 | rrd << 20 | rp << 16 | rcd << 12 | rc << 6 | ras;
	/* low bits: WL 14 and turnarounds as at 1552, read latency */
	r->data = wtr << 28 | wr << 24 | rtp << 20 | 0x2BBC0 | rl;
	r->power = faw << 26 | xsr << 16 | xp << 8 | xp << 4 | mrd;
	r->fetch = fetch << 8 | 0x03;
	r->con3_set1 = 0x08000000 | mhz << 12;
	r->con3_set0 = 0x04000000 | mhz;
	r->train = 0x319BA00A | (rl / 4 + 12) << 4;
	r->mr2 = 0x00200800 | (rl == 36 ? 0x2E : 0x2D) << 2;
	r->con1_set1 = rl << 24 | 0xB000;
	r->con1_set0 = rl << 16 | 0xB0;
	return 0;
}

#endif
