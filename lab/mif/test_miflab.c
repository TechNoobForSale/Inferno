/* Host test for miflab.c: a fake /proc file, plus a planted wrong bit. */
#define _GNU_SOURCE
#define PROC_HOOKS
#define MINUTE 10
#include <errno.h>
#include <stdio.h>
#include <string.h>
static unsigned mhz = 1552, uv = 806250;
static unsigned capped, rl = 32, ram = 1100000;
static int moved[4];
static int proc_write(const char *);
static int proc_read(char *, int);
static int proc_read_file(const char *, char *, int);
static int load_module(void) { return 0; }
static int keep_open(void) { return 0; }
/* a kernel with 1872 MHz built in: three files, and a heat limit now and then */
#include <stdlib.h>
#define FK_FAST 1856000
static long fk_max = 1552000, fk_min = 100000, fk_trips;
static long freq_get(const char *n)
{
	if (!strcmp(n, "max_freq")) return fk_max;
	if (!strcmp(n, "min_freq")) return fk_min;
	if (!strcmp(n, "volt_table")) return getenv("NO_STEP") ? 1552000 : FK_FAST;
	return getenv("STOCK_KERNEL") && fk_max > 1552000 ? 1552000 : getenv("BAKED") ? (fk_max < FK_FAST ? fk_max : FK_FAST) : 1552000;
}
static int freq_put(const char *n, long v)
{
	if (!strcmp(n, "max_freq")) { if (v < fk_min) return -EINVAL; fk_trips += v == FK_FAST; fk_max = v; }
	else { if (v > fk_max) return -EINVAL; fk_min = v; }
	return 0;
}
#include <stdint.h>
static int64_t plant(unsigned, uint64_t *);
#define TEST_ROUND plant
static void cell_plant(char *, int);
/* PLANT=pointer or block: one bit lost after 3 s in the full load test */
static void game_plant(int id, void *ring, uint64_t *blk);
#define GAME_PLANT game_plant
#include "miflab.c"
static void game_plant(int id, void *ring, uint64_t *blk)
{
	static double t0;
	const char *what = getenv("PLANT");
	if (id || !what)
		return;
	if (!t0)
		t0 = now();
	if (now() - t0 < 3)
		return;
	for (int i = 0; i < NODES && *what == 'p'; i++)
		*(uint64_t *)&((struct node *)ring)[i].next &= ~(1ULL << 24 | 1ULL << 25 | 1ULL << 26);
	(void)blk;
}
/* one cell that loses its 1 now and then while refreshed slowly */
static void cell_plant(char *page, int normal)
{
	static int k;
	if (page) {
		if (!normal && !(k++ % 7))
			page[0x72a] &= ~0x10;
	} else if (cell_part == 0 && cell_pat != 1 && getenv("WEAK")) {
		((unsigned char *)chunk[1])[0x51872a] &= ~0x10;
		for (int i = 0; i < 9 && getenv("MANY"); i++)
			((unsigned char *)chunk[2])[0x1000 * i + 5] ^= 1;
	}
}
/* eight lanes with known windows; offsets are sign and magnitude */
static char shot_line[400];
/* most lines fail 2 steps after the lane's weakest; ch2 line 15 loses 3 steps before all others upwards */
static unsigned late_lines(int off[3][8], int f)
{
	unsigned m = 0;
	int mid = (f - 1552) * 54 / 2560;
	for (int i = 0; i < 8; i++)
		if (abs(off[0][i] - mid) > 12)
			m |= 0xffu << 8 * (i & 1);
	return m | (off[0][5] - mid > 5 && f == 1920 ? 0x8000 : 0);
}
static int fake_shot(const char *s)
{
	static int lit = 6;	/* the user turns the screen off after a while */
	if (lit && lit--)
		return -EHOSTDOWN;
	static const int win[3][8][2] = {
		{ {16,17},{20,20},{14,18},{19,19},{18,19},{17,11},{21,21},{17,18} },
		{ {16,22},{17,23},{15,22},{16,23},{16,24},{16,24},{15,22},{18,25} },
		{ {9,12},{9,12},{9,12},{9,12},{9,12},{9,12},{9,12},{7,12} } };
	int f, v, p, n, off[3][8] = { 0 }, bad[2] = { 0 }, table[8] = { 0 };
	unsigned ch, reg, mask, val;
	const char *s0 = s;
	if (sscanf(s, "shot %d %d %d%n", &f, &v, &p, &n) != 3) return -EINVAL;
	for (s += n; sscanf(s, " c%u.%x:%x:%x%n", &ch, &reg, &mask, &val, &n) == 4; s += n)
		for (int l = 0; l < 2; l++) {
			int k = reg == 0x30 ? 0 : reg == 0x20 ? 1 : reg == 0xc8 ? 2 : -1;
			if (reg == 0xb8) { table[ch * 2 + l] = val; continue; }
			int c = k == 2 ? (val >> 6 * l & 63) : (val >> 8 * l & 255);
			if (k >= 0 && k < 2 && (c & 0x7f) > 30) abort();
			if (k >= 0) off[k][ch * 2 + l] = k == 2 ? c - 22 : c & 0x80 ? -(c & 0x7f) : c;
		}
	int rl36 = !!strstr(s0, "d11:2008b8"), good = strstr(s0, "d4:4e04") != 0;
	for (; sscanf(s, " %*c%u:%x%n", &reg, &val, &n) == 2; s += n) ;
	if (*s) return -EINVAL;
	if (rl36 && !good && (f < 1604 || getenv("RL36BAD"))) bad[0] += 648;
	if (strstr(s0, "d11:2008bc") && (!strstr(s0, "d6:319ba16a") || !strstr(s0, "p5:2800b0") || f < 1866)) abort();
	if (!strstr(s0, ".50:1000000:1000000") && getenv("NEEDS_RESYNC"))
		memset(off, 0, 2 * sizeof off[0]);
	for (int k = 0; k < 3; k++)
		for (int i = 0; i < 8; i++) {
			int shrink = k < 2 ? (f - 1552) / 34 : 0, o = off[k][i];
			if (!k) o += table[i] - (f - 1552) * 54 / 2560;	/* the drift seen on the phone */
			if (o < shrink - win[k][i][0] || o > win[k][i][1] - shrink) bad[i & 1] += 3;
		}
	/* the RAM's own limit: 1920, 60 MHz more with latency 36, 20 more with 1150 mV */
	int over = f - 1920 - (rl == 36 ? 60 : 0) - (ram == 1150000 ? 20 : 0);
	if (over > 0 && getenv("LIMIT") && rand() % 100 < over) bad[1] += over;
	snprintf(shot_line, sizeof shot_line, "err=0 warm=0 lane0=%d lane1=%d dq=%04x beat=0008 in_ram=%d reading=0 passes=%d us=%d dll=2e805f07 disp=0\nlate=%d,0 early=0,0 other=0,0 of 40000 words\n",
		 bad[0], bad[1], (bad[0] ? 4 : 0) | (bad[1] ? 0x2000 : 0) | late_lines(off, f), bad[0] + bad[1], p * 6, 700 * (p + 4), bad[0]);
	return 0;
}
static int proc_read_file(const char *path, char *b, int n)
{
	if (!strcmp(path, "/proc/inferno_quiet")) {
		static int look;
		int busy = look++ < 4;		/* the lock sound, then silence */
		return snprintf(b, n, "slices=400 dev_beats=%d dev_slices=%d cpu_beats=0 cpu_slices=0 longest_quiet=%d own_beats=16384 cycles=7760000 disk=0\n"
				"aud=%x cam0=0 cam1=0 disp=0 g3d=0 isp0=0 isp1=0 mfc=0 mscl=0 vpp=0 wifi_phy=0 modem_phy=1 \n",
				busy * 96, busy * 3, busy ? 150 : 400, busy ? 0xf : 0);
	}
	return strcmp(path, "/proc/inferno_shot") ? proc_read(b, n) : snprintf(b, n, "%s", shot_line);
}
static int proc_write(const char *s)
{
	if (!strncmp(s, "shot ", 5))
		return fake_shot(s);
	if (!strncmp(s, "hop ", 4)) {
		static int left = 40;
		usleep(5000);
		return getenv("HOPFAIL") && mhz > 1552 && !left-- ? -EIO : 0;
	}
	if (!strncmp(s, "set", 3)) {
		unsigned f, v; sscanf(s, "set %u %u", &f, &v);
		if (f == 1632) return -EIO;
		mhz = f; uv = v;
	} else if (sscanf(s, "rl %u", &rl) == 1) {
		return 0;
	} else if (sscanf(s, "ramv %u", &ram) == 1) {
		if (ram && getenv("NORAM")) return -ENODEV;
		if (!ram) ram = 1100000;
		return 0;
	} else if (!strncmp(s, "vref ", 5)) {
		int c, n; sscanf(s, "vref %d %d", &c, &n); moved[c] = getenv("NOVREF") ? 0 : n;
		printf("[%s]\n", s);
	} else if (!strncmp(s, "lanes ", 6)) {
		printf("[%s]\n", s);
	} else if (sscanf(s, "cap %u", &capped) == 1) {
		mhz = capped ? capped / 1000 : 1552;
	} else if (strncmp(s, "gpucap", 6) && strncmp(s, "heat", 4) && strncmp(s, "quiet", 5) && strcmp(s, "hold")) { mhz = 1552; uv = 806250; }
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
	if (getenv("KNOWN") && round == 5) {
		glBindBuffer(GL_SHADER_STORAGE_BUFFER, g_buf[0]);
		unsigned *m = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, GBUF, GL_MAP_READ_BIT | GL_MAP_WRITE_BIT);
		for (int i = 0x1f3f728 / 4; ; i += 1024)
			if (m[i] >> 20 & 1) {
				m[i] &= ~(1 << 20);
				break;
			}
		glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
	}
	return gpu_test_round(round, bytes);
}
static int proc_read(char *b, int n)
{
	int f = mhz > 1552;
	return snprintf(b, n, "step=%u running=%d held=1 devfreq_khz=1552000\npll_con=0 pll_khz=%u\nvdd_mif_uv=%u\nvdd_mem_uv=1100000 vdd_mem_stock_uv=1100000 rl=32\nmr14=%02x/%02x %02x/%02x %02x/%02x %02x/%02x\nheat_level=2 refresh=001800ba 001800ba \ngpu_rule=on\ndll=%s\ncounted_khz=%u 0 0 0 0 0 0 0\n",
			mhz == 1552 ? 0 : mhz, mhz != 1552, mhz * 1000, uv,
			16 + f * moved[0], 16 + f * moved[0], 16 + f * moved[1], 16 + f * moved[1],
			16 + f * moved[2], 16 + f * moved[2], 16 + f * moved[3], 16 + f * moved[3],
			mhz > 1552 ? "10100070/2e805b07 10100070/2e005b07 10100070/2f005d07 10100070/30005d07 " :
			"10100070/2e805f07 10100070/2e005d07 10100070/2f005f07 10100070/30006007 ", mhz * 500);
}
