/*
 * miflab - RAM speed lab for the Exynos 7420, front end of inferno_mif.ko
 *
 * SPDX-License-Identifier: GPL-2.0
 *
 *   miflab base                 measure stock 1552 MHz, change nothing
 *   miflab try MHZ [mV]         stock, then one step, compared
 *   miflab climb FROM TO [mV]   16 MHz at a time, stops at the first problem
 *   miflab proof MHZ [mV]       is the step real? RAM chips' own count, bandwidth
 *   miflab sweep MHZ [MHZ ...]  how far each byte lane's signal timing can move
 *   miflab tune FROM TO [STEP]  centre every lane at each speed; try, climb and
 *                               proof use the result from then on
 *   miflab table                does the kernel's own speed table offer that shift?
 *   miflab untune               forget it
 *   miflab quiet [SECONDS]     who else uses the RAM while the CPUs stand still, stock speed
 *   miflab lines [MHZ]          room of each data line around the tuned delays, screen off
 *   miflab latency [MHZ ...]    read latency 32, 36 and 40 above 1600 MHz, screen off
 *   miflab nudge w2b+1 ...     move saved delays: write or read, channel, lane, steps; unnudge
 *   miflab vref                 the RAM chips' write reference; option vref2=-2 moves channel 2
 *   miflab cells [ROUNDS]       weak RAM cells: stock speed, Samsung's and normal refresh
 *   miflab cell ADDRESS         only that one, busy memory around it, both refresh rates in turns
 *   miflab hunt [MINUTES]       is a stock error always at the same address?
 *   miflab shared [MHZ [N]]    one write delay for all lanes (screen off), then option shift=N
 *   miflab hop MHZ [mV] [MIN]   speed switching: from the step to Samsung's lower speeds
 *                               and back all the time, with the error test running
 *   miflab rltest [N]           why read latency 36 fails at 1552 MHz, from variant N on
 *   miflab levers FROM TO       what moves the limit: read latency, the RAM's own
 *                               voltage or the controller's? Android is stopped
 *                               during every test, so wrong data harms nothing
 *   miflab kernel [MIN]         for a kernel with a faster step built in, without the module: 1552
 *                               against that step, then switching through the kernel's own limits
 *   miflab game [MIN] [MHZ]     the same kernel under the load of a 3D game: CPU and GPU at full
 *                               speed, pointers, sudden pauses. Gets hot. 1552 first, then the fast step
 *   miflab sleep [MIN] [MHZ]    the same kernel: fills memory, goes on in the background and
 *                               checks it after every sleep; miflab report shows the result
 *   miflab stock                back to stock now
 *
 * Options for try, climb, proof, sweep, tune:
 *   rl36       read latency 36 clocks instead of Samsung's 32
 *   ram=mV     the RAM chips' own supply, 1100 is normal, at most 1168.75
 *   mv=mV      controller voltage for sweep and tune, 900 without it
 *
 * The GPU makes the RAM traffic and checks the data, because it moves far more
 * per watt than the CPU. One slow CPU core checks along. Without a working GPU
 * driver the big CPU cores do it all.
 *
 * Every run ends at stock. Results are added to /data/local/tmp/miflab.txt and
 * reach the flash before each step starts, so a crash still leaves the log.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DIR_	"/data/local/tmp/"
#define PROC	"/proc/inferno_mif"
#define MB	(1024 * 1024)
#define MAXT	8
#define BW_MB	48
#define LIVE	4096

static int logfd = -1;

static void say(const char *f, ...)
{
	char b[4096];
	va_list a;
	va_start(a, f);
	int n = vsnprintf(b, sizeof b, f, a);
	va_end(a);
	if (n >= (int)sizeof b)
		n = sizeof b - 1;
	(void)!write(1, b, n);
	if (logfd >= 0)
		(void)!write(logfd, b, n);
}

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec * 1e-9;
}

#ifndef PROC_HOOKS
static int proc_write(const char *s)
{
	int f = open(PROC, O_WRONLY), r = 0;
	if (f < 0)
		return -errno;
	if (write(f, s, strlen(s)) < 0)
		r = -errno;
	close(f);
	return r;
}

static int proc_read_file(const char *path, char *b, int size)
{
	int f = open(path, O_RDONLY), n = 0, r;
	if (f < 0)
		return -errno;
	while ((r = read(f, b + n, size - 1 - n)) > 0)
		n += r;
	b[n] = 0;
	close(f);
	return n;
}

static int proc_read(char *b, int size)
{
	return proc_read_file(PROC, b, size);
}

static int load_module(void)
{
	/* always start from the file, so an older build can't stay loaded */
	if (!access(PROC, F_OK) && syscall(SYS_delete_module, "inferno_mif", O_NONBLOCK))
		return -errno;
	int f = open(DIR_ "inferno_mif.ko", O_RDONLY | O_CLOEXEC);
	if (f < 0)
		return -errno;
	int r = syscall(SYS_finit_module, f, "", 0) ? -errno : 0;
	close(f);
	return r;
}

/* stays open: however we end, the module then goes back to stock */
static int keep_open(void)
{
	int f = open(PROC, O_WRONLY | O_CLOEXEC);
	return f < 0 || write(f, "keep", 4) != 4 ? -ENOEXEC : 0;
}

/* the kernel's own limits, a write returns after the switch */
#define DEVFREQ	"/sys/class/devfreq/exynos7-devfreq-mif/"
static long freq_get(const char *name)
{
	char p[96], b[32];
	snprintf(p, sizeof p, DEVFREQ "%s", name);
	return proc_read_file(p, b, sizeof b) > 0 ? strtol(b, NULL, 10) : -1;
}

static int freq_put(const char *name, long khz)
{
	char p[96], n[24];
	snprintf(p, sizeof p, DEVFREQ "%s", name);
	snprintf(n, sizeof n, "%ld", khz);
	int f = open(p, O_WRONLY | O_CLOEXEC), r = 0;
	if (f < 0)
		return -errno;
	if (write(f, n, strlen(n)) < 0)
		r = -errno;
	close(f);
	return r;
}
#endif

/*
 * A kernel with the fast step built in needs no module. The speed is then set
 * with the kernel's own limits, so its own switching code is what gets tested.
 */
#define OLD_KHZ	1552000
static long fast_khz;		/* the kernel's fastest step, first line of its voltage table */
static int baked;
static long hold_khz = OLD_KHZ, own_max, own_min;

static int hold(long khz)
{
	int r = freq_put("min_freq", 100000);
	if (!r)
		r = freq_put("max_freq", khz);
	if (!r)
		r = freq_put("min_freq", khz);
	hold_khz = khz;
	return r;
}

static void let_go(void)
{
	if (own_max <= 0)
		return;
	freq_put("min_freq", 100000);
	freq_put("max_freq", own_max);
	freq_put("min_freq", own_min);
}

static void put(const char *path, const char *s)
{
	int f = open(path, O_WRONLY);
	if (f >= 0) {
		(void)!write(f, s, strlen(s));
		close(f);
	}
}

static long get_num(const char *path)
{
	long v = -1;
	FILE *f = fopen(path, "r");
	if (f) {
		if (fscanf(f, "%ld", &v) != 1)
			v = -1;
		fclose(f);
	}
	return v;
}

/*
 * The RAM sits on top of the processor and reports its own temperature, and
 * the kernel slows it down when it gets hot. So the test must not cook it: the
 * CPU runs at a low clock and the threads rest above HOT.
 */
#define HOT	65
#define COOL	57
#define CPU_CAP	1200000
/*
 * From 700 MHz the GPU driver limits the RAM to 1464 MHz (GPU_PMQOS_MIF_MAX_CLOCK),
 * and it only lifts that when the GPU powers down. Stay below until the module
 * has switched that rule off, and in the long error test, to keep cool.
 */
#define GPU_WARM	600
#ifndef DEVFREQ
#define DEVFREQ	"/sys/class/devfreq/exynos7-devfreq-mif/"
#endif

static struct { char path[80], old[24]; } cap[2];

/* the GPU's own clock range, 0 = no limit */
static char gpu_dir[64];
static int gpu_top, gpu_mid, gpu_old[2];

static void gpu_put(const char *name, int v)
{
	char p[96], n[16];
	snprintf(p, sizeof p, "%s/%s", gpu_dir, name);
	snprintf(n, sizeof n, "%d", v > 0 ? v : 0);
	put(p, n);
}

static int gpu_get(const char *name)
{
	char p[96];
	snprintf(p, sizeof p, "%s/%s", gpu_dir, name);
	return get_num(p);
}

static void gpu_find(void)
{
	static const char *where[] = { "/sys/devices", "/sys/devices/platform" };
	char p[96];
	int v;
	for (int i = 0; i < 2 && !gpu_dir[0]; i++) {
		DIR *d = opendir(where[i]);
		struct dirent *e;
		while (d && (e = readdir(d))) {
			size_t n = strlen(e->d_name);
			if (n > 5 && n < 32 && !strcmp(e->d_name + n - 5, ".mali"))
				snprintf(gpu_dir, sizeof gpu_dir, "%s/%.31s", where[i], e->d_name);
		}
		if (d)
			closedir(d);
	}
	snprintf(p, sizeof p, "%s/dvfs_table", gpu_dir);
	FILE *f = gpu_dir[0] ? fopen(p, "r") : NULL;
	if (!f)
		return;
	while (fscanf(f, "%d", &v) == 1) {
		if (v > gpu_top)
			gpu_top = v;
		if (v <= GPU_WARM && v > gpu_mid)
			gpu_mid = v;
	}
	fclose(f);
	gpu_old[0] = gpu_get("dvfs_min_lock");
	gpu_old[1] = gpu_get("dvfs_max_lock");
}

/* one fixed clock, so two runs can be compared */
static void gpu_fix(int mhz)
{
	if (!mhz)
		return;
	gpu_put("dvfs_min_lock", 0);
	gpu_put("dvfs_max_lock", mhz);
	gpu_put("dvfs_min_lock", mhz);
}

static void gpu_free(void)
{
	if (!gpu_mid)
		return;
	gpu_put("dvfs_min_lock", 0);
	gpu_put("dvfs_max_lock", gpu_old[1]);
	gpu_put("dvfs_min_lock", gpu_old[0]);
}

static void cap_cpu(void)
{
	for (int i = 0; i < 2; i++) {
		long v;
		snprintf(cap[i].path, sizeof cap[i].path,
			 "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", i * 4);
		v = get_num(cap[i].path);
		if (v <= CPU_CAP)
			continue;	/* missing, or already low */
		snprintf(cap[i].old, sizeof cap[i].old, "%ld", v);
		char n[16];
		snprintf(n, sizeof n, "%d", CPU_CAP);
		put(cap[i].path, n);
	}
}

static void leave(void)
{
	for (int i = 0; i < 2; i++)
		if (cap[i].old[0])
			put(cap[i].path, cap[i].old);
	gpu_free();
	if (baked)
		let_go();
	else
		proc_write("release");
	put("/sys/power/wake_unlock", "miflab");
}

static void on_signal(int s)
{
	leave();
	_exit(128 + s);
}

/* ---- threads ---------------------------------------------------------- */
static int cpu_order[MAXT], ncpu, nbig;
static char *buf[MAXT];
static size_t buf_size;
static int gpu_ok;
static int gpu_full;	/* the 1464 MHz rule is off, so full GPU clock is fine */
static volatile int phase;	/* bandwidth: 0 warm up, 1 counts, 2 over */
static volatile int stop_all, finish, rest;

static void find_cpus(void)
{
	long mhz[MAXT];
	int n = 0;
	for (int c = 0; c < MAXT; c++) {
		char p[96];
		snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c);
		long v = get_num(p);
		int i = n++;
		for (; i > 0 && mhz[i - 1] < v; i--) {
			mhz[i] = mhz[i - 1];
			cpu_order[i] = cpu_order[i - 1];
		}
		mhz[i] = v;
		cpu_order[i] = c;
	}
	long on = sysconf(_SC_NPROCESSORS_CONF);
	ncpu = on > 0 && on < n ? on : n;
	for (nbig = 0; nbig < ncpu && mhz[nbig] == mhz[0]; nbig++)
		;
	if (nbig > 4)
		nbig = 4;
}

static void pin(int i)
{
	cpu_set_t s;
	CPU_ZERO(&s);
	CPU_SET(cpu_order[i], &s);
	sched_setaffinity(0, sizeof s, &s);	/* a parked core is not fatal */
}

static int hottest(void)
{
	long max = -1;
	for (int i = 0; i < 32; i++) {
		char p[64];
		snprintf(p, sizeof p, "/sys/class/thermal/thermal_zone%d/temp", i);
		long v = get_num(p);
		if (v >= 1000)
			v /= 1000;
		if (v > max && v < 150)
			max = v;
	}
	return max;
}

/* the RAM chips' own report: 3 is normal, 4 wants twice the refresh, 5 is too hot */
static int ram_level(void)
{
	static const char *n[] = { "0_0", "0_1", "1_0", "1_1", "2_0", "2_1", "3_0", "3_1" };
	int max = -1;
	for (int i = 0; i < 8; i++) {
		char p[96];
		snprintf(p, sizeof p, DEVFREQ "debug/mif_templvl_ch%s", n[i]);
		int v = get_num(p);
		if (v > max)
			max = v;
	}
	return max;
}

static void cool_down(int target, int max_secs)
{
	double t0 = now();
	for (int told = 0; now() - t0 < max_secs && hottest() > target;) {
		usleep(200000);
		if (!told && now() - t0 > 3) {
			told = 1;	/* silence looks like a freeze */
			say(" [cooling down, %d C now, goes on at %d C]\n", hottest(), target);
		}
	}
}

/*
 * The phone this was written on has one bad RAM cell, physical address 0x859e172a bit 4.
 * It loses its 1 now and then at Samsung's own speed too, and seen from the GPU that is
 * bit 20 of the word at 0x728 of some page. It says nothing about a speed, so it is
 * counted apart and the test goes on. On another phone the same place, bit and
 * direction would be a rare coincidence.
 */
static volatile int known;
static uint64_t phys(const void *p);

static int known_error(uint64_t off, uint64_t want, uint64_t got)
{
	if ((off & 0xfff) != 0x728 || (want ^ got) != 1 << 20 || !(want >> 20 & 1))
		return 0;
	known++;
	say("  That is the known bad RAM cell of the first test phone (page+728, bit 20), it does not count.\n");
	return 1;
}

#include "mif_rows.h"
#include "gpu.h"
#ifndef TEST_ROUND
#define TEST_ROUND gpu_test_round
#endif

/* ---- error test ------------------------------------------------------- */
struct errs {
	int id, cpu;
	uint64_t bytes, bad;
	uint64_t off, want, got;
};

static inline uint64_t mix(uint64_t x)
{
	x ^= x >> 29;
	x *= 0xbf58476d1ce4e5b9ULL;
	return x ^ x >> 32;
}

#define BLK 512		/* words, 4 KB */

