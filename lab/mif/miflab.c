/*
 * miflab - RAM speed lab for the Exynos 7420, front end of inferno_mif.ko
 *
 * SPDX-License-Identifier: GPL-2.0
 *
 *   miflab base                 measure stock 1552 MHz, change nothing
 *   miflab try MHZ [mV]         stock, then one step, compared
 *   miflab climb FROM TO [mV]   16 MHz at a time, stops at the first problem
 *   miflab stock                back to stock now
 *
 * Every run ends at stock. Results are added to /data/local/tmp/miflab.txt and
 * reach the flash before each step starts, so a crash still leaves the log.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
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
#include <time.h>
#include <unistd.h>
#include <arm_neon.h>

#define DIR_	"/data/local/tmp/"
#define PROC	"/proc/inferno_mif"
#define MB	(1024 * 1024)
#define MAXT	8
#define BW_MB	48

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

static int proc_read(char *b, int size)
{
	int f = open(PROC, O_RDONLY), n = 0, r;
	if (f < 0)
		return -errno;
	while ((r = read(f, b + n, size - 1 - n)) > 0)
		n += r;
	b[n] = 0;
	close(f);
	return n;
}

static int load_module(void)
{
	if (!access(PROC, F_OK))
		return 0;
	int f = open(DIR_ "inferno_mif.ko", O_RDONLY | O_CLOEXEC);
	if (f < 0)
		return -errno;
	int r = syscall(SYS_finit_module, f, "", 0) ? -errno : 0;
	close(f);
	return r;
}
#endif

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

static void leave(void)
{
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
static volatile int stop_all;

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

/* ---- error test ------------------------------------------------------- */
struct errs {
	int id;
	double end;
	uint64_t bytes, bad;
	uint64_t off, want, got;
};

static inline uint64_t mix(uint64_t x)
{
	x ^= x >> 29;
	x *= 0xbf58476d1ce4e5b9ULL;
	return x ^ x >> 32;
}

static void *err_thread(void *p)
{
	struct errs *e = p;
	uint64_t *m = (uint64_t *)buf[e->id];
	size_t n = buf_size / 8;
	uint64_t seed = mix(0x9e3779b97f4a7c15ULL * (e->id + 1) + (uint64_t)(now() * 1e6));

	pin(e->id);
	for (int pass = 0; !stop_all && now() < e->end; pass++) {
		/* pass kinds: noise, its inverse, all lines toggling, walking bit */
		int kind = pass & 3;
		if (kind == 0)
			seed = mix(seed + 0x9e3779b97f4a7c15ULL);
#define WANT(i) (kind == 0 ? (seed + (i)) * 0x9e3779b97f4a7c15ULL : \
		 kind == 1 ? ~((seed + (i)) * 0x9e3779b97f4a7c15ULL) : \
		 kind == 2 ? ((i) & 1 ? ~0ULL : 0) ^ ((i) >> 9 & 1 ? 0x5555555555555555ULL : 0) : \
			     1ULL << (((i) + seed) & 63))
		for (size_t i = 0; i < n; i++)
			m[i] = WANT(i);
		__asm__ volatile("" : : "r"(m) : "memory");
		for (size_t b = 0; b < n && !stop_all; b += 512) {
			uint64_t d = 0;
			for (size_t i = b; i < b + 512; i++)
				d |= m[i] ^ WANT(i);
			if (!d)
				continue;
			for (size_t i = b; i < b + 512; i++) {
				uint64_t g = m[i];
				if (g != WANT(i) && !e->bad++) {
					e->off = i * 8;
					e->want = WANT(i);
					e->got = g;
				}
			}
			if (!e->bad)
				e->bad = 1;	/* wrong once, right when read again */
			stop_all = 1;
		}
		e->bytes += buf_size * 2;
	}
	return NULL;
}

/* ---- bandwidth and latency -------------------------------------------- */
struct bw {
	int id, kind;
	pthread_barrier_t *bar;
	double secs, rate;
	uint64_t sink;
};

