#include <stdio.h>
#include "mif_rows.h"
int main(void)
{
	struct mif_row r; int bad = 0;
	/* Samsung's 1552 MHz row, with tRP 9 instead of 8 */
	if (mif_make_row(1552, 32, &r) || r.rfcpb != 0x2323 || r.row != 0x46598652 ||
	    r.data != 0x4732BBE0 || r.power != 0x404A0336 || r.fetch != 0x4E03 ||
	    r.train != 0x319BA14A || r.mr2 != 0x2008B4 || r.con1_set1 != 0x2000B000 || r.con1_set0 != 0x2000B0)
		bad = printf("1552 row mismatch %x %x %x %x %x\n", r.rfcpb, r.row, r.data, r.power, r.fetch);
	if (mif_make_row(1936, 36, &r) || (r.data & 0x3ffff) != 0x2BBE4 || r.train != 0x319BA15A || r.mr2 != 0x2008B8 ||
	    r.con1_set1 != 0x2400B000 || r.con1_set0 != 0x2400B0 || !mif_make_row(1936, 34, &r))
		bad = printf("RL 36 mismatch\n");
	for (unsigned f = 1552; f <= 2200; f += 4) {
		if (mif_make_row(f, 32, &r)) { bad = 1; printf("%u does not fit\n", f); continue; }
		double u = 4000.0 / f;
		struct { const char *n; double ns, min; } c[] = {
			{"RFCpb", (r.rfcpb & 255) * u, 90}, {"RFCab", (r.row >> 24) * u, 180},
			{"RP", (r.row >> 16 & 15) * u, 21}, {"RCD", (r.row >> 12 & 15) * u, 18},
			{"RC", (r.row >> 6 & 63) * u, 63}, {"RAS", (r.row & 63) * u, 42},
			{"RRD", (r.row >> 20 & 15) * u, 10}, {"WTR", (r.data >> 28) * u, 10},
			{"WR", (r.data >> 24 & 15) * u, 18}, {"RTP", (r.data >> 20 & 15) * u, 7.5},
			{"FAW", (r.power >> 26) * u, 40}, {"XSR", (r.power >> 16 & 1023) * u, 187.5},
			{"XP", (r.power >> 8 & 255) * u, 7.5}, {"CKE", (r.power >> 4 & 15) * u, 7.5},
			{"MRD", (r.power & 15) * u, 14} };
		for (unsigned i = 0; i < sizeof c / sizeof *c; i++)
			if (c[i].ns < c[i].min - 1e-9) { bad = 1; printf("%u t%s %.2f < %.1f\n", f, c[i].n, c[i].ns, c[i].min); }
		if (f % 16 == 0)
			printf("%u  %04X %08X %08X %08X %04X %08X %08X\n", f, r.rfcpb, r.row, r.data, r.power, r.fetch, r.con3_set1, r.con3_set0);
	}
	puts(bad ? "FAIL" : "rows ok");
	return !!bad;
}