static void *err_thread(void *p)
{
	struct errs *e = p;
	uint64_t *m = (uint64_t *)buf[e->id], pat[BLK];
	size_t blocks = buf_size / 8 / BLK;
	uint64_t seed = mix(0x9e3779b97f4a7c15ULL * (e->id + 1) + (uint64_t)(now() * 1e6));

	pin(e->cpu);
	for (int pass = 0; !stop_all && !finish; pass++) {
		/* noise, its inverse, all lines toggling, walking bit */
		int kind = pass & 3;
		for (int i = 0; i < BLK; i++) {
			if (kind == 0)
				pat[i] = seed = mix(seed + 0x9e3779b97f4a7c15ULL);
			else if (kind == 1)
				pat[i] = ~pat[i];
			else if (kind == 2)
				pat[i] = i & 1 ? ~0ULL : 0;
			else
				pat[i] = 1ULL << (i & 63);
		}
		/* every block differs, so a wrong address shows up as well */
#define KEY(b)	((kind < 2 ? 0x9e3779b97f4a7c15ULL : 0x0000000100000001ULL) * (b))
		for (size_t b = 0; b < blocks && !stop_all; b++) {
			uint64_t *q = m + b * BLK, k = KEY(b);
			for (int i = 0; i < BLK; i++)
				q[i] = pat[i] ^ k;
			while (rest && !finish && !stop_all && !(b & 255))
				usleep(20000);
		}
		__asm__ volatile("" : : "r"(m) : "memory");
		for (size_t b = 0; b < blocks && !stop_all; b++) {
			uint64_t *q = m + b * BLK, k = KEY(b), d = 0;
			for (int i = 0; i < BLK; i++)
				d |= q[i] ^ pat[i] ^ k;
			while (rest && !finish && !stop_all && !(b & 255))
				usleep(20000);
			if (!d)
				continue;
			for (int i = 0; i < BLK; i++) {
				uint64_t g = *(volatile uint64_t *)(q + i);
				if (g != (pat[i] ^ k) && (((uintptr_t)(q + i)) & 0xfff) == 0x728 && d == 1 << 20 &&
				    known_error(0x728, pat[i] ^ k, g)) {
					d = 0;
					break;
				}
				if (g != (pat[i] ^ k) && !e->bad++) {
					e->off = (b * BLK + i) * 8;
					e->want = pat[i] ^ k;
					e->got = g;
				}
			}
			if (!d)
				continue;
			if (!e->bad)
				e->bad = 1;	/* wrong once, right when read again */
			stop_all = 1;
		}
		e->bytes += buf_size * 2;
	}
	return NULL;
}

/* ---- bandwidth and latency -------------------------------------------- */
typedef uint64_t vec __attribute__((vector_size(16)));

struct bw {
	int id, kind;
	double rate;
	uint64_t sink;
};

static void *bw_thread(void *p)
{
	struct bw *w = p;
	const size_t size = (size_t)BW_MB * MB, part = MB;
	char *b = buf[w->id];
	vec s = { 0 }, v = { w->id, w->id };
	uint64_t done = 0;
	double t0 = 0;

	pin(w->id);
	for (size_t at = 0; phase < 2; at = (at + part) % (size / 2)) {
		if (!t0 && phase == 1)
			t0 = now();
		char *q0 = b + at * 2;
		if (w->kind == 0) {
			for (size_t i = 0; i < 2 * part; i += 64) {
				const vec *q = (void *)(q0 + i);
				s ^= q[0] | q[1] | q[2] | q[3];
			}
		} else if (w->kind == 1) {
			for (size_t i = 0; i < 2 * part; i += 64) {
				vec *q = (void *)(q0 + i);
				q[0] = q[1] = q[2] = q[3] = v;
			}
		} else {
			memcpy(b + at, b + size / 2 + at, part);	/* read and written */
		}
		__asm__ volatile("" : : "r"(b) : "memory");
		if (t0)
			done += 2 * part;
	}
	w->rate = t0 ? done / (now() - t0) : 0;
	w->sink = s[0];
	return NULL;
}

static void *live_thread(void *p)
{
	usleep(150000);
	proc_read(p, LIVE);
	return NULL;
}

/*
 * GPU and big cores together: the GPU alone stops at its own bus, 16 bytes per
 * clock, long before the RAM does. -1 on a GPU fault. live = module readout
 * taken in the middle of the load.
 */
static double burst(int kind, char *live)
{
	pthread_t th[4], lt;
	struct bw w[4];
	double sum = 0;

	cool_down(COOL, 30);
	phase = 0;
	for (int i = 0; i < nbig; i++) {
		w[i] = (struct bw){ .id = i, .kind = kind };
		pthread_create(&th[i], NULL, bw_thread, &w[i]);
	}
	if (live)
		pthread_create(&lt, NULL, live_thread, live);
	if (gpu_ok) {
		sum = gpu_bandwidth(kind, 0.4);
	} else {
		usleep(50000);
		phase = 1;
		usleep(400000);
	}
	phase = 2;
	for (int i = 0; i < nbig; i++) {
		pthread_join(th[i], NULL);
		if (sum >= 0)
			sum += w[i].rate / 1e9;
	}
	if (live)
		pthread_join(lt, NULL);
	return sum;
}

static double bandwidth(int kind, char *live)
{
	double best = 0;
	for (int r = 0; r < 3; r++) {
		double v = burst(kind, r == 1 ? live : NULL);
		if (v < 0)
			return -1;
		if (v > best)
			best = v;
	}
	return best;
}

static void *lat_thread(void *p)
{
	size_t n = (size_t)BW_MB * MB / 64;
	uint64_t (*m)[8] = (void *)buf[0];
	uint64_t x = 88172645463325252ULL, i = 0;
	double best = 1e9;

	pin(0);
	for (size_t k = 0; k < n; k++)
		m[k][0] = k;
	for (size_t k = n - 1; k > 0; k--) {	/* one single cycle */
		x ^= x << 13; x ^= x >> 7; x ^= x << 17;
		size_t j = x % k;
		uint64_t t = m[k][0];
		m[k][0] = m[j][0];
		m[j][0] = t;
	}
	for (int r = 0; r < 3; r++) {
		double t = now();
		for (int k = 0; k < 2000000; k++)
			i = m[i][0];
		t = (now() - t) / 2000000 * 1e9;
		if (t < best)
			best = t;
	}
	*(double *)p = i == ~0ULL ? 0 : best;
	return NULL;
}

/* ---- one measured point ----------------------------------------------- */
struct result {
	double pll, counted, mv, rd, wr, cp, ns, gb;
	uint64_t bad;
	int hot, batt, left, level, left_at, gpu_mhz, fault, khz;
};

static void parse(const char *t, struct result *r)
{
	const char *p;
	unsigned long v = 0, max = 0;
	if ((p = strstr(t, "pll_khz=")))
		r->pll = strtoul(p + 8, NULL, 10) / 1000.0;
	if ((p = strstr(t, "vdd_mif_uv=")))
		r->mv = strtol(p + 11, NULL, 10) / 1000.0;
	if ((p = strstr(t, "counted_khz="))) {
		p += 12;
		for (int i = 0; i < 8; i++) {
			v = strtoul(p, (char **)&p, 10);
			if (v > max)
				max = v;
		}
	}
	/* the counter runs at the memory clock or a whole fraction of it */
	double k = max ? round(r->pll * 1000 / max) : 0;
	r->counted = max / 1000.0 * (k < 1 ? 1 : k);
}

/* asks the module for speed changes in small portions, all through the error test */
#define HOP_LEVEL 6		/* down to 543 MHz, the screen needs that much */
static int hopping;
static volatile int hop_err;
static volatile unsigned hops;

/* one trip through the kernel's own driver, down to one of Samsung's speeds and back */
static int baked_trip(void)
{
	static const long low[] = { 1552000, 1264000, 1026000, 836000, 635000, 543000 };
	static unsigned seed = 1872;
	int r;
	long khz = low[((seed = seed * 1103515245 + 12345) >> 16) % 6];
	r = freq_put("min_freq", 100000);
	if (!r)
		r = freq_put("max_freq", khz);
	if (!r)
		r = freq_put("min_freq", khz);
	long at = r ? 0 : freq_get("cur_freq");
	if (!r)
		r = freq_put("max_freq", hold_khz);
	if (!r)
		r = freq_put("min_freq", hold_khz);
	if (!r && at != khz)
		return -EAGAIN;
	return r ? r : freq_get("cur_freq") == hold_khz ? 0 : -EAGAIN;
}

static void *hop_thread(void *p)
{
	int late = 0;
	while (baked && !stop_all && !finish) {
		int r = rest ? 0 : baked_trip();
		if (r != -EAGAIN)
			late = 0;
		else if (++late > 50)		/* seconds: heat, or somebody else's limit */
			break;
		if (r && r != -EAGAIN) {
			hop_err = r;
			break;
		}
		if (!r && !rest)
			hops++;
		if (r || rest)
			usleep(100000);
	}
	if (baked)
		return p;
	while (!stop_all && !finish) {
		int r = rest ? 0 : proc_write("hop 50 6");
		if (r && r != -EAGAIN) {
			hop_err = r;
			break;
		}
		if (!r && !rest)
			hops += 50;
		usleep(r || rest ? 100000 : 500);
	}
	return p;
}

static int measure(struct result *r, int secs, int step)
{
	pthread_t hopper;
	double told;
	char live[LIVE] = "", end[LIVE] = "";
	pthread_t th[MAXT];
	struct errs e[MAXT];
	int hot, n = gpu_ok ? 1 : nbig;
	uint64_t gbytes = 0;

	memset(r, 0, sizeof *r);
	r->khz = hold_khz;
	r->level = ram_level();
	gpu_fix(gpu_full ? gpu_top : gpu_mid);
	r->rd = bandwidth(0, live);
	r->gpu_mhz = gpu_ok ? gpu_get("clock") : 0;
	r->wr = bandwidth(1, NULL);
	r->cp = bandwidth(2, NULL);
	gpu_fix(gpu_mid);
	pthread_create(&th[0], NULL, lat_thread, &r->ns);
	pthread_join(th[0], NULL);
	parse(live, r);
	r->hot = hottest();

	cool_down(COOL, 60);
	stop_all = finish = rest = 0;
	r->fault = r->rd < 0 || r->wr < 0 || r->cp < 0;
	for (int i = 0; i < n; i++) {
		/* with the GPU working, one little core checks along */
		e[i] = (struct errs){ .id = i, .cpu = gpu_ok ? ncpu - 1 : i };
		pthread_create(&th[i], NULL, err_thread, &e[i]);
	}
	/* secs of real work; resting does not count, but three times is enough */
	double worked = 0, t0 = now(), last = t0, t;
	told = t0;
	hops = hop_err = 0;
	if (hopping)
		pthread_create(&hopper, NULL, hop_thread, NULL);
	unsigned round = 0;
	while (!r->fault && worked < secs && (t = now()) - t0 < 3 * secs && !stop_all) {
		if (!rest)
			worked += t - last;
		last = t;
		if (hop_err)
			r->fault = 1;
		if (hopping && t - told >= 30) {
			told = t;
			say("  %.0f s: %u round trips, nothing wrong, %d C\n", t - t0, hops, hottest());
		}
		hot = hottest();
		if (hot > r->hot)
			r->hot = hot;
		rest = rest ? hot > COOL : hot >= HOT;
		int l = ram_level();
		if (l > r->level)
			r->level = l;
		long f = freq_get("cur_freq");
		if (f > 0 && f != hold_khz && !(baked && hopping)) {
			r->left_at = f / 1000;
			break;
		}
		if (!gpu_ok || rest) {
			usleep(100000);
			continue;
		}
		for (t = now(); now() - t < 0.1 && !stop_all && !r->fault;) {
			int64_t bad = TEST_ROUND(round++, &gbytes);
			if (bad < 0)
				r->fault = 1;
			else if (bad)
				stop_all = 1;
			if (bad > 0)
				r->bad += bad;
		}
	}
	if (stop_all)
		baked ? hold(OLD_KHZ) : proc_write("stock");	/* first thing after a wrong bit */
	finish = 1;
	if (hopping)
		pthread_join(hopper, NULL);
	r->gb = gbytes / 1e9;
	for (int i = 0; i < n; i++) {
		pthread_join(th[i], NULL);
		r->gb += e[i].bytes / 1e9;
		r->bad += e[i].bad;
		if (e[i].bad)
			say("  WRONG DATA core %d offset %llx wanted %016llx got %016llx (%llu words)\n",
			    cpu_order[e[i].cpu], (unsigned long long)e[i].off, (unsigned long long)e[i].want,
			    (unsigned long long)e[i].got, (unsigned long long)e[i].bad);
	}
	if (!baked)
		proc_read(end, sizeof end);
	r->left = r->left_at || baked ? r->left_at || (hopping && !hops) : (step ? !strstr(end, "running=1") && !r->bad : !strstr(end, "devfreq_khz=1552000"));
	r->batt = get_num("/sys/class/power_supply/battery/temp");
	if (logfd >= 0) {
		(void)!write(logfd, live, strlen(live));
		(void)!write(logfd, end, strlen(end));
	}
	return r->bad ? 1 : r->fault ? 3 : r->left ? 2 : 0;
}

static void show(const struct result *r, const struct result *s)
{
	if (baked)
		say("  the kernel says %d MHz, the copy speed shows if that is real\n", r->khz / 1000);
	else
		say("  PLL %.0f MHz, counted %.1f MHz (DDR %.0f), VDD_MIF %.2f mV\n",
		    r->pll, r->counted, r->counted * 2, r->mv);
	if (s)
		say("  read %.2f (%+.1f%%)  write %.2f (%+.1f%%)  copy %.2f GB/s (%+.1f%%)  latency %.1f ns (%+.1f%%)\n",
		    r->rd, (r->rd / s->rd - 1) * 100, r->wr, (r->wr / s->wr - 1) * 100,
		    r->cp, (r->cp / s->cp - 1) * 100, r->ns, (r->ns / s->ns - 1) * 100);
	else
		say("  read %.2f  write %.2f  copy %.2f GB/s  latency %.1f ns\n", r->rd, r->wr, r->cp, r->ns);
	if (r->gpu_mhz > 0)
		say("  (GPU at %d MHz plus the big cores)\n", r->gpu_mhz);
	say("  %llu wrong in %.0f GB, hottest sensor %d C, battery %.1f C, RAM heat level %d (limit 5)\n",
	    (unsigned long long)r->bad, r->gb, r->hot, r->batt / 10.0, r->level);
	if (hopping)
		say("  %u round trips down to 543 MHz or higher%s\n", hops, hop_err ? ", the PLL gave up" : "");
	if (r->left_at)
		say("  the kernel lowered the RAM to %d MHz\n", r->left_at);
}

/* ---- tuned delays ----------------------------------------------------- */
#define TUNE_FILE DIR_ "miflab.tune"

struct tune {
	int mhz, off[2][4][2];		/* write and read, channel, lane */
};
static struct tune tuned[32];
static int ntuned;

static unsigned lane_code(int off)
{
	return off >= 0 ? off : 0x80 | -off;
}

static void load_tune(void)
{
	FILE *f = fopen(TUNE_FILE, "r");
	char line[256];
	ntuned = 0;
	while (f && ntuned < 32 && fgets(line, sizeof line, f)) {
		struct tune *t = &tuned[ntuned];
		int at = 0, n, k = 0;
		if (sscanf(line, "%d%n", &t->mhz, &at) != 1)
			continue;
		for (; k < 16 && sscanf(line + at, "%d%n", &t->off[k / 8][k / 2 % 4][k % 2], &n) == 1; k++)
			at += n;
		if (k == 16 && t->mhz > 1552 && (!ntuned || t->mhz > t[-1].mhz))
			ntuned++;
	}
	if (f)
		fclose(f);
}

