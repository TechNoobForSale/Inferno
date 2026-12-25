/* Host test for miflab.c: a fake /proc file, plus a planted wrong bit. */
#define _GNU_SOURCE
#define PROC_HOOKS
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned mhz = 1552, uv = 806250;
static unsigned capped, osc;
static int proc_write(const char *);
static int proc_read(char *, int);
static int load_module(void) { return 0; }
#include <stdint.h>
static int64_t plant(unsigned, uint64_t *);
#define TEST_ROUND plant
#include "miflab.c"
static int proc_write(const char *s)
{
	if (!strncmp(s, "set", 3)) {
		unsigned f, v; sscanf(s, "set %u %u", &f, &v);
		if (f == 1632) return -EIO;
		mhz = f; uv = v;
	} else if (sscanf(s, "cap %u", &capped) == 1) {
		mhz = capped ? capped / 1000 : 1552;
	} else if (!strcmp(s, "osc")) {		/* FAKE=1: a speed that never reaches the chips */
		osc = getenv("DEAD") ? 4112 :
			16 * 4 * 1100 * 8192ULL / (mhz > 1552 && getenv("FAKE") ? 1552 : mhz) / 4 + rand() % 40;
	} else if (strncmp(s, "gpucap", 6) && strcmp(s, "hold")) { mhz = 1552; uv = 806250; }
	return 0;
}
/* flips one bit in GPU memory (or CPU memory without a GPU) at 1616 MHz */
static int64_t plant(unsigned round, uint64_t *bytes)
{
	if (mhz == 1616 && round == 5) {
		glBindBuffer(GL_SHADER_STORAGE_BUFFER, g_buf[1]);
		unsigned *m = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, GBUF, GL_MAP_READ_BIT | GL_MAP_WRITE_BIT);
		m[1234567] ^= 4;
		glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
	}
	return gpu_test_round(round, bytes);
}
static int proc_read(char *b, int n)
{
	return snprintf(b, n, "step=%u running=%d held=1 devfreq_khz=1552000\npll_con=0 pll_khz=%u\nvdd_mif_uv=%u\ngpu_rule=on osc_mode=1 osc=%u %u %u %u\ndll=%s\ncounted_khz=%u 0 0 0 0 0 0 0\n",
			mhz == 1552 ? 0 : mhz, mhz != 1552, mhz * 1000, uv, osc, osc, osc, osc,
			mhz > 1552 ? "10100070/2e805b07 10100070/2e005b07 10100070/2f005d07 10100070/30005d07 " :
			"10100070/2e805f07 10100070/2e005d07 10100070/2f005f07 10100070/30006007 ", mhz * 500);
}