static void *bw_thread(void *p)
{
	struct bw *w = p;
	size_t size = (size_t)BW_MB * MB;
	char *b = buf[w->id];
	uint64x2_t s = vdupq_n_u64(0), v = vdupq_n_u64(w->id);
	uint64_t done = 0;

	pin(w->id);
	pthread_barrier_wait(w->bar);
	double t0 = now(), t;
	do {
		if (w->kind == 0) {
			for (size_t i = 0; i < size; i += 64) {
				const uint64_t *q = (void *)(b + i);
				s = veorq_u64(s, vorrq_u64(vorrq_u64(vld1q_u64(q), vld1q_u64(q + 2)),
							   vorrq_u64(vld1q_u64(q + 4), vld1q_u64(q + 6))));
			}
			done += size;
		} else if (w->kind == 1) {
			for (size_t i = 0; i < size; i += 64) {
				uint64_t *q = (void *)(b + i);
				vst1q_u64(q, v); vst1q_u64(q + 2, v);
				vst1q_u64(q + 4, v); vst1q_u64(q + 6, v);
			}
			done += size;
		} else {
			memcpy(b, b + size / 2, size / 2);
			done += size;	/* half read, half written */
		}
		__asm__ volatile("" : : "r"(b) : "memory");
		t = now();
	} while (t - t0 < w->secs);
	w->rate = done / (t - t0);
	w->sink = vgetq_lane_u64(s, 0);
	return NULL;
}

static double bandwidth(int kind, char *live, int live_size)
{
	double best = 0;
	for (int r = 0; r < 3; r++) {
		pthread_t th[4];
		struct bw w[4];
		pthread_barrier_t bar;
		double sum = 0;
		pthread_barrier_init(&bar, NULL, nbig);
		for (int i = 0; i < nbig; i++) {
			w[i] = (struct bw){ .id = i, .kind = kind, .bar = &bar, .secs = 0.7 };
			pthread_create(&th[i], NULL, bw_thread, &w[i]);
		}
		if (live && r == 1) {
			usleep(200000);
			proc_read(live, live_size);
		}
		for (int i = 0; i < nbig; i++) {
			pthread_join(th[i], NULL);
			sum += w[i].rate;
		}
		pthread_barrier_destroy(&bar);
		if (sum > best)
			best = sum;
	}
	return best / 1e9;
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
	int hot, batt, left;
};

static int hottest(void)
{
	glob_t g;
	long max = -1;
	if (!glob("/sys/class/thermal/thermal_zone*/temp", 0, NULL, &g))
		for (size_t i = 0; i < g.gl_pathc; i++) {
			long v = get_num(g.gl_pathv[i]);
			if (v >= 1000)
				v /= 1000;
			if (v > max && v < 150)
				max = v;
		}
	globfree(&g);
	return max;
}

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

static int measure(struct result *r, int secs, int step)
{
	char live[4096] = "", end[4096] = "";
	pthread_t th[MAXT];
	struct errs e[MAXT];
	int hot;

	memset(r, 0, sizeof *r);
	r->rd = bandwidth(0, live, sizeof live);
	r->wr = bandwidth(1, NULL, 0);
	r->cp = bandwidth(2, NULL, 0);
	pthread_create(&th[0], NULL, lat_thread, &r->ns);
	pthread_join(th[0], NULL);
	parse(live, r);
	r->hot = hottest();

	stop_all = 0;
	for (int i = 0; i < ncpu; i++) {
		e[i] = (struct errs){ .id = i, .end = now() + secs };
		pthread_create(&th[i], NULL, err_thread, &e[i]);
	}
	for (double t = now() + secs; now() < t && !stop_all; usleep(200000))
		if ((hot = hottest()) > r->hot)
			r->hot = hot;
	if (stop_all)
		proc_write("stock");	/* first thing after a wrong bit */
	for (int i = 0; i < ncpu; i++) {
		pthread_join(th[i], NULL);
		r->gb += e[i].bytes / 1e9;
		r->bad += e[i].bad;
		if (e[i].bad)
			say("  WRONG DATA core %d offset %llx wanted %016llx got %016llx (%llu words)\n",
			    cpu_order[i], (unsigned long long)e[i].off, (unsigned long long)e[i].want,
			    (unsigned long long)e[i].got, (unsigned long long)e[i].bad);
	}
	proc_read(end, sizeof end);
	r->left = step ? !strstr(end, "running=1") && !r->bad : !strstr(end, "devfreq_khz=1552000");
	r->batt = get_num("/sys/class/power_supply/battery/temp");
	if (logfd >= 0) {
		(void)!write(logfd, live, strlen(live));
		(void)!write(logfd, end, strlen(end));
	}
	return r->bad ? 1 : r->left ? 2 : 0;
}