/* between two tuned speeds in proportion, outside them the nearest */
static int tune_at(int mhz, struct tune *t)
{
	int i = 0;
	memset(t, 0, sizeof *t);
	if (!ntuned || mhz <= 1552)
		return 0;
	while (i < ntuned && tuned[i].mhz < mhz)
		i++;
	const struct tune *b = &tuned[i < ntuned ? i : ntuned - 1], *a = i ? &tuned[i - 1] : b;
	double p = b->mhz > a->mhz ? (double)(mhz - a->mhz) / (b->mhz - a->mhz) : 0;
	for (int k = 0; k < 16; k++) {
		int x = a->off[k / 8][k / 2 % 4][k % 2], y = b->off[k / 8][k / 2 % 4][k % 2];
		t->off[k / 8][k / 2 % 4][k % 2] = (int)lround(x + (y - x) * p);
	}
	/* further up: the measured drift of the write side */
	if (mhz > tuned[ntuned - 1].mhz)
		for (int c = 0; c < 8; c++) {
			int *o = &t->off[0][c / 2][c % 2];
			*o += (int)lround((mhz - tuned[ntuned - 1].mhz) * 5.4 / 256);
			if (*o > 30)
				*o = 30;
		}
	t->mhz = mhz;
	return 1;
}

/* "w2b+1": moves one lane's saved delay at all speeds, w or r, channel, lane, steps */
static int nudge(int n, char **arg)
{
	int by[16] = { 0 };

	load_tune();
	if (!ntuned || !n) {
		say(n ? "There are no tuned delays yet.\n" : "For example: nudge w2b+1 w0a-2\n");
		return -EINVAL;
	}
	for (int i = 0; i < n; i++) {
		char dir, lane, end;
		int ch, v;
		if (sscanf(arg[i], "%c%1d%c%d%c", &dir, &ch, &lane, &v, &end) != 4 || !strchr("wr", dir) ||
		    ch > 3 || !strchr("ab", lane) || abs(v) > 3) {
			say("Not understood: %s\n", arg[i]);
			return -EINVAL;
		}
		by[(dir == 'r') * 8 + ch * 2 + (lane == 'b')] += v;
	}
	FILE *f = fopen(TUNE_FILE ".new", "w");
	if (!f)
		return -errno;
	for (int i = 0; i < ntuned; i++) {
		fprintf(f, "%d", tuned[i].mhz);
		for (int k = 0; k < 16; k++) {
			int *o = &tuned[i].off[k / 8][k / 2 % 4][k % 2];
			*o += by[k];
			fprintf(f, " %d", *o);
		}
		fprintf(f, "\n");
	}
	fflush(f);
	fsync(fileno(f));
	fclose(f);
	if (access(TUNE_FILE ".old", F_OK))		/* the first original stays */
		(void)!link(TUNE_FILE, TUNE_FILE ".old");
	if (rename(TUNE_FILE ".new", TUNE_FILE))
		return -errno;
	const struct tune *t = &tuned[ntuned - 1];
	say("Saved. Write delays at %d MHz now:", t->mhz);
	for (int c = 0; c < 8; c++)
		say(" %d%c %+d", c / 2, 'a' + c % 2, t->off[0][c / 2][c % 2]);
	say("\n");
	return 0;
}

static int opt_shift, opt_rshift = 3;	/* the same for all lanes, 0 = the tuned delays */

static int use_tune(int mhz)
{
	struct tune t;
	char c[96];
	int n = snprintf(c, sizeof c, "lanes");
	if (!ntuned && !opt_shift)
		return 0;
	if (opt_shift)
		for (int i = 0; i < 16; i++)
			t.off[i / 8][i / 2 % 4][i % 2] = i < 8 ? opt_shift : opt_rshift;
	else
		tune_at(mhz, &t);
	for (int k = 0; k < 2; k++)
		for (int ch = 0; ch < 4; ch++)
			n += snprintf(c + n, sizeof c - n, " %x", lane_code(t.off[k][ch][0]) | lane_code(t.off[k][ch][1]) << 8);
	return proc_write(c);
}

/* ---- commands --------------------------------------------------------- */
static int opt_rl = 32;
static unsigned opt_ram;	/* uV, 0 = as it is */

static int set_levers(int rl, unsigned ram)
{
	char c[32];
	snprintf(c, sizeof c, "rl %d", rl);
	int r = proc_write(c);
	if (r)
		return r;
	snprintf(c, sizeof c, "ramv %u", ram);
	return proc_write(c);
}

static int opt_vref[4];

/* the RAM chips' write reference, "mr14=CS0/CS1 ..." per channel */
static int read_vref(unsigned v[8])
{
	char t[LIVE];
	char *p = proc_read(t, sizeof t) > 0 ? strstr(t, "mr14=") : NULL;
	return p && sscanf(p, "mr14=%x/%x %x/%x %x/%x %x/%x", &v[0], &v[1], &v[2], &v[3],
			   &v[4], &v[5], &v[6], &v[7]) == 8 ? 0 : -EPROTO;
}

static int show_vref(void)
{
	unsigned v[8];
	if (read_vref(v))
		return -EPROTO;
	say("Write reference of the RAM chips, in %% of their supply:");
	for (int i = 0; i < 8; i++)
		say("%s%.1f (%02x)", i & 1 ? " / " : i ? "   " : " ", (v[i] & 0x40 ? 22 : 10) + (v[i] & 0x3f) * 0.4, v[i]);
	say("\n");
	return 0;
}

/* during a step: did the chips take what we asked for? "was" is from before it */
static int vref_taken(const unsigned was[8])
{
	unsigned v[8];
	if (read_vref(v))
		return 0;
	for (int i = 0; i < 8; i++)
		if (v[i] != was[i] + opt_vref[i / 2])
			return 0;
	return 1;
}

static int set_vref(void)
{
	char c[32];
	for (int i = 0; i < 4; i++) {
		if (!opt_vref[i])
			continue;
		snprintf(c, sizeof c, "vref %d %d", i, opt_vref[i]);
		int r = proc_write(c);
		if (r) {
			say("Moving the write reference of channel %d was refused: %s\n", i, strerror(-r));
			return r;
		}
		say("Write reference of channel %d moved by %+.1f %% during the steps.\n", i, opt_vref[i] * 0.4);
	}
	return 0;
}

static int bring_module(void)
{
	int r = load_module();
	if (r == -EAGAIN)
		say("Another miflab is still running on the phone. Restart the phone to end it.\n");
	else if (r)
		say("The module did not load: %s (code %d)\n", strerror(-r), -r);
	else if ((r = keep_open()))
		say("The module on the phone is an older one, push inferno_mif.ko too.\n");
	return r;
}

/* what the memory controller really gets, in uV: the first finished kernel gave it 1000 mV instead of 900 */
static long vdd_mif(void)
{
	for (int i = 0; i < 100; i++) {
		char p[80], b[32] = "";
		snprintf(p, sizeof p, "/sys/class/regulator/regulator.%d/name", i);
		FILE *f = fopen(p, "r");
		if (!f)
			continue;
		int ok = fscanf(f, "%31s", b) == 1 && !strcmp(b, "vdd_mif");
		fclose(f);
		if (ok) {
			snprintf(p, sizeof p, "/sys/class/regulator/regulator.%d/microvolts", i);
			return get_num(p);
		}
	}
	return -1;
}

/* no module here: is this a kernel with the fast step? */
static int find_fast(void)
{
	fast_khz = freq_get("volt_table");
	if (fast_khz > OLD_KHZ)
		return 0;
	say("This kernel has no RAM speed above 1552 MHz.\n");
	return -ENODEV;
}

static int take_kernel(void)
{
	if (find_fast())
		return -ENODEV;
	own_max = freq_get("max_freq");
	own_min = freq_get("min_freq");
	baked = 1;
	int r = hold(fast_khz);
	usleep(100000);
	long f = freq_get("cur_freq");
	if (r || own_max <= 0 || f != fast_khz) {
		say("This kernel does not run the RAM at %ld MHz (%ld MHz, %s).\n", fast_khz / 1000, f / 1000, strerror(-r));
		return r ? r : -ENODEV;
	}
	say("%ld MHz gets %.2f mV\n", f / 1000, vdd_mif() / 1000.0);
	gpu_full = 1;
	return hold(OLD_KHZ);
}

static int take_over(void)
{
	if (baked)
		return take_kernel();
	int r = bring_module();
	if (r)
		return r;
	gpu_fix(gpu_mid);
	for (int i = 0; i < 6; i++) {
		usleep(300000);		/* lets the GPU power down once */
		r = proc_write("hold");
		if (r != -EAGAIN)
			break;
	}
	if (r) {
		say("The phone will not hold 1552 MHz (%s). Let it cool, and check that no app "
		    "limits the RAM (MIF) speed.\n", strerror(-r));
		return r;
	}
	r = proc_write("gpucap 0");
	gpu_full = !r;
	if (r)
		say("The GPU rule stays on (%s), so the GPU runs slower.\n", strerror(-r));
	r = proc_write("heat 0");
	if (r)
		say("The kernel still slows the RAM from heat level 4 (%s).\n", strerror(-r));
	r = proc_write("refresh 1");
	if (r) {
		say("Normal refresh was refused (%s).\n", strerror(-r));
		return r;
	}
	r = set_vref();
	if (r)
		return r;
	if (opt_shift)
		say("Write delay %+d and read delay %+d for all lanes, tuned delays not used.\n", opt_shift, opt_rshift);
	if (opt_rl != 32 || opt_ram) {
		r = set_levers(opt_rl, opt_ram);
		if (r) {
			say("Read latency %d with %.2f mV for the RAM was refused: %s\n", opt_rl, opt_ram / 1000.0, strerror(-r));
			return r;
		}
		say("Read latency %d", opt_rl);
		if (opt_ram)
			say(", RAM supply %.2f mV", opt_ram / 1000.0);
		say("\n");
	}
	return 0;
}

/*
 * Looks for RAM cells that lose their charge, at stock speed. Fills as much
 * memory as Android can spare, leaves it alone for some seconds and looks what
 * changed: first with the kernel's own refresh rate, which is half or a quarter
 * of the normal one while the RAM is cool, then with the normal rate.
 */
#define CHUNK	(32UL << 20)
#define MAXCH	96
#define KEEP_MB	700		/* left for Android */
#define MAXBAD	64

static uint64_t *chunk[MAXCH];
static int nchunk, cell_job, cell_pat, cell_seed, cell_part;
static struct { uint64_t pa; int bit, was, n[2]; } bad[MAXBAD];
static int nbad;
static unsigned long nwrong;
static int hunting;		/* round number, and since when */
static double hunt_from;
#define HITS	DIR_ "miflab.hits"
static pthread_mutex_t bad_lock = PTHREAD_MUTEX_INITIALIZER;

static long free_mb(void)
{
	long sum = 0, kb;
	char line[128];
	FILE *f = fopen("/proc/meminfo", "r");
	while (f && fgets(line, sizeof line, f))
		if (sscanf(line, "MemFree: %ld", &kb) == 1 || sscanf(line, "Cached: %ld", &kb) == 1)
			sum += kb;
	if (f)
		fclose(f);
	return sum / 1024;
}

static uint64_t phys(const void *p)
{
	uint64_t e = 0;
	int f = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
	if (f < 0)
		return 0;
	if (pread(f, &e, 8, (uintptr_t)p / 4096 * 8) != 8 || !(e >> 63))
		e = 0;
	close(f);
	return e ? (e & ((1ULL << 55) - 1)) * 4096 + (uintptr_t)p % 4096 : 0;
}

/* all ones, all zeros, noise, the same noise upside down */
static inline uint64_t cell_word(uint64_t i)
{
	uint64_t x = (i + 1 + ((uint64_t)cell_seed << 40)) * 0x9e3779b97f4a7c15ULL;
	x ^= x >> 29;
	return cell_pat == 0 ? ~0ULL : cell_pat == 1 ? 0 : cell_pat == 2 ? x : ~x;
}

static int sleeping;		/* repair and go on */

static void cell_wrong(uint64_t *p, uint64_t want, uint64_t got)
{
	uint64_t pa = phys(p);
	pthread_mutex_lock(&bad_lock);
	nwrong++;
	if (sleeping)
		*p = want;
	if (hunting) {
		char l[160];
		int f = open(HITS, O_WRONLY | O_CREAT | O_APPEND | O_SYNC, 0644);
		snprintf(l, sizeof l, "%09llx (page+%03llx) wanted %016llx got %016llx\n", (unsigned long long)pa,
			 (unsigned long long)pa & 0xfff, (unsigned long long)want, (unsigned long long)got);
		say("  HIT in round %d, %.1f s after filling: %s", hunting, now() - hunt_from, l);
		if (f >= 0) {
			(void)!write(f, l, strlen(l));
			close(f);
		}
		*p = want;
	}
	for (int b = 0; b < 64; b++) {
		int i;
		if (!((want ^ got) >> b & 1))
			continue;
		for (i = 0; i < nbad; i++)
			if (bad[i].pa == pa + b / 8 && bad[i].bit == b % 8)
				break;
		if (i == MAXBAD)
			continue;
		if (i == nbad) {
			nbad++;
			bad[i].pa = pa + b / 8;
			bad[i].bit = b % 8;
			bad[i].was = want >> b & 1;
		}
		bad[i].n[cell_part]++;
	}
	pthread_mutex_unlock(&bad_lock);
}

static void *cell_thread(void *arg)
{
	int t = (intptr_t)arg;
	pin(t);
	for (int c = t; c < nchunk; c += 4) {
		uint64_t *p = chunk[c], n = CHUNK / 8, at = (uint64_t)c * n;
		if (cell_job == 0) {
			for (uint64_t i = 0; i < n; i++)
				p[i] = cell_word(at + i);
			continue;
		}
		for (uint64_t i = 0; i < n; i += 8) {
			uint64_t d = 0;
			for (int k = 0; k < 8; k++)
				d |= p[i + k] ^ cell_word(at + i + k);
			for (int k = 0; d && k < 8; k++) {
				uint64_t got = p[i + k], want = cell_word(at + i + k);
				if (got != want)
					cell_wrong(p + i + k, want, got);
			}
		}
	}
	return NULL;
}

static void cell_run(int job)
{
	pthread_t t[4];
	cell_job = job;
	for (int i = 0; i < 4; i++)
		pthread_create(&t[i], NULL, cell_thread, (void *)(intptr_t)i);
	for (int i = 0; i < 4; i++)
		pthread_join(t[i], NULL);
}

/* the memory must not doze off, or it refreshes itself at its own rate */
static void cell_wait(double secs)
{
	static char *b;
	double end = now() + secs;
	volatile uint64_t sum = 0;
	if (!b) {
		b = malloc(16 << 20);
		if (!b)
			return;
		memset(b, 1, 16 << 20);
	}
	for (int at = 0; now() < end; at = (at + (256 << 10)) % (16 << 20)) {
		for (int i = 0; i < 256 << 10; i += 64)
			sum += b[at + i];
		usleep(50);
	}
}

static int heat_now(unsigned *refresh)
{
	char t[LIVE], *p;
	int h = -1;
	if (proc_read(t, sizeof t) <= 0)
		return -1;
	if ((p = strstr(t, "heat_level=")))
		h = atoi(p + 11);
	*refresh = (p = strstr(t, "refresh=")) ? strtoul(p + 8, NULL, 16) : 0;
	return h;
}

static const char *refresh_name(unsigned v)
{
	return v == 0x300174 ? "a quarter of normal" : v == 0x1800ba ? "half of normal" : v == 0xc005d ? "normal" :
	       v == 0x6002e ? "twice normal" : v == 0x30017 ? "four times normal" : "unknown";
}

