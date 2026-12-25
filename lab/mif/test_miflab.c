/* Host test for miflab.c: a fake /proc file, plus a planted wrong bit. */
#define PROC_HOOKS
#include <errno.h>
#include <stdio.h>
#include <string.h>
static unsigned mhz = 1552, uv = 806250;
static char trail[4096];
static int proc_write(const char *);
static int proc_read(char *, int);
static int load_module(void) { return 0; }
#include "miflab.c"
static int proc_write(const char *s)
{
	strcat(strcat(trail, s), "|");
	if (!strncmp(s, "set", 3)) {
		unsigned f, v; sscanf(s, "set %u %u", &f, &v);
		if (f == 1632) return -EIO;
		mhz = f; uv = v;
	} else if (strcmp(s, "hold")) { mhz = 1552; uv = 806250; }
	return 0;
}
static void *spoil(void *a) { usleep(9000000); if (mhz == 1616) for (int i = 0; i < 400 && !stop_all; i++) { buf[1][12345 * 8 + i * 4096] ^= 4; usleep(5000); } return NULL; }
static int proc_read(char *b, int n)
{
	if (mhz == 1616) { pthread_t t; pthread_create(&t, NULL, spoil, NULL); }
	return snprintf(b, n, "step=%u running=%d held=1 devfreq_khz=1552000\npll_con=0 pll_khz=%u\nvdd_mif_uv=%u\ncounted_khz=%u 0 0 0 0 0 0 0\n",
			mhz == 1552 ? 0 : mhz, mhz != 1552, mhz * 1000, uv, mhz * 500);
}