static void show(const struct result *r, const struct result *s)
{
	say("  PLL %.0f MHz, counted %.1f MHz (DDR %.0f), VDD_MIF %.2f mV\n",
	    r->pll, r->counted, r->counted * 2, r->mv);
	if (s)
		say("  read %.2f (%+.1f%%)  write %.2f (%+.1f%%)  copy %.2f GB/s (%+.1f%%)  latency %.1f ns (%+.1f%%)\n",
		    r->rd, (r->rd / s->rd - 1) * 100, r->wr, (r->wr / s->wr - 1) * 100,
		    r->cp, (r->cp / s->cp - 1) * 100, r->ns, (r->ns / s->ns - 1) * 100);
	else
		say("  read %.2f  write %.2f  copy %.2f GB/s  latency %.1f ns\n", r->rd, r->wr, r->cp, r->ns);
	say("  %llu wrong in %.0f GB, hottest sensor %d C, battery %.1f C\n",
	    (unsigned long long)r->bad, r->gb, r->hot, r->batt / 10.0);
}

/* ---- commands --------------------------------------------------------- */
static int prepare(void)
{
	int r = load_module();
	if (r) {
		say("The module did not load: %s (code %d)\n", strerror(-r), -r);
		return r;
	}
	r = proc_write("hold");
	if (r) {
		say("The phone will not hold 1552 MHz (%s). Let it cool, and check that no app "
		    "limits the RAM (MIF) speed.\n", strerror(-r));
		return r;
	}
	long avail = 0;
	char line[128];
	FILE *f = fopen("/proc/meminfo", "r");
	if (f) {
		while (fgets(line, sizeof line, f))
			if (sscanf(line, "MemAvailable: %ld", &avail) == 1 || sscanf(line, "MemFree: %ld", &avail) == 1)
				if (!strncmp(line, "MemAvail", 8))
					break;
		fclose(f);
	}
	buf_size = (size_t)avail / 2 / 1024 / ncpu * MB;
	if (buf_size > (size_t)64 * MB)
		buf_size = (size_t)64 * MB;
	if (buf_size < (size_t)BW_MB * MB)
		buf_size = (size_t)BW_MB * MB;
	for (int i = 0; i < ncpu; i++) {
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

	say("%u MHz at %.2f mV\n", mhz, uv / 1000.0);
	sync();
	snprintf(cmd, sizeof cmd, "set %u %u", mhz, uv);
	int e = proc_write(cmd);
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
		say("  FAILED: the memory returned wrong data. Restart the phone before using it.\n");
	else if (e == 2)
		say("  The kernel left this step by itself (heat or a limit), so it doesn't count.\n");
	else
		say("  PASSED\n");
	return e;
}

static unsigned mv_arg(const char *a)
{
	return (unsigned)(ceil(atof(a) * 1000 / 6250 - 1e-6) * 6250);
}

int main(int argc, char **argv)
{
	const char *cmd = argc > 1 ? argv[1] : "";
	int is_try = !strcmp(cmd, "try") && argc >= 3, is_climb = !strcmp(cmd, "climb") && argc >= 4;
	struct result stock;
	int r;

	if (!strcmp(cmd, "stock")) {
		leave();
		say("Stock.\n");
		return 0;
	}
	if (strcmp(cmd, "base") && !is_try && !is_climb) {
		say("miflab base | try MHZ [mV] | climb FROM TO [mV] | stock\n");
		return 2;
	}
	logfd = open(DIR_ "miflab.txt", O_WRONLY | O_CREAT | O_APPEND | O_SYNC, 0644);
	time_t t = time(NULL);
	char when[32];
	strftime(when, sizeof when, "%F %T", localtime(&t));
	say("== miflab %s, %s\n", cmd, when);

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);
	/* bad memory can hit this program too: still go back to stock */
	signal(SIGSEGV, on_signal);
	signal(SIGBUS, on_signal);
	signal(SIGILL, on_signal);
	signal(SIGABRT, on_signal);
	put("/sys/power/wake_lock", "miflab");
	find_cpus();
	r = prepare();
	if (!r) {
		say("Stock 1552 MHz\n");
		r = measure(&stock, is_climb || is_try ? 5 : 20, 0);
		show(&stock, NULL);
		if (r == 2)
			say("  The phone did not stay at 1552 MHz, so this doesn't count.\n");
	}
	if (!r && is_try)
		r = step(atoi(argv[2]), argc > 3 ? mv_arg(argv[3]) : 837500, 60, &stock);
	if (!r && is_climb)
		for (int f = atoi(argv[2]); f <= atoi(argv[3]) && !r; f += 16)
			r = step(f, argc > 4 ? mv_arg(argv[4]) : 837500, 20, &stock);
	leave();
	say("Back at stock.\n");
	return r ? 1 : 0;
}