/* takes memory until about "keep" MB are left for Android */
static int grab(long keep)
{
	put("/proc/self/oom_score_adj", "-800");
	sync();
	put("/proc/sys/vm/drop_caches", "3");
	while (nchunk < MAXCH && free_mb() > keep + 32) {
		void *p = mmap(NULL, CHUNK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (p == MAP_FAILED)
			break;
		if (mlock(p, CHUNK)) {		/* never swapped out */
			munmap(p, CHUNK);
			break;
		}
		chunk[nchunk++] = p;
	}
	if (nchunk < 4 || !phys(chunk[0])) {
		say("Not enough free memory, or no addresses from the kernel.\n");
		return -ENOMEM;
	}
	return 0;
}

/* our own mapping of one physical page, and of the pages around it */
#define NEAR	(16UL << 20)
static uint64_t *near_page[2 * NEAR / 4096];
static int nnear;

static char *find_page(uint64_t pa)
{
	static uint64_t e[CHUNK / 4096];
	char *hit = NULL;
	int f = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
	if (f < 0)
		return NULL;
	nnear = 0;
	for (int c = 0; c < nchunk; c++) {
		int keep = 0;
		if (pread(f, e, sizeof e, (uintptr_t)chunk[c] / 4096 * 8) != sizeof e)
			memset(e, 0, sizeof e);
		for (unsigned i = 0; i < CHUNK / 4096; i++) {
			uint64_t at = (e[i] & ((1ULL << 55) - 1)) * 4096;
			char *p = (char *)chunk[c] + i * 4096UL;
			if (!(e[i] >> 63) || at + NEAR <= pa || at >= pa + NEAR)
				continue;
			keep = 1;
			if (at == (pa & ~4095ULL))
				hit = p;
			else if (nnear < (int)(sizeof near_page / sizeof *near_page))
				near_page[nnear++] = (uint64_t *)p;
		}
		if (!keep) {
			munmap(chunk[c], CHUNK);
			chunk[c] = NULL;
		}
	}
	close(f);
	if (!hit)
		for (int c = 0; c < nchunk; c++)
			if (chunk[c])
				munmap(chunk[c], CHUNK);
	nchunk = 0;
	return hit;
}

static volatile int near_stop;

/* turns every bit in the pages around over and over: reads and writes */
static void *near_thread(void *arg)
{
	int t = (intptr_t)arg;
	pin(t);
	while (!near_stop)
		for (int i = t; i < nnear && !near_stop; i += 4)
			for (int k = 0; k < 512; k++)
				near_page[i][k] = ~near_page[i][k];
	return NULL;
}

/* the memory around the cell is busy for some seconds, the cell's page isn't touched */
static void near_busy(double secs)
{
	pthread_t t[4];
	near_stop = 0;
	for (int i = 0; i < 4; i++)
		pthread_create(&t[i], NULL, near_thread, (void *)(intptr_t)i);
	usleep(secs * 1e6);
	near_stop = 1;
	for (int i = 0; i < 4; i++)
		pthread_join(t[i], NULL);
}

/*
 * One known weak cell with busy memory around it, for as long as it takes to
 * count: 30 s with the kernel's refresh and 30 s with the normal one, in turns,
 * so warming up hits both alike.
 */
static int one_cell(uint64_t pa, int turns)
{
	char *page = NULL;
	int n[2] = { 0 }, back = 0, slow = 0;
	unsigned rate;

	for (int i = 0; i < 4 && !page; i++) {
		int r = grab(500);
		if (r)
			return r;
		page = find_page(pa);
	}
	if (!page) {
		say("Android is using that page right now. Run it again.\n");
		return -EAGAIN;
	}
	say("Watching the cell at %09llx, %d MB around it kept busy, half a minute each way, %d times\n",
	    (unsigned long long)pa, nnear / 256, turns);
	for (int t = 0; t < 2 * turns; t++) {
		int m = t & 1, lost = 0, r = proc_write(m ? "refresh 1" : "refresh 0");
		if (r)
			return r;
		usleep(300000);
		int h = heat_now(&rate);
		slow += !m && (rate == 0x1800ba || rate == 0x300174);
		for (int i = 0; i < 15; i++) {
			memset(page, 0xff, 4096);
			near_busy(2);
#ifdef PROC_HOOKS
			cell_plant(page, m);
#endif
			for (int k = 0; k < 4096; k++) {
				unsigned char got = page[k];
				if (got == 0xff)
					continue;
				if (phys(page) != (pa & ~4095ULL)) {
					say("The kernel moved the page away. Run it again.\n");
					return -EAGAIN;
				}
				if (k != (int)(pa & 4095))
					say("  another one in this page: +%03x reads %02x\n", k, got);
				lost++;
				near_busy(0.05);	/* out of the caches, then look again */
				back += ((volatile unsigned char *)page)[k] == 0xff;
			}
		}
		n[m] += lost;
		say("  %-10s heat level %d, refresh %s: %d lost\n", m ? "normal," : "Samsung's,", h, refresh_name(rate), lost);
	}
	say("Samsung's refresh: %d lost in %d s. Normal refresh: %d lost in %d s.\n", n[0], turns * 30, n[1], turns * 30);
	if (back)
		say("%d of them read right the second time, so the cell still had its charge.\n", back);
	if (slow < turns)
		say("Samsung's refresh was really slower in %d of %d turns, the phone was too warm in the others.\n", slow, turns);
	return 0;
}

/*
 * Same place each time, or only the same place within a page? A bad cell stays
 * where it is, a stray write by software moves with the memory. Every round is
 * a new process with new memory and the module loaded again, like a new run:
 * in even rounds the memory is already watched while that happens.
 */
static int hunt_round(int round)
{
	int r = 0;
	hunting = round;
	cell_pat = round >> 1 & 1 ? 2 : 0;
	cell_seed = round;
	cap_cpu();
	if (round & 1)
		r = take_over();
	if (!r)
		r = grab(KEEP_MB);
	if (!r) {
		cell_run(0);
		hunt_from = now();
	}
	if (!r && !(round & 1))
		r = take_over();
	if (!r)
		r = proc_write("refresh 0");
	for (int i = 0; !r && i < 8; i++) {
		cell_wait(1.2);
#ifdef PROC_HOOKS
		if (getenv("WEAK") && i == 1 && round % 3 == 1)
			((unsigned char *)chunk[round % 5])[0x51872a] &= ~0x10;
#endif
		cell_run(1);
	}
	if (r)
		say("  Stopped: %s\n", strerror(-r));
	leave();
	return r ? 100 : nwrong > 99 ? 99 : nwrong;
}

static int hunt(int minutes)
{
	int hits = 0, n = 0, st;
	double end = now() + minutes * 60;

	unlink(HITS);
	say("Hunting for about %d minutes, a new start every 15 s, until 4 errors are caught\n", minutes);
	while (now() < end && hits < 4) {
		n++;
		fflush(NULL);
		pid_t p = fork();
		if (!p)
			_exit(hunt_round(n));
		if (p < 0 || waitpid(p, &st, 0) != p)
			return -errno;
		if (!WIFEXITED(st) || WEXITSTATUS(st) == 100)
			return -EIO;
		hits += WEXITSTATUS(st);
		if (n % 4 == 0)
			say("  %d rounds, %d errors\n", n, hits);
	}
	say("%d errors in %d rounds\n", hits, n);
	FILE *f = fopen(HITS, "r");
	char l[200];
	unsigned long long a, first = 0;
	int same = 0, other = 0;
	while (f && fgets(l, sizeof l, f)) {
		if (sscanf(l, "%llx", &a) != 1)
			continue;
		if (!first)
			first = a;
		else if (a == first)
			same++;
		else
			other++;
	}
	if (f)
		fclose(f);
	if (same + other)
		say(other ? "The address CHANGES: %d of %d are somewhere else.\n" : "The address stays the same (%d of %d elsewhere).\n",
		    other, same + other);
	return 0;
}

static int cells(int passes)
{
	int r = grab(KEEP_MB);
	if (r)
		return r;
	proc_write("refresh 0");
	say("Watching %lu MB of RAM at stock speed\n", nchunk * (CHUNK >> 20));
	for (cell_part = 0; cell_part < 2; cell_part++) {
		unsigned rate;
		int r = cell_part ? proc_write("refresh 1") : 0;
		if (r)
			return r;
		usleep(300000);
		int h = heat_now(&rate);
		say("%s: RAM heat level %d, refresh %s\n", cell_part ? "Normal refresh" : "Samsung's refresh", h, refresh_name(rate));
		for (int i = 0; i < passes; i++) {
			unsigned long was = nwrong;
			cell_pat = i % 4;
			cell_seed++;
			cell_run(0);
			cell_wait(7);
#ifdef PROC_HOOKS
			cell_plant(NULL, 0);
#endif
			cell_run(1);
			if (nwrong != was)
				say("  round %d: %lu wrong\n", i + 1, nwrong - was);
		}
		h = heat_now(&rate);
		say("  done, heat level %d, refresh %s\n", h, refresh_name(rate));
	}
	if (!nbad)
		say("No weak cell in this part of the RAM.\n");
	for (int i = 0; i < nbad; i++)
		say("WEAK CELL at %09llx (page+%03llx) bit %d, %d became %d: %d times with Samsung's refresh, %d with normal\n",
		    (unsigned long long)bad[i].pa, (unsigned long long)bad[i].pa & 0xfff, bad[i].bit, bad[i].was, !bad[i].was, bad[i].n[0], bad[i].n[1]);
	return 0;
}

static int prepare(void)
{
	int r = take_over();
	if (r)
		return r;
	/* this kernel is older than MemAvailable */
	long avail = 0, kb;
	char line[128];
	FILE *f = fopen("/proc/meminfo", "r");
	if (f) {
		while (fgets(line, sizeof line, f))
			if (sscanf(line, "MemFree: %ld", &kb) == 1 || sscanf(line, "Cached: %ld", &kb) == 1)
				avail += kb;
		fclose(f);
	}
	const char *no = gpu_open(avail / 1024 / 2 / 64 < 2 ? 2 : avail / 1024 / 2 / 64);
	gpu_ok = !no;
	if (no)
		say("No GPU test (%s, %x), the CPU does it.\n", no, eglGetError());
	else
		say("Load: %s, %d MB\n", g_name, g_n * 64);
	buf_size = (size_t)avail / 4 / 1024 / nbig * MB;
	if (buf_size > (size_t)64 * MB)
		buf_size = (size_t)64 * MB;
	if (buf_size < (size_t)BW_MB * MB)
		buf_size = (size_t)BW_MB * MB;
	for (int i = 0; i < nbig; i++) {
		buf[i] = mmap(NULL, buf_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (buf[i] == MAP_FAILED) {
			say("Not enough free memory, close some apps.\n");
			return -ENOMEM;
		}
		memset(buf[i], 1, buf_size);
	}
	return 0;
}

static int step(unsigned mhz, unsigned uv, int secs, const struct result *stock)
{
	char cmd[48];
	struct result r;
	unsigned was[8];
	int moved = opt_vref[0] || opt_vref[1] || opt_vref[2] || opt_vref[3];

	cool_down(50, 60);
	say("%u MHz at %.2f mV%s\n", mhz, uv / 1000.0, opt_shift ? ", shared delays" : ntuned ? ", tuned delays" : "");
	sync();
	snprintf(cmd, sizeof cmd, "set %u %u", mhz, uv);
	int e = use_tune(mhz);
	if (!e && moved)
		e = read_vref(was);
	if (!e)
		e = proc_write(cmd);
	if (!e && moved) {
		int ok = vref_taken(was);
		say("  ");
		show_vref();
		if (!ok) {
			proc_write("stock");
			say("  The RAM chips did not take the new write reference. Back at stock.\n");
			return 1;
		}
	}
	if (e == -EIO) {
		say("  The PLL did not lock at this speed. Back at stock.\n");
		return 1;
	}
	if (e) {
		say("  Refused: %s\n", strerror(-e));
		return 1;
	}
	e = measure(&r, secs, 1);
	proc_write("stock");
	show(&r, stock);
	if (e == 1)
		say("  FAILED: the memory returned wrong data. Turn the phone fully off for a minute before using it.\n");
	else if (e == 3 && hop_err)
		say("  FAILED: a speed change went wrong (%s).\n", strerror(-hop_err));
	else if (e == 3)
		say("  FAILED: the GPU did not finish its work.\n");
	else if (e == 2)
		say("  The kernel left this step by itself (heat or a limit), so it doesn't count.\n");
	else
		say("  PASSED\n");
	return e;
}

/*
 * Is the step real? Samsung's own steps are the yardstick: they are measured
 * the same way, in turns, so heat and drift hit all of them alike.
 *
 * 1. The delay line in the RAM interface, which makes the clock for the RAM,
 *    locks to the length of one clock pulse: at the same voltage, 3 % faster
 *    gives a 3 % lower value.
 * 2. Bandwidth with the GPU at full clock.
 */
#define PTS 4

static int go_to(int mhz, unsigned uv)
{
	char c[48];
	int r = proc_write("stock");
	if (r)
		return r;
	snprintf(c, sizeof c, "cap %d", mhz < 1552 ? mhz * 1000 : 0);
	r = proc_write(c);
	if (!r && mhz > 1552) {
		snprintf(c, sizeof c, "set %d %u", mhz, uv);
		r = use_tune(mhz);
		if (!r)
			r = proc_write(c);
	}
	return r;
}

/* mean and standard error */
static void stats(const double *v, int n, double *mean, double *err)
{
	double s = 0, q = 0;
	for (int i = 0; i < n; i++)
		s += v[i] / n;
	for (int i = 0; i < n; i++)
		q += (v[i] - s) * (v[i] - s);
	*mean = s;
	*err = n > 1 ? sqrt(q / (n - 1) / n) : 0;
}

static int proof(int mhz, unsigned uv)
{
	enum { R1 = 10, R2 = 5 };
	const int pt[PTS] = { 1264, 1464, 1552, mhz };
	double bw[PTS][3][R2], m, e;
	struct result info[PTS] = { 0 };
	char t[LIVE];
	double line[PTS][R1];
	int r = 0;

	say("1. Length of a clock pulse at the RAM interface (shorter = faster; voltage counts too)\n");
	for (int k = 0; k < R1 && !r; k++) {
		for (int j = 0; j < PTS && !r; j++) {
			int i = k & 1 ? PTS - 1 - j : j;
			const char *p;
			r = go_to(pt[i], uv);
			if (r) {
				say("  %d MHz refused: %s\n", pt[i], strerror(-r));
				break;
			}
			proc_read(t, sizeof t);
			line[i][k] = 0;
			if ((p = strstr(t, "dll=")))
				p += 4;
			for (int ch = 0; ch < 4 && p; ch++) {
				unsigned a = 0, b = 0;
				sscanf(p, "%x/%x", &a, &b);
				line[i][k] += (b >> 8 & 0x1ff) / 4.0;
				if ((p = strchr(p, ' ')))
					p++;
			}
			if (!k) {
				parse(t, &info[i]);
				if (logfd >= 0)
					(void)!write(logfd, t, strlen(t));
			}
		}
	}
	if (!r) {
		for (int i = 0; i < PTS; i++) {
			double g[R1];
			for (int k = 0; k < R1; k++)
				g[k] = line[2][k] > 0 ? (line[i][k] / line[2][k] - 1) * 100 : 0;
			stats(line[i], R1, &m, &e);
			say("  %d MHz at %.2f mV: %.2f", pt[i], info[i].mv, m);
			stats(g, R1, &m, &e);
			say(i == 2 ? "\n" : " (%+.1f%% +-%.1f)\n", m, e);
		}
	}

	gpu_fix(gpu_full ? gpu_top : gpu_mid);
	say("2. Bandwidth, GPU and big cores together\n");
	for (int k = 0; k < R2; k++)
		for (int j = 0; j < PTS; j++) {
			int i = k & 1 ? PTS - 1 - j : j;
			cool_down(COOL, 60);
			r = go_to(pt[i], uv);
			if (r) {
				say("  %d MHz refused: %s\n", pt[i], strerror(-r));
				return r;
			}
			for (int b = 0; b < 3; b++) {
				t[0] = 0;
				bw[i][b][k] = burst(b, b ? NULL : t);
				if (bw[i][b][k] < 0) {
					say("  The GPU did not finish its work.\n");
					return 3;
				}
				if (!b) {
					parse(t, &info[i]);
					info[i].gpu_mhz = gpu_get("clock");
				}
			}
			int h = hottest();
			if (h > info[i].hot)
				info[i].hot = h;
		}
	for (int i = 0; i < PTS; i++) {
		static const char *name[] = { "read", "write", "copy" };
		say("  %d MHz (counter %.1f, GPU %d, %d C):", pt[i], info[i].counted, info[i].gpu_mhz, info[i].hot);
		for (int b = 0; b < 3; b++) {
			double g[R2], v, ve;
			for (int k = 0; k < R2; k++)
				g[k] = (bw[i][b][k] / bw[2][b][k] - 1) * 100;
			stats(bw[i][b], R2, &v, &ve);
			stats(g, R2, &m, &e);
			say("  %s %.2f", name[b], v);
			if (i != 2)
				say(" (%+.1f%% +-%.1f)", m, e);
		}
		say("\n");
	}
	say("  Clock change against 1552: %+.1f%%, %+.1f%% and %+.1f%%\n", (pt[0] / 1552.0 - 1) * 100,
	    (pt[1] / 1552.0 - 1) * 100, (pt[3] / 1552.0 - 1) * 100);
	return 0;
}

/*
 * Signal timing sweep. The module stops Android for some hundredths of a second
 * per test, see mif_shot.h; here only the bookkeeping. The screen has to be off
 * so that the display doesn't read the RAM meanwhile.
 *
 * Every channel has two byte lanes (a = even, b = odd bytes) with a delay of
 * their own for writing and reading, trained at start-up for 1552 MHz. Move one
 * lane at a time until its data goes wrong: a lane that still sits in the middle
 * of its room has as much to the left as to the right.
 */
static int shot_uv = 900000;

struct shot {
	int err;
	unsigned warm, lane[2], dq, beat, in_ram, reading, passes, us, dll;
	unsigned late[2], early[2], other[2], seen;
};

static const struct knob {
	const char *name;
	int reg, step, max, bits;
} knobs[] = {
	{ "write delay", 0x30, 2, 30, 8 },	/* sign and magnitude */
	{ "read delay", 0x20, 2, 30, 8 },
	{ "read voltage", 0xc8, 1, 21, 6 },	/* absolute, 22 = as set at start-up */
};
#define KNOBS 3

static int resync;		/* the PHY takes new delays only after a pulse */
static int sweep_passes = 4;

static int run_shot(int mhz, const char *regs, struct shot *s)
{
	char c[600], t[LIVE] = "";
	int r;
	snprintf(c, sizeof c, "shot %d %d %d%s", mhz, shot_uv, sweep_passes, regs);
	memset(s, 0, sizeof *s);
	/* eight busy cores heat the phone, and then the kernel slows the RAM */
	if (hottest() >= HOT)
		cool_down(COOL, 180);
	for (int i = 0, busy = 0; ((r = proc_write(c)) == -EAGAIN || r == -EBUSY) && i < 60; i++) {
		if (r == -EBUSY) {
			if (busy++ > 8)
				return r;
			continue;	/* the module has already tried for a second or more */
		}
		if (!i)
			say(" [the kernel lowered the RAM to %ld MHz at heat level %d, %d C, waiting]",
			    get_num(DEVFREQ "cur_freq") / 1000, ram_level(), hottest());
		sleep(3);
	}
	if (r)
		return r;
	r = proc_read_file("/proc/inferno_shot", t, sizeof t);
	if (r < 0)
		return r;
	if (sscanf(t, "err=%d warm=%u lane0=%u lane1=%u dq=%x beat=%x in_ram=%u reading=%u passes=%u us=%u dll=%x",
		   &s->err, &s->warm, &s->lane[0], &s->lane[1], &s->dq, &s->beat,
		   &s->in_ram, &s->reading, &s->passes, &s->us, &s->dll) != 11)
		return -EPROTO;
	char *p = strstr(t, "late=");
	if (p)
		sscanf(p, "late=%u,%u early=%u,%u other=%u,%u of %u", &s->late[0], &s->late[1],
		       &s->early[0], &s->early[1], &s->other[0], &s->other[1], &s->seen);
	return s->err ? s->err : s->warm ? -EILSEQ : 0;
}

static unsigned knob_code(int k, int off)
{
	if (knobs[k].bits == 6)
		return 22 + off;
	return lane_code(off);
}

/* both lanes of channel ch */
static int knob_shot(int mhz, int k, int ch, int a, int b, struct shot *s)
{
	char regs[96];
	int bits = knobs[k].bits;
	int n = snprintf(regs, sizeof regs, " c%d.%x:%x:%x", ch, knobs[k].reg,
			 (1 << 2 * bits) - 1, knob_code(k, a) | knob_code(k, b) << bits);
	if (resync && bits == 8)
		snprintf(regs + n, sizeof regs - n, " c%d.50:1000000:1000000", ch);
	return run_shot(mhz, regs, s);
}

/*
 * Goes outwards in small steps and never past the first wrong data: a delay far
 * outside hangs the memory controller. Each value is on the screen before it is
 * tried, so a freeze shows what caused it. Returns the number of edges found.
 */
static int sweep_lanes(int mhz, int k)
{
	int edge[4][2][2], r, found = 0;
	unsigned dq[4][2][2] = { 0 };
	struct shot s;

	say("  %s\n", knobs[k].name);
	for (int ch = 0; ch < 4; ch++)
		for (int d = 1; d >= 0; d--) {	/* upwards first, no sign involved */
			int alive[2] = { 1, 1 };
			say(d ? "    ch%d up" : "   down", ch);
			edge[ch][0][d] = edge[ch][1][d] = knobs[k].max;
			for (int off = knobs[k].step; off <= knobs[k].max && (alive[0] || alive[1]); off += knobs[k].step) {
				int v = d ? off : -off;
				unsigned bad[2] = { ~0u, ~0u };
				say(" %d", off);
				usleep(4000);	/* lets USB finish */
				for (int again = 0; again < 2; again++) {	/* wrong twice counts */
					r = knob_shot(mhz, k, ch, alive[0] ? v : 0, alive[1] ? v : 0, &s);
					if (r)
						return r;
					bad[0] = s.lane[0] ? bad[0] : 0;
					bad[1] = s.lane[1] ? bad[1] : 0;
					if (!bad[0] && !bad[1])
						break;
				}
				for (int l = 0; l < 2; l++)
					if (alive[l] && bad[l]) {
						alive[l] = 0;
						found++;
						say("%c", 'a' + l);
						edge[ch][l][d] = off - knobs[k].step;
						dq[ch][l][d] = s.dq >> 8 * l & 0xff;
					}
			}
			if (!d)
				say("\n");
		}
	for (int ch = 0; ch < 4; ch++) {
		say("   ");
		for (int l = 0; l < 2; l++)
			say(" ch%d%c -%d..+%d middle %+.1f (lines %02x %02x)", ch, 'a' + l, edge[ch][l][0],
			    edge[ch][l][1], (edge[ch][l][1] - edge[ch][l][0]) / 2.0, dq[ch][l][0], dq[ch][l][1]);
		say("\n");
	}
	return found;
}

static int sweep(int n, char **mhz)
{
	struct shot s;
	int r, use[KNOBS] = { 1, 1, 1 };

	r = run_shot(1552, "", &s);
	if (!r && s.us) {	/* about 30 ms per test, four rounds are the warm-up */
		sweep_passes = 30000 / (s.us / (sweep_passes + 4) + 1);
		sweep_passes = sweep_passes < 4 ? 4 : sweep_passes > 150 ? 150 : sweep_passes;
		r = run_shot(1552, "", &s);
	}
	if (r)
		return r;
	say("One test: %u MB in %.0f ms. Next: each delay further from the middle, a and b mark the first wrong data.\n", s.passes / 4, s.us / 1000.0);
	for (int i = 0; i < n; i++) {
		int f = atoi(mhz[i]), wrong = 0;
		unsigned lanes[2] = { 0 }, dq = 0, beat = 0, ram = 0, mb = 0;
		usleep(300000);
		say("%d MHz at %.1f mV\n", f, shot_uv / 1000.0);
		sync();
		for (int j = 0; j < 20; j++) {
			r = run_shot(f, "", &s);
			if (r)
				return r;
			wrong += s.lane[0] || s.lane[1];
			lanes[0] += s.lane[0];
			lanes[1] += s.lane[1];
			dq |= s.dq;
			beat |= s.beat;
			ram += s.in_ram;
			mb += s.passes / 4;
		}
		say("  timing as it is: %d of 20 tests wrong, %u MB (lane a %u, b %u, lines %04x, beats %04x, %u wrong in RAM), delay line %x\n",
		    wrong, mb, lanes[0], lanes[1], dq, beat, ram, s.dll >> 8 & 0x1ff);
		if (wrong > 5) {
			say("  Too many errors to tell the lanes apart, stopping here.\n");
			return 0;
		}
		for (int k = 0; k < KNOBS; k++)
			if (use[k]) {
				r = sweep_lanes(f, k);
				if (!r && !resync && knobs[k].bits == 8) {
					say("  no effect, again with a resync pulse\n");
					resync = 1;
					r = sweep_lanes(f, k);
				}
				if (r < 0)
					return r;
				use[k] = r > 0;
			}
	}
	return 0;
}

/* all lanes at t, but channel ch moved by a and b in one direction of traffic */
static int tune_shot(const struct tune *t, int k, int ch, int a, int b, const char *more, struct shot *s)
{
	char regs[320];
	int n = 0;
	for (int i = 0; i < 2; i++)
		for (int c = 0; c < 4; c++) {
			int x = t->off[i][c][0], y = t->off[i][c][1];
			if (i == k && (c == ch || ch < 0)) {
				x += a;
				y += b;
			}
			n += snprintf(regs + n, sizeof regs - n, " c%d.%x:ffff:%x", c, knobs[i].reg,
				      lane_code(x) | lane_code(y) << 8);
		}
	if (more)
		snprintf(regs + n, sizeof regs - n, "%s", more);
	return run_shot(t->mhz, regs, s);
}

/* how many of n tests went wrong */
static int tune_clean(const struct tune *t, int shift, const char *more, int n)
{
	struct shot s;
	int bad = 0;
	for (int i = 0; i < n && bad < 2; i++) {
		int r = tune_shot(t, 0, -1, shift, shift, more, &s);
		if (r)
			return r;
		bad += s.lane[0] || s.lane[1];
	}
	return bad;
}

/* room to both sides of t, [direction of traffic][channel][lane][down, up] */
static int tune_room(const struct tune *t, const char *more, int room[2][4][2][2])
{
	struct shot s;
	for (int k = 0; k < 2; k++)
		for (int ch = 0; ch < 4; ch++)
			for (int d = 0; d < 2; d++) {
				int alive[2] = { 1, 1 };
				for (int off = 1; alive[0] || alive[1]; off++) {
					int v[2], bad[2] = { 1, 1 };
					for (int l = 0; l < 2; l++) {
						v[l] = alive[l] ? d ? off : -off : 0;
						/* the end of what the module takes */
						if (alive[l] && abs(t->off[k][ch][l] + v[l]) > 30) {
							room[k][ch][l][d] = off - 1;
							alive[l] = v[l] = 0;
						}
					}
					if (!alive[0] && !alive[1])
						break;
					for (int again = 0; again < 2 && (bad[0] || bad[1]); again++) {
						int r = tune_shot(t, k, ch, v[0], v[1], more, &s);
						if (r)
							return r;
						bad[0] &= !!s.lane[0];
						bad[1] &= !!s.lane[1];
					}
					for (int l = 0; l < 2; l++)
						if (alive[l] && bad[l]) {
							room[k][ch][l][d] = off - 1;
							alive[l] = 0;
						}
				}
			}
	return 0;
}

static int tune(int from, int to, int step)
{
	struct tune cur = { 0 };
	struct shot s;
	int r, room[2][4][2][2], last = 1552;
	FILE *f;

	r = run_shot(1552, "", &s);
	if (r)
		return r;
	for (int c = 0; c < 8; c++)
		cur.off[1][c / 2][c % 2] = 3;	/* measured: all speeds need it */
	load_tune();		/* keeps what is known about lower speeds */
	f = fopen(TUNE_FILE, "w");
	if (!f)
		return -errno;
	for (int i = 0; i < ntuned && tuned[i].mhz < from; i++) {
		fprintf(f, "%d", tuned[i].mhz);
		for (int k = 0; k < 16; k++)
			fprintf(f, " %d", tuned[i].off[k / 8][k / 2 % 4][k % 2]);
		fprintf(f, "\n");
		cur = tuned[i];
		last = cur.mhz;
	}
	say("Per lane: delay / room on each side in steps. Channels 0 to 3, two lanes each.\n");
	for (int mhz = from; mhz <= to; mhz += step) {
		static const int tries[] = { 0, 2, -2, 4, -4 };
		int shift = 0, least = 99, bad;
		struct tune plain = { .mhz = mhz };

		/* measured: 5 to 6 steps later per 256 MHz */
		for (int c = 0; c < 8; c++)
			cur.off[0][c / 2][c % 2] += (int)(lround((mhz - 1552) * 5.4 / 256) - lround((last - 1552) * 5.4 / 256));
		cur.mhz = last = mhz;
		say("%d MHz", mhz);
		sync();
		usleep(20000);
		for (int i = 0; i < 5; i++) {
			shift = tries[i];
			bad = tune_clean(&cur, shift, NULL, 5);
			if (bad <= 0)
				break;
		}
		if (bad < 0)
			return bad;
		if (bad) {
			say("  wrong data with every setting I tried, this is the end.\n");
			break;
		}
		for (int c = 0; c < 8; c++)
			cur.off[0][c / 2][c % 2] += shift;
		r = tune_room(&cur, NULL, room);
		if (r)
			return r;
		bad = tune_clean(&plain, 0, NULL, 5);
		if (bad < 0)
			return bad;
		say("  clean when centred (with the delays from start-up: %s)\n", bad ? "wrong data" : "clean");
		fprintf(f, "%d", mhz);
		for (int k = 0; k < 2; k++) {
			say(k ? "    read " : "    write");
			for (int c = 0; c < 8; c++) {
				int *o = &cur.off[k][c / 2][c % 2], *e = room[k][c / 2][c % 2];
				int side = (e[0] + e[1]) / 2;
				*o += (e[1] - e[0]) / 2;
				if (side < least)
					least = side;
				say("%s %+d/%d", c % 2 ? "" : " ", *o, side);
				fprintf(f, " %d", *o);
			}
			say("\n");
		}
		fprintf(f, "\n");
		fflush(f);
		fsync(fileno(f));
		if (least < 3) {
			say("  Less than 3 steps left, going further makes no sense.\n");
			break;
		}
	}
	fclose(f);
	return 0;
}

/*
 * The room of each data line on its own, seen from the tuned delay of its lane.
 * All eight lines of a lane move together, so a line that sits off the middle of
 * its neighbours loses first. Goes a few steps past the first loser, not further:
 * delays far outside hang the memory controller.
 */
#define PAST 6
static int lines(int mhz)
{
	static const char *const way[] = { "write", "read " };
	struct tune t;
	struct shot s;
	int r, worst = 99, wk = 0, wc = 0, wl = 0;

	load_tune();
	if (!tune_at(mhz, &t) || !t.mhz) {
		say("There are no tuned delays for %d MHz.\n", mhz);
		return -ENOENT;
	}
	r = tune_clean(&t, 0, NULL, 10);
	if (r < 0)
		return r;
	say("%d MHz at %.1f mV with the saved delays: %s\n", mhz, shot_uv / 1000.0, r ? "wrong data" : "clean");
	if (r)
		return 0;
	say("Steps of room per line, down/up. Lines 0 to 7 are lane a, 8 to 15 lane b.\n");
	for (int k = 0; k < 2; k++)
		for (int ch = 0; ch < 4; ch++) {
			int edge[16][2];
			for (int d = 0; d < 2; d++) {
				int first[2] = { 0, 0 }, alive[2] = { 1, 1 };
				unsigned gone = 0;
				for (int i = 0; i < 16; i++)
					edge[i][d] = -1;		/* not reached */
				for (int off = 1; alive[0] || alive[1]; off++) {
					int v[2];
					unsigned dq = 0xffff;
					for (int l = 0; l < 2; l++) {
						v[l] = d ? off : -off;
						if (abs(t.off[k][ch][l] + v[l]) > 30 || (first[l] && off > first[l] + PAST) ||
						    (gone >> 8 * l & 0xff) == 0xff)
							alive[l] = 0;
						if (!alive[l])
							v[l] = 0;
					}
					if (!alive[0] && !alive[1])
						break;
					for (int again = 0; again < 2 && dq; again++) {	/* wrong twice counts */
						r = tune_shot(&t, k, ch, v[0], v[1], NULL, &s);
						if (r)
							return r;
						dq &= s.dq;
					}
					for (int i = 0; i < 16; i++)
						if (dq >> i & 1 && !(gone >> i & 1)) {
							gone |= 1u << i;
							edge[i][d] = off - 1;
							if (!first[i / 8])
								first[i / 8] = off;
						}
				}
			}
			say("  %s ch%d ", way[k], ch);
			for (int i = 0; i < 16; i++) {
				char a[2][12];
				for (int d = 0; d < 2; d++) {
					snprintf(a[d], sizeof a[d], edge[i][d] < 0 ? "more" : "%d", edge[i][d]);
					if (edge[i][d] >= 0 && edge[i][d] < worst) {
						worst = edge[i][d];
						wk = k, wc = ch, wl = i;
					}
				}
				say("%s%s/%s", i == 8 ? " | " : " ", a[0], a[1]);
			}
			say("\n");
		}
	say("Least room: %s, channel %d, line %d: %d steps.\n", way[wk], wc, wl, worst);
	return 0;
}

/*
 * Read latencies at the speeds they are made for. The chips allow each one only
 * between two clocks (with DBI: 32 up to 1600 MHz, 36 up to 1866, 40 up to 2133),
 * so a trial of 36 at 1552 says nothing.
 */
static void latency_words(char *b, int size, int mhz, int rl, int fetch, int train)
{
	struct mif_row w = { 0 };
	mif_make_row(mhz, 32, &w);
	snprintf(b, size, " d2:%x d4:%x d6:%x d11:%x p4:%x p5:%x", (w.data & ~63) | rl, w.fetch + fetch,
		 0x319ba00a | (rl / 4 + 12 + train) << 4, 0x00200800 | (0x28 | (rl / 4 - 3)) << 2,
		 rl << 24 | 0xb000, rl << 16 | 0xb0);
}

static int latency_try(const struct tune *t, int rl, int fetch, int train)
{
	enum { TESTS = 12 };
	unsigned late[2] = { 0 }, early[2] = { 0 }, other[2] = { 0 }, dq = 0;
	double seen = 1e-9;
	char words[120];
	struct shot s;
	int wrong = 0, n;

	latency_words(words, sizeof words, t->mhz, rl, fetch, train);
	say("  RL %d%s%s", rl, fetch == 1 ? ", fetch +1" : fetch == 2 ? ", fetch +2" : "",
	    train == 1 ? ", training +1" : train == -1 ? ", training -1" : "");
	sync();
	usleep(20000);
	for (n = 0; n < TESTS && !wrong; n++) {
		int r = tune_shot(t, 0, 0, 0, 0, words, &s);
		if (r)
			return r;
		wrong += s.lane[0] || s.lane[1];
		seen += s.seen / 1000.0;
		dq |= s.dq;
		for (int l = 0; l < 2; l++) {
			late[l] += s.late[l];
			early[l] += s.early[l];
			other[l] += s.other[l];
		}
	}
	if (!wrong)
		say(": clean, %.0f MB\n", seen * 1000 * 8 / 1e6);
	else
		say(": %d of %d wrong, lines %04x, per 1000 words late %.1f %.1f early %.1f %.1f other %.1f %.1f\n", wrong, n, dq,
		    late[0] / seen, late[1] / seen, early[0] / seen, early[1] / seen, other[0] / seen, other[1] / seen);
	return wrong;
}

static int latency(int n, char **arg)
{
	static char *const usual[] = { "1648", "1744", "1872", "1904", "1920", "1936" };
	int r, failed = 0;

	load_tune();
	if (!ntuned) {
		say("There are no tuned delays yet.\n");
		return -ENOENT;
	}
	if (!n) {
		n = sizeof usual / sizeof *usual;
		arg = (char **)usual;
	}
	say("Wrong words by lane a and b: what belongs 8 beats later, earlier, or neither.\n");
	for (int i = 0; i < n; i++) {
		struct tune t;
		int f = atoi(arg[i]);
		if (f < 1604 || f > 2000 || f % 4 || !tune_at(f, &t)) {
			say("%s: 1604 to 2000 MHz in steps of 4.\n", arg[i]);
			return -EINVAL;
		}
		say("%d MHz at %.1f mV, %.1f ns with RL 32, %.1f with 36\n", f, shot_uv / 1000.0, 32e3 / f, 36e3 / f);
		r = latency_try(&t, 32, 0, 0);
		if (r < 0)
			return r;
		r = latency_try(&t, 36, 0, 0);
		if (r < 0)
			return r;
		if (r && ++failed == 2) {	/* each wrong test is a risk */
			say("36 is wrong at two speeds, that is enough.\n");
			return 0;
		}
		if (!failed && f > 1866) {
			r = latency_try(&t, 40, 0, 0);
			if (r < 0)
				return r;
		}
	}
	return 0;
}

/* The kernel's speed table has one offset per speed. Does it do the same job? */
/*
 * One write delay for all lanes, from a field the kernel's own speed table
 * already has: nobody needs tuned delays or new code then. First at a speed
 * that has room without any delay, one step at a time and only up to the first
 * wrong word, in case the field does something else. Then at the real speed.
 */
static int shared_clean(int mhz, int d, int tests)
{
	struct tune none = { .mhz = mhz };
	char more[128];
	int n = 0, bad = 0;
	struct shot s;
	for (int c = 0; c < 4; c++)
		n += snprintf(more + n, sizeof more - n, " c%d.b8:ff:%x", c, d);
	for (int i = 0; i < tests && !bad; i++) {
		int r = tune_shot(&none, 0, -1, 0, 0, more, &s);
		if (r)
			return r;
		bad = s.lane[0] || s.lane[1];
	}
	return bad;
}

static int shared(int mhz, int want)
{
	int r, lo = want, hi = want;

	if (mhz < 1744 || mhz > 1904 || mhz % 4 || want < 1 || want > 12) {
		say("1744 to 1904 MHz in steps of 4, delay 1 to 12.\n");
		return -EINVAL;
	}
	say("One write delay for all lanes, %.1f mV\n1744 MHz:", shot_uv / 1000.0);
	for (int d = 1; d <= want; d++) {
		say(" %d", d);
		r = shared_clean(1744, d, 3);
		if (r < 0)
			return r;
		if (r) {
			say(" wrong data. This field does something else, so it can't be used.\n");
			return 0;
		}
	}
	say(" all clean\n%d MHz: %d", mhz, want);
	r = shared_clean(mhz, want, 20);
	if (r < 0)
		return r;
	if (r) {
		say(" wrong data. This field doesn't do the job.\n");
		return 0;
	}
	say(" clean in 20 tests");
	for (int side = -1; side <= 1; side += 2)
		for (int d = want + side; d >= 1 && abs(d - want) <= 3; d += side) {
			say(", %d", d);
			r = shared_clean(mhz, d, 5);
			if (r < 0)
				return r;
			if (r) {
				say(" wrong");
				break;
			}
			if (d < lo)
				lo = d;
			if (d > hi)
				hi = d;
		}
	say("\n  %d to %d are clean.\n", lo, hi);
	return 0;
}

static int kernel_table(void)
{
	struct shot s;
	int r = run_shot(1552, "", &s), room[2][4][2][2];

	if (r)
		return r;
	struct tune none = { .mhz = 1808 };
	char more[128];
	for (int d = 1; d <= 5; d++) {
		int n = 0;
		for (int c = 0; c < 4; c++)
			n += snprintf(more + n, sizeof more - n, " c%d.b8:ff:%x", c, d);
		if (d == 1)
			say("Offset in the kernel's own table at 1808 MHz:");
		say(" %d", d);
		usleep(4000);
		r = tune_clean(&none, 0, more, 3);
		if (r < 0)
			return r;
		if (r) {
			say(" wrong data, it does something else.\n");
			return 0;
		}
	}
	r = tune_room(&none, more, room);
	if (r)
		return r;
	for (int k = 0; k < 2; k++) {
		say(k ? "    read " : "\n    write");
		for (int c = 0; c < 8; c++)
			say("%s -%d+%d", c % 2 ? "" : " ", room[k][c / 2][c % 2][0], room[k][c / 2][c % 2][1]);
		say("\n");
	}
	return 0;
}

/*
 * Which lever moves the limit? Every speed gets the same short tests with one
 * thing changed at a time, all of them together first.
 */
static int levers(int from, int to)
{
	enum { TESTS = 10, RAM_UV = 1150000, CTRL_UV = 950000 };
	struct { const char *name; int rl, use; unsigned ram, uv; } set[] = {
		{ "both voltages", 32, 1, RAM_UV, CTRL_UV },
		{ "as before", 32, 1, 0, 900000 },
		{ "RAM 1150 mV", 32, 1, RAM_UV, 900000 },
		{ "controller 950 mV", 32, 1, 0, CTRL_UV },
	};
	enum { SETS = sizeof set / sizeof *set };
	static const int shifts[] = { 0, 2, -2 };
	char t[LIVE] = "", *p;
	struct shot s;
	int r;

	load_tune();
	if (!ntuned) {
		say("No tuned delays yet, run tune first.\n");
		return -ENOENT;
	}
	proc_read(t, sizeof t);
	int mem = (p = strstr(t, "vdd_mem_uv=")) ? atoi(p + 11) : 0;
	if (mem > 0)
		say("BUCK7, by Samsung's board file the RAM's own supply: %.2f mV\n", mem / 1000.0);
	else
		say("BUCK7 can't be read (%d).\n", mem);
	r = set_levers(32, RAM_UV);
	if (r) {
		say("I leave the RAM voltage alone (%s).\n", strerror(-r));
		set[0].use = set[2].use = 0;
	}
	/* at stock speed first, where every setting has to work */
	for (int i = SETS - 1; i >= 0; i--) {	/* both together only if each is fine */
		int bad = 0;
		if (!set[i].use)
			continue;
		if ((r = set_levers(set[i].rl, set[i].ram)))
			return r;
		shot_uv = set[i].uv;
		for (int k = 0; k < 5; k++) {
			if ((r = run_shot(1552, "", &s)))
				return r;
			bad += s.lane[0] || s.lane[1];
		}
		say("1552 MHz, %s: %s\n", set[i].name, bad ? "wrong data, I leave it out" : "clean");
		if (bad)
			set[i].use = set[0].use = 0;
	}
	sweep_passes = 8;
	for (int mhz = from; mhz <= to; mhz += 32) {
		struct tune t0;
		int wrong_all = TESTS;
		tune_at(mhz, &t0);
		say("%d MHz\n", mhz);
		sync();
		usleep(20000);
		for (int i = 0; i < SETS; i++) {
			unsigned best = ~0u, bits, best_mb = 0, mb;
			int wrong, best_wrong = 0, best_shift = 0;
			if (!set[i].use)
				continue;
			if ((r = set_levers(set[i].rl, set[i].ram)))
				return r;
			shot_uv = set[i].uv;
			say("  %-21s", set[i].name);
			usleep(4000);
			for (int k = 0; k < 3 && best; k++) {
				bits = mb = wrong = 0;
				for (int n = 0; n < TESTS; n++) {
					r = tune_shot(&t0, 0, -1, shifts[k], shifts[k], NULL, &s);
					if (r == -EIO) {
						say(" the PLL doesn't lock, this is its end.\n");
						return 0;
					}
					if (r)
						return r;
					bits += s.lane[0] + s.lane[1];
					wrong += s.lane[0] || s.lane[1];
					mb += s.passes / 4;
				}
				if (bits < best) {
					best = bits;
					best_wrong = wrong;
					best_mb = mb;
					best_shift = shifts[k];
				}
			}
			if (best)
				say(" %d of %d tests wrong, %u bits in %u MB (write delay %+d)\n",
				    best_wrong, TESTS, best, best_mb, best_shift);
			else
				say(" clean, %u MB (write delay %+d)\n", best_mb, best_shift);
			if (best_wrong < wrong_all)
				wrong_all = best_wrong;
		}
		if (wrong_all == TESTS) {
			say("Every setting fails every time, so this is the end.\n");
			break;
		}
	}
	return 0;
}

/*
 * Read latency 36 at 1552 MHz: some lanes deliver what belongs 4 clocks later.
 * Changes one more field at a time. dN and pN are words of Samsung's speed rows,
 * see mif_rows.h. The number is on the screen before each try, for a freeze.
 */
static int rltest(int from)
{
#define RL36 " d2:4732bbe4 d11:2008b8"
#define TR36 " d6:319ba15a"
#define PH36 " p4:2400b000 p5:2400b0"
	static const struct { const char *name, *words; } v[] = {
		{ "Samsung's 32", "" },
		{ "28, same rule", " d2:4732bbdc d11:2008b0 d6:319ba13a p4:1c00b000 p5:1c00b0" },
		{ "36, as last time", RL36 TR36 PH36 },
		{ "36, fetch 4", RL36 TR36 PH36 " d4:4e04" },
		{ "36, fetch 5", RL36 TR36 PH36 " d4:4e05" },
		{ "36, training of 32", RL36 PH36 },
		{ "36, training + 1", RL36 " d6:319ba16a" PH36 },
		{ "36, PHY field A", RL36 TR36 " p4:2400a000 p5:2400a0" },
		{ "36, PHY field C", RL36 TR36 " p4:2400c000 p5:2400c0" },
		{ "36, PHY field 7", RL36 TR36 " p4:24007000 p5:240070" },
		{ "36, PHY 32 + field F", RL36 TR36 " p4:2000f000 p5:2000f0" },
		{ "36, PHY 35", RL36 TR36 " p4:2300b000 p5:2300b0" },
		{ "36, PHY 34", RL36 TR36 " p4:2200b000 p5:2200b0" },
		{ "36, PHY 33", RL36 TR36 " p4:2100b000 p5:2100b0" },
		{ "36, PHY 32", RL36 TR36 },
		{ "36, CON5 6", RL36 TR36 PH36 " p20:80600000 p21:40060000" },
		{ "36, CON5 8", RL36 TR36 PH36 " p20:80800000 p21:40080000" },
	};
	struct shot s;
	int r, n = sizeof v / sizeof *v;

	sweep_passes = 4;
	say("Of 1000 words read: too late / too early / otherwise wrong, for lane a and b.\n");
	for (int i = from; i < n; i++) {
		double k[6] = { 0 }, seen = 0;
		int wrong = 0;
		say("%2d %-21s", i, v[i].name);
		sync();
		usleep(20000);
		for (int j = 0; j < 6; j++) {
			r = run_shot(1552, v[i].words, &s);
			if (r)
				return r;
			wrong += s.lane[0] || s.lane[1];
			seen += s.seen / 1000.0;
			for (int l = 0; l < 2; l++) {
				k[l] += s.late[l];
				k[2 + l] += s.early[l];
				k[4 + l] += s.other[l];
			}
		}
		if (!wrong)
			say(" CLEAN\n");
		else
			say(" %d of 6 wrong, a %.1f/%.1f/%.1f b %.1f/%.1f/%.1f\n", wrong, k[0] / (seen + 1e-9), k[2] / (seen + 1e-9),
			    k[4] / (seen + 1e-9), k[1] / (seen + 1e-9), k[3] / (seen + 1e-9), k[5] / (seen + 1e-9));
	}
	return 0;
}

/* The module itself looks at the display's power switch and refuses while it is on. */
/* The lock sound plays for some seconds after the screen is off. */
static int wait_silent(void)
{
	char t[LIVE];
	unsigned dev;
	int row = 0, r;

	say("The screen is off. Waiting until nothing but the CPUs uses the RAM.\n");
	for (double t0 = now(); now() - t0 < 60;) {
		r = proc_write("quiet 20");
		if (r)
			return r;
		if (proc_read_file("/proc/inferno_quiet", t, sizeof t) <= 0 || sscanf(t, "slices=%*u dev_beats=%u", &dev) != 1)
			return -EIO;
		row = dev ? 0 : row + 1;
		if (row >= 30 && now() - t0 > 8)
			return 0;
		usleep(150000);
	}
	return -EBUSY;
}

static int wait_dark(void)
{
	struct shot s;
	char t[LIVE] = "";
	int r = 0, asked = 0;
	double t0 = now();

	(void)!system("input keyevent 223 >/dev/null 2>&1");
	while (now() - t0 < 45) {
		sleep(1);
		r = run_shot(1552, "", &s);
		if (!r || r == -EBUSY)
			return wait_silent();
		if (r != -EHOSTDOWN)
			return r;
		if (!asked && now() - t0 > 4) {
			say("The screen is still on. Turn it off with the power button now.\n");
			asked = 1;
		}
	}
	proc_read_file("/proc/inferno_shot", t, sizeof t);
	say("The display never switched off, so nothing was tested.\n%s", t);
	return r;
}

/*
 * Does anything use the RAM while all CPUs stand still? Stock speed, changes
 * nothing. The stopped-phone tests are only safe if the answer is no.
 */
static int quiet(int secs)
{
	char t[LIVE], on[200], was[200] = "";
	unsigned looks = 0, silent = 0, lines = 0, streak = 0, best = 0;
	double t0, kb_max = 0;

	(void)!system("input keyevent 223 >/dev/null 2>&1");
	t0 = now();
	while (now() - t0 < secs) {
		unsigned sl, dev, dsl, cpu, csl, len, own, cyc, disk;
		int r = proc_write("quiet 20");
		if (r) {
			say("  The check was refused: %s\n", strerror(-r));
			return r;
		}
		if (proc_read_file("/proc/inferno_quiet", t, sizeof t) <= 0 ||
		    sscanf(t, "slices=%u dev_beats=%u dev_slices=%u cpu_beats=%u cpu_slices=%u longest_quiet=%u own_beats=%u cycles=%u disk=%u",
			   &sl, &dev, &dsl, &cpu, &csl, &len, &own, &cyc, &disk) != 9)
			return -EIO;
		if (logfd >= 0)
			(void)!write(logfd, t, strlen(t));
		if (!own || !cyc) {
			say("  The counters don't count (%u, %u), so this says nothing.\n", own, cyc);
			return -EIO;
		}
		double kb = 512.0 / own;	/* our own 512 KB tell the size of a beat */
		looks++;
		if (!dev && !cpu) {
			silent++;
			if (++streak > best)
				best = streak;
		} else {
			streak = 0;
		}
		if (dev * kb > kb_max)
			kb_max = dev * kb;
		int n = 0;
		on[0] = 0;
		char *p = strchr(t, '\n');
		for (p = p ? strtok(p + 1, " \n") : NULL; p; p = strtok(NULL, " \n")) {
			char *eq = strchr(p, '=');
			unsigned v = eq ? strtoul(eq + 1, NULL, 16) : 0;
			if (eq && (strstr(p, "_phy") ? v & 1 : v & 0xf))
				n += snprintf(on + n, sizeof on - n, " %.*s", (int)(eq - p), p);
		}
		n += snprintf(on + n, sizeof on - n, "%s", dev ? " | others used the RAM" : " | others silent");
		if (strcmp(on, was) && lines < 40) {
			lines++;
			say("  %4.1f s: on:%s (others %.1f KB in %u of %u slices, CPU side %.1f KB, disk %u)\n",
			    now() - t0, on, dev * kb, dsl, sl, cpu * kb, disk);
			strcpy(was, on);
		}
		usleep(300000);
	}
	say("  %u looks of 20 ms: %u completely silent, longest row %u, most by others %.1f KB\n",
	    looks, silent, best, kb_max);
	return 0;
}

static unsigned mv_arg(const char *a)
{
	return (unsigned)(ceil(atof(a) * 1000 / 6250 - 1e-6) * 6250);
}

static int verdict(int e)
{
	if (e == 1)
		say("  FAILED: the memory returned wrong data. Turn the phone fully off for a minute before using it.\n");
	else if (e == 3)
		say("  FAILED: %s\n", hop_err ? strerror(-hop_err) : "the GPU did not finish its work.");
	else if (e == 2)
		say("  The kernel left this speed by itself (heat or a limit), so it doesn't count.\n");
	else
		say("  PASSED\n");
	return e;
}

#ifndef MINUTE
#define MINUTE 60
#endif

static int kernel_test(int mins)
{
	struct result old, r;
	int e;

	say("1552 MHz\n");
	e = measure(&old, 5, 0);
	show(&old, NULL);
	if (e)
		return verdict(e);
	cool_down(50, 60);
	say("%ld MHz\n", fast_khz / 1000);
	sync();
	hold(fast_khz);
	e = measure(&r, 60, 0);
	hold(OLD_KHZ);
	show(&r, &old);
	if (verdict(e))
		return e;
	cool_down(50, 60);
	say("%ld MHz, switching to Samsung's speeds and back, %d minutes\n", fast_khz / 1000, mins);
	hopping = 1;
	hold(fast_khz);
	e = measure(&r, MINUTE * mins, 0);
	hold(OLD_KHZ);
	show(&r, &old);
	return verdict(e);
}

/*
 * What a 3D game does and the steady tests don't: CPU at full speed next to a full GPU,
 * small random reads through pointers, loads that stop and start together, RAM that
 * dozes off for moments. The first finished kernel passed everything else and then lost
 * one byte of a kernel pointer in 3DMark.
 *
 * Six threads mix four jobs at random: blocks written and compared, a chain of pointers
 * where each link proves the next one before it is followed, arithmetic without memory
 * (wrong there = the CPU, not the RAM), and pauses.
 */
#define GAME_HOT	85
#define GAME_COOL	68
#define NODES		(1 << 18)	/* 16 MB of 64 byte lines per thread */

struct node {
	struct node *next;
	uint64_t key, proof, fill[5];
};
struct game {
	int id, cpu;
	char *mem;
	uint64_t bytes, links, sums;
};
static const char *game_job;		/* the one that found something */
static volatile int game_hush;		/* everybody pauses */

static uint64_t proof_of(const struct node *n, uint64_t next, uint64_t key)
{
	return mix(next ^ key ^ (uintptr_t)n * 0x9e3779b97f4a7c15ULL);
}

static void game_wrong(const char *job, const struct game *g, const void *p, uint64_t want, uint64_t got)
{
	uint64_t pa = p ? phys(p) : 0;
	/* the bad cell of the first test phone */
	if ((pa & ~7ULL) == 0x859e1728 && (want ^ got) == 1 << 20) {
		say("  (the known bad cell of the first test phone, doesn't count)\n");
		*(volatile uint64_t *)p = want;
		return;
	}
	if (__sync_lock_test_and_set(&stop_all, 1))
		return;
	game_job = job;
	say("  WRONG in %s, core %d, address %09llx: wanted %016llx got %016llx, read again %016llx\n", job,
	    cpu_order[g->cpu], (unsigned long long)pa, (unsigned long long)want, (unsigned long long)got,
	    p ? (unsigned long long)*(const volatile uint64_t *)p : 0ULL);
	say("  at that moment: hottest sensor %d C, RAM heat level %d\n", hottest(), ram_level());
}

static double crunch(int id)
{
	double a[8];
	for (int i = 0; i < 8; i++)
		a[i] = 1 + id + i * 0.125;
	for (int k = 0; k < 60000; k++)
		for (int i = 0; i < 8; i++)
			a[i] = a[i] * 0.999999 + 1.0 / 1024;
	double t = 0;
	for (int i = 0; i < 8; i++)
		t += a[i];
	return t;
}

static void *game_thread(void *arg)
{
	struct game *g = arg;
	struct node *n = (struct node *)g->mem;
	uint64_t *blk = (uint64_t *)(g->mem + NODES * sizeof *n);
	uint64_t seed = mix(g->id * 77 + 1 + (uint64_t)(now() * 1e6));
	double sum = crunch(g->id);

	pin(g->cpu);
	/* one ring through all lines in random order */
	uint32_t *at = malloc(NODES * sizeof *at);
	if (!at)
		return NULL;
	for (uint32_t i = 0; i < NODES; i++)
		at[i] = i;
	for (uint32_t i = NODES - 1; i > 0; i--) {
		seed = mix(seed + 0x9e3779b97f4a7c15ULL);
		uint32_t j = seed % i, t = at[i];
		at[i] = at[j];
		at[j] = t;
	}
	for (uint32_t i = 0; i < NODES; i++) {
		struct node *p = n + at[i];
		p->next = n + at[(i + 1) % NODES];
		p->key = seed + i;
		p->proof = proof_of(p, (uintptr_t)p->next, p->key);
	}
	free(at);
	struct node *p = n;
	while (!stop_all && !finish) {
#ifdef GAME_PLANT
		GAME_PLANT(g->id, n, blk);
#endif
		while ((rest || game_hush) && !stop_all && !finish)
			usleep(rest ? 20000 : 200);
		seed = mix(seed + 0x9e3779b97f4a7c15ULL);
		switch (seed & 3) {
		case 0:					/* 2 MB written, then compared */
			for (int i = 0; i < 2 * MB / 8; i++)
				blk[i] = seed + i * 0x9e3779b97f4a7c15ULL;
			for (int i = 0; i < 2 * MB / 8 && !stop_all; i++) {
				uint64_t v = ((volatile uint64_t *)blk)[i], w = seed + i * 0x9e3779b97f4a7c15ULL;
				if (v != w)
					game_wrong("written blocks", g, blk + i, w, v);
			}
			g->bytes += 4 * MB;
			break;
		case 1:					/* the ring */
			for (int i = 0; i < 40000 && !stop_all; i++) {
				uint64_t next = (uintptr_t)*(struct node *volatile *)&p->next;
				uint64_t key = *(volatile uint64_t *)&p->key, pr = *(volatile uint64_t *)&p->proof;
				if (pr != proof_of(p, next, key)) {
					game_wrong("pointers", g, p, proof_of(p, next, key), pr);
					say("  the line said: next %016llx, key %016llx; the ring is at %016llx\n",
					    (unsigned long long)next, (unsigned long long)key, (unsigned long long)(uintptr_t)n);
					break;
				}
				if (!(i & 7)) {
					p->key = key + 1;
					p->proof = proof_of(p, next, key + 1);
				}
				p = (struct node *)(uintptr_t)next;
			}
			g->links += 40000;
			break;
		case 2:
			for (int i = 0; i < 4 && !stop_all; i++) {
				double t = crunch(g->id);
				uint64_t a, b;
				memcpy(&a, &sum, 8);
				memcpy(&b, &t, 8);
				if (a != b)
					game_wrong("arithmetic", g, NULL, a, b);
				g->sums++;
			}
			break;
		default:
			usleep(50 + (seed >> 8) % 3000);
		}
	}
	return NULL;
}

static int game(int secs, long khz)
{
	pthread_t th[6];
	struct game g[6];
	int n = ncpu < 6 ? ncpu : 6, hot = -1, level = -1, looks = 0, slow = 0, fault = 0;
	uint64_t gbytes = 0, bytes = 0, links = 0, sums = 0, seed = 1;
	unsigned round = 0;
	char fast[96];

	snprintf(fast, sizeof fast, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", cpu_order[0]);
	sync();
	if (hold(khz)) {
		say("This kernel does not take %ld MHz.\n", khz / 1000);
		return 3;
	}
	usleep(100000);
	gpu_fix(gpu_top);
	stop_all = finish = rest = game_hush = 0;
	for (int i = 0; i < n; i++) {
		size_t size = NODES * sizeof(struct node) + 2 * MB;
		g[i] = (struct game){ .id = i, .cpu = i };
		g[i].mem = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (g[i].mem == MAP_FAILED) {
			say("Not enough free memory, close some apps.\n");
			stop_all = 1;
			n = i;
			break;
		}
		pthread_create(&th[i], NULL, game_thread, &g[i]);
	}
	if (stop_all)
		fault = 1;
	double worked = 0, t0 = now(), last = t0, told = t0, t;
	while (!stop_all && !fault && worked < secs && (t = now()) - t0 < 4 * secs) {
		if (!rest)
			worked += t - last;
		last = t;
		int h = hottest(), l = ram_level();
		hot = h > hot ? h : hot;
		level = l > level ? l : level;
		rest = rest ? h > GAME_COOL : h >= GAME_HOT;
		looks++;
		slow += freq_get("cur_freq") != khz;
		if (t - told >= 15) {
			told = t;
			say("  %.0f s: nothing wrong, %d C, RAM heat level %d, big cores at %ld MHz\n", t - t0, h, l,
			    get_num(fast) / 1000);
		}
		if (rest) {
			usleep(100000);
			continue;
		}
		double until = now() + 0.1;
		while (now() < until && !stop_all && !fault) {
			int64_t bad = gpu_ok ? TEST_ROUND(round++, &gbytes) : (usleep(20000), 0);
			if (bad < 0)
				fault = 1;
			if (bad > 0) {
				stop_all = 1;
				game_job = "the GPU's memory";
			}
		}
		/* everything stops and starts at once */
		seed = mix(seed + 0x9e3779b97f4a7c15ULL);
		game_hush = 1;
		usleep(500 + seed % 20000);
		game_hush = 0;
	}
	hold(OLD_KHZ);
	finish = 1;
	for (int i = 0; i < n; i++) {
		pthread_join(th[i], NULL);
		bytes += g[i].bytes;
		links += g[i].links;
		sums += g[i].sums;
		munmap(g[i].mem, NODES * sizeof(struct node) + 2 * MB);
	}
	say("  %.0f s: GPU %.0f GB, CPU %.0f GB, %.1f million pointers, %.1f thousand sums, up to %d C, RAM heat level %d\n",
	    now() - t0, gbytes / 1e9, bytes / 1e9, links / 1e6, sums / 1e3, hot, level);
	if (slow)
		say("  the kernel lowered the RAM %d %% of the time\n", slow * 100 / (looks ? looks : 1));
	if (stop_all && game_job) {
		say(strcmp(game_job, "arithmetic") ? "  FAILED in %s\n" :
		    "  FAILED in %s: that is the CPU itself, not the RAM. Is it undervolted?\n", game_job);
		return 1;
	}
	if (fault) {
		say("  FAILED: the GPU did not finish its work.\n");
		return 3;
	}
	say("  PASSED\n");
	return 0;
}

static int game_test(int mins, long only)
{
	int r = 0;

	if (only != fast_khz) {
		say("%d MHz, full CPU and GPU load\n", OLD_KHZ / 1000);
		r = game(only ? MINUTE * mins : MINUTE, OLD_KHZ);
		if (r)
			say("  That was Samsung's own speed, so it isn't the overclock.\n");
		cool_down(50, 90);
	}
	if (!r && only != OLD_KHZ) {
		say("%ld MHz, full CPU and GPU load\n", fast_khz / 1000);
		r = game(MINUTE * mins, fast_khz);
	}
	return r;
}

/*
 * Memory over sleep and idle. Runs in the background without a wake lock, so the
 * phone does what it always does with the screen off: deep idle, screen-off music,
 * and real sleep once the cable is out.
 */
static double boot_now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_BOOTTIME, &t);
	return t.tv_sec + t.tv_nsec * 1e-9;
}

#define FEW	3		/* more wrong bits than this end the test */

static int sleep_test(int mins, long khz)
{
	double b0, slept = 0, longest = 0, told = 0;
	int naps = 0, checks = 0, slow = 0, r = grab(KEEP_MB);

	if (r)
		return r;
	say("%d MB filled, RAM at %ld MHz whenever the phone is awake.\n", nchunk * 32, khz / 1000);
	r = hold(khz);
	if (r)
		return r;
	sleeping = 1;
	b0 = boot_now();
	for (int pass = 0; nbad <= FEW && boot_now() - b0 < mins * MINUTE; pass++) {
		cell_pat = pass & 3;
		cell_seed++;
		cell_run(0);
		for (int i = 0; i < 6 && nbad <= FEW; i++) {
			double gap = boot_now() - now(), end = now() + 5;
			while (now() < end) {			/* stands still while the phone sleeps */
				usleep(250000);
				double d = boot_now() - now() - gap;
				if (d < 0.5)
					continue;
				naps++;
				slept += d;
				if (d > longest)
					longest = d;
				break;
			}
			usleep(300000);
			if (freq_get("cur_freq") != khz)
				slow++;
#ifdef PROC_HOOKS
			cell_plant(NULL, 0);
#endif
			cell_run(1);
			checks++;
		}
		if (boot_now() - told > 60) {
			told = boot_now();
			say("  %.0f s: slept %d times, %.0f s in all, %d checks, %lu wrong, %d C\n",
			    told - b0, naps, slept, checks, nwrong, hottest());
		}
	}
	say("%.0f s, slept %d times, %.0f s in all, longest %.0f s. %d checks of %d MB, not at full speed at %d of them.\n",
	    boot_now() - b0, naps, slept, longest, checks, nchunk * 32, slow);
	for (int i = 0; i < nbad && i < 8; i++)
		say("  WRONG at %09llx bit %d, was %d\n", (unsigned long long)bad[i].pa, bad[i].bit, bad[i].was);
	if (!naps)
		say("  The phone never slept. Take the cable out and turn the screen off.\n");
	if (nbad == 1)
		say("  All at ONE address. If a second run shows the same address, it is a bad RAM cell, not the speed.\n"
		    "  Everything else was right.\n");
	else
		say(nbad ? "  FAILED: %lu wrong words.\n" : naps ? "  PASSED (%lu wrong)\n" : "  %lu wrong.\n", nwrong);
	return nwrong ? 1 : 0;
}

/* the last lines of the log */
static int report(void)
{
	static char b[6001];
	int f = open(DIR_ "miflab.txt", O_RDONLY);
	off_t size = f < 0 ? 0 : lseek(f, 0, SEEK_END);
	if (size <= 0) {
		say("No log yet: " DIR_ "miflab.txt\n");
		return 1;
	}
	off_t from = size > 6000 ? size - 6000 : 0;
	ssize_t n = pread(f, b, 6000, from);
	close(f);
	if (n <= 0)
		return 1;
	char *p = b;
	b[n] = 0;
	if (from && (p = memchr(b, '\n', n)))
		p++;
	else
		p = b;
	(void)!write(1, p, b + n - p);
	return 0;
}

int main(int argc, char **argv)
{
	for (int i = 2; i < argc; i++) {	/* options come out of the way */
		unsigned uv = 0;
		char *eq = strchr(argv[i], '=');
		if (eq)
			uv = mv_arg(eq + 1);
		if (!strcmp(argv[i], "rl36"))
			opt_rl = 36;
		else if (sscanf(argv[i], "vref%1d=%d", &(int){ 0 }, &(int){ 0 }) == 2 && argv[i][4] < '4')
			opt_vref[argv[i][4] - '0'] = atoi(eq + 1);
		else if (!strncmp(argv[i], "shift=", 6))
			opt_shift = atoi(eq + 1);
		else if (!strncmp(argv[i], "rshift=", 7))
			opt_rshift = atoi(eq + 1);
		else if (!strncmp(argv[i], "ram=", 4))
			opt_ram = uv;
		else if (!strncmp(argv[i], "mv=", 3))
			shot_uv = uv;
		else
			continue;
		memmove(argv + i, argv + i + 1, (argc - i) * sizeof *argv);
		argc--;
		i--;
	}

	if (opt_rl == 36) {
		say("Read latency 36 gives wrong data so far, see rltest. Not with Android running.\n");
		return 2;
	}
	const char *cmd = argc > 1 ? argv[1] : "";
	int is_try = !strcmp(cmd, "try") && argc >= 3, is_climb = !strcmp(cmd, "climb") && argc >= 4;
	int is_proof = !strcmp(cmd, "proof") && argc >= 3, is_sweep = !strcmp(cmd, "sweep") && argc >= 3;
	int is_tune = !strcmp(cmd, "tune") && argc >= 4, is_table = !strcmp(cmd, "table");
	int is_hop = !strcmp(cmd, "hop") && argc >= 3;
	int is_rl = !strcmp(cmd, "rltest"), is_quiet = !strcmp(cmd, "quiet"), is_lines = !strcmp(cmd, "lines");
	int is_latency = !strcmp(cmd, "latency"), is_nudge = !strcmp(cmd, "nudge"), is_vref = !strcmp(cmd, "vref"), is_cells = !strcmp(cmd, "cells") || (!strcmp(cmd, "cell") && argc >= 3), is_hunt = !strcmp(cmd, "hunt"), is_shared = !strcmp(cmd, "shared");
	int is_game = !strcmp(cmd, "game"), is_kernel = is_game || !strcmp(cmd, "kernel"), is_sleep = !strcmp(cmd, "sleep");
	int is_levers = !strcmp(cmd, "levers") && argc >= 4;
	struct result stock;
	int r;

	if (!strcmp(cmd, "stock")) {
		leave();
		say("Stock.\n");
		return 0;
	}
	if (!strcmp(cmd, "untune")) {
		say(unlink(TUNE_FILE) ? "Nothing to forget.\n" : "Back to the delays from start-up.\n");
		return 0;
	}
	if (strcmp(cmd, "base") && !is_try && !is_climb && !is_proof && !is_sweep && !is_tune && !is_table && !is_levers && !is_rl && !is_hop && !is_quiet && !is_lines && !is_latency && !is_nudge && !is_vref && !is_cells && !is_hunt && !is_shared && !is_kernel && !is_sleep && strcmp(cmd, "unnudge") && strcmp(cmd, "report")) {
		say("miflab base | try MHZ [mV] | climb FROM TO [mV] | proof MHZ [mV] | sweep MHZ [MHZ ...] | tune FROM TO [STEP] | table | levers FROM TO | rltest [N] | hop MHZ [mV] [MIN] | quiet [SECONDS] | lines [MHZ] | latency [MHZ ...] | nudge LANE+N ... | unnudge | untune | vref | cells [ROUNDS] | cell ADDRESS [TURNS] | hunt [MINUTES] | shared [MHZ [DELAY]] | kernel [MIN] | game [MIN] [MHZ] | sleep [MIN] [MHZ] | report | stock\n   options: ram=mV shift=7 rshift=3 (one write and one read delay for all lanes) vref2=-2 (channel 2 down two steps)\n");
		return 2;
	}
	if (!strcmp(cmd, "unnudge")) {
		say(rename(TUNE_FILE ".old", TUNE_FILE) ? "Nothing to undo.\n" : "Back to the delays from before.\n");
		return 0;
	}
	if (!strcmp(cmd, "report"))
		return report();
	logfd = open(DIR_ "miflab.txt", O_WRONLY | O_CREAT | O_APPEND | O_SYNC, 0644);
	time_t t = time(NULL);
	char when[32];
	strftime(when, sizeof when, "%F %T", localtime(&t));
	say("== miflab %s, %s\n", cmd, when);

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);
	signal(SIGPIPE, on_signal);	/* cancelled on the PC */
	/* bad memory can hit this program too: still go back to stock */
	signal(SIGSEGV, on_signal);
	signal(SIGBUS, on_signal);
	signal(SIGILL, on_signal);
	signal(SIGABRT, on_signal);
	if (is_sleep) {
		find_cpus();
		baked = 1;
		own_max = freq_get("max_freq");
		own_min = freq_get("min_freq");
		int mins = argc > 2 && atoi(argv[2]) > 0 ? atoi(argv[2]) : 15;
		if (find_fast())
			return 1;
		long khz = argc > 3 && atoi(argv[3]) == 1552 ? OLD_KHZ : fast_khz;
		if (hold(khz) || (usleep(100000), freq_get("cur_freq")) != khz) {
			say("This kernel does not run the RAM at %ld MHz.\n", khz / 1000);
			leave();
			return 1;
		}
		say("Goes on in the background for %d minutes. Take the cable out, turn the screen off.\n"
		    "Then plug it in again and run: miflab report\n", mins);
		fflush(stdout);
#ifndef PROC_HOOKS
		if (fork())
			_exit(0);
		setsid();
		signal(SIGHUP, SIG_IGN);
		signal(SIGPIPE, SIG_IGN);
		int null = open("/dev/null", O_RDWR);
		for (int i = 0; i < 3; i++)
			dup2(null, i);
#endif
		r = sleep_test(mins, khz);
		if (r < 0)
			say("  Stopped: %s\n", strerror(-r));
		leave();
		return r ? 1 : 0;
	}
	put("/sys/power/wake_lock", "miflab");
	find_cpus();
	baked = is_kernel;
	if (is_vref) {
		r = bring_module();
		if (!r)
			r = show_vref();
		leave();
		return r ? 1 : 0;
	}
	if (is_nudge)
		return nudge(argc - 2, argv + 2) ? 1 : 0;
	if ((is_lines || is_sweep || is_tune || is_table || is_levers || is_rl) && !getenv("MIFLAB_STOP_TESTS")) {
		say("Blocked: this test goes past the point where data turns wrong, and that froze the phone.\n");
		return 2;
	}
	if (is_quiet) {
		say("The screen goes off now. Leave the phone alone until this is done.\n");
		r = bring_module();
		if (!r)
			r = quiet(argc > 2 && atoi(argv[2]) > 0 ? atoi(argv[2]) : 60);
		leave();
		(void)!system("input keyevent 224 >/dev/null 2>&1");
		return r ? 1 : 0;
	}
	if (is_sweep || is_tune || is_table || is_levers || is_rl || is_lines || is_latency || is_shared) {
		say("Turn the screen off with the power button and leave the phone alone for some minutes.\n");
		r = take_over();
		if (!r && !(r = wait_dark()))
			r = is_shared ? shared(argc > 2 ? atoi(argv[2]) : 1872, argc > 3 ? atoi(argv[3]) : 7) :
			    is_latency ? latency(argc - 2, argv + 2) : is_lines ? lines(argc > 2 ? atoi(argv[2]) : 1920) : is_rl ? rltest(argc > 2 ? atoi(argv[2]) : 0) : is_levers ? levers(atoi(argv[2]), atoi(argv[3])) :
			    is_table ? kernel_table() : is_tune ? tune(atoi(argv[2]) > 1552 ? atoi(argv[2]) : 1568, atoi(argv[3]),
					   argc > 4 && atoi(argv[4]) >= 4 ? atoi(argv[4]) : 32) :
				      sweep(argc - 2, argv + 2);
		if (r)
			say("  Stopped: %s (%d)\n", r == -EILSEQ ? "wrong data at stock speed" :
			    r == -EHOSTDOWN ? "the screen is on" :
			    r == -EBUSY ? "something else keeps using the RAM" :
			    r == -EREMOTEIO ? "something else used the RAM during a test. Turn the phone fully off for a minute" : strerror(-r), r);
		leave();
		(void)!system("input keyevent 224 >/dev/null 2>&1");
		say("Back at stock.\n");
		return r ? 1 : 0;
	}
	load_tune();
	if (!is_hunt && !is_game)
		cap_cpu();
	if (is_hunt) {
		r = hunt(argc > 2 && atoi(argv[2]) > 0 ? atoi(argv[2]) : 6);
		if (r)
			say("  Stopped: %s\n", strerror(-r));
		say("Back at stock.\n");
		return r ? 1 : 0;
	}
	if (is_cells) {
		r = take_over();
		if (!r && !strcmp(cmd, "cell"))
			r = one_cell(strtoull(argv[2], NULL, 16), argc > 3 && atoi(argv[3]) > 0 ? atoi(argv[3]) : 5);
		else if (!r)
			r = cells(argc > 2 && atoi(argv[2]) > 0 ? atoi(argv[2]) : 8);
		if (r)
			say("  Stopped: %s\n", strerror(-r));
		leave();
		say("Back at stock.\n");
		return r ? 1 : 0;
	}
	gpu_find();
	r = prepare();
	if (is_kernel) {
		if (!r && is_game)
			r = game_test(argc > 2 && atoi(argv[2]) > 0 ? atoi(argv[2]) : 5, argc > 3 ? atol(argv[3]) * 1000 : 0);
		else if (!r)
			r = kernel_test(argc > 2 && atoi(argv[2]) > 0 ? atoi(argv[2]) : 5);
		leave();
		say("The kernel's own limits are back.\n");
		return r ? 1 : 0;
	}
	if (!r && is_proof) {
		r = proof(atoi(argv[2]), argc > 3 ? mv_arg(argv[3]) : 837500);
	} else if (!r) {
		say("Stock 1552 MHz\n");
		r = measure(&stock, is_climb || is_try ? 5 : 20, 0);
		show(&stock, NULL);
		if (r == 2)
			say("  The phone did not stay at 1552 MHz, so this doesn't count.\n");
		if (r == 3)
			say("  The GPU did not finish its work.\n");
	}
	if (!r && is_try)
		r = step(atoi(argv[2]), argc > 3 ? mv_arg(argv[3]) : 837500, 60, &stock);
	if (!r && is_hop) {
		int mins = argc > 4 ? atoi(argv[4]) : 5;
		cool_down(COOL, 120);
		say("Switching at stock first, for comparison\n");
		hopping = 1;
		r = measure(&stock, 60, 0);
		show(&stock, NULL);
		if (r)
			say("  FAILED at stock already (%d), so it is not the overclock.\n", r);
		if (!r) {
			unsigned uv = argc > 3 ? mv_arg(argv[3]) : 900000;
			hopping = 0;
			say("Without switching first\n");
			r = step(atoi(argv[2]), uv, 30, &stock);
			hopping = 1;
			if (!r) {
				say("Now switching\n");
				r = step(atoi(argv[2]), uv, 60 * (mins < 1 ? 1 : mins), &stock);
			}
		}
	}
	if (!r && is_climb)
		for (int f = atoi(argv[2]); f <= atoi(argv[3]) && !r; f += 16)
			r = step(f, argc > 4 ? mv_arg(argv[4]) : 837500, 20, &stock);
	leave();
	say("Back at stock.\n");
	return r ? 1 : 0;
}
