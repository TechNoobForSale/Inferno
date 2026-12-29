# Findings

All results come from one SM-G928F (Samsung LPDDR4, 8 Gb dies, voltage group 8) in December 2026. Speeds are RAM clocks;
the data rate is twice that. "GB checked" is data written by the GPU, read back and compared.

This page is the short version. The long one, with every test in order, all wrong bits, the dead ends and the original output of the
phone, is the [test log](../research/test-log.md). Registers, timings and trained delays are in
[ram-interface.md](../research/ram-interface.md).

## 1. The kernel owns the RAM speed

On newer Exynos chips and on Snapdragon, firmware switches the RAM clock. On the Exynos 7420 the kernel does it alone, in
`exynos7_devfreq_mif_set_freq()`: it moves the RAM to a second PLL, sets the RAM's own PLL to the new rate, loads the
timings of the memory controller (DREX), its signal interface (PHY) and the RAM chips, and switches back. So a kernel
patch is enough. The signed bootloader stays untouched, and a bad kernel is undone by flashing another one.

The bootloader does matter in one way: it trains the signal delays once per start, at 1552 MHz. The kernel can't repeat
that training, because it runs from the same RAM.

## 2. The clock is real

A devfreq table can claim any number, so every step was checked in ways that don't use the reported value:

- The PLL registers were read back, with the lock bit.
- A delay line in the PHY measures the clock period. At 1600 MHz it was 3.1 % (±0.1) shorter than at 1552, as it should be.
- Copy bandwidth and latency follow the clock, in line with Samsung's own 1264, 1464 and 1552 MHz steps.

## 3. What limited the speed: late delays, not voltage

With Samsung's delays, more controller voltage bought very little:

| Controller voltage | Highest clean step | First failure |
|---:|---:|---|
| 837.5 mV | 1600 MHz | not reached |
| 862.5 mV | 1776 MHz | 1792 MHz, 1 bit in 218 GB |
| 900 mV | 1792 MHz (988 GB) | 1808 MHz, 1 bit in 151 GB |

Both wrong bits sat in the same byte of a 64-byte line. That pointed at signal timing. The write delays are counted in
steps of a delay line, and the bootloader centred them for 1552 MHz. At 1808 MHz every lane was 5 to 6 steps too early.

| Speed | Write offset that centres a lane | Read offset |
|---:|---:|---:|
| 1744 MHz | +3 to +5 | +2 to +5 |
| 1808 MHz | +5 to +6 | +2 to +5 |
| 1872 MHz | +5 to +8 | +2 to +4 |
| 1904 MHz | +7 to +8 | +2 to +5 |
| 1936 MHz | +7 to +10 | +2 to +5 |

That is about one write step per 47 MHz above 1552. With centred lanes, 1808 to 1920 MHz passed at 900 mV, 330 GB each.

**One value for all lanes is enough at 1872 MHz:** +7 for writing and +3 for reading, within 2 steps of every lane's own
best value. The kernel uses one number for writing and one for reading (+5 and +3 at 1792 MHz), so it needs no tuning per phone. They live in the PHY registers `OFFSETW`
(+0x30) and `OFFSETR` (+0x20), one byte per lane. The offset field in Samsung's speed table (`PHY_DVFS_CON0`) does
nothing on this phone.

## 4. The delays must change at the right moment

The first switching test at 1856 MHz failed after 100 round trips although the speed was clean when held. The delays went
back to stock just before the switch down, so the RAM ran at full speed with stock delays for a moment. Changed while the
RAM runs from the second PLL, 83,750 round trips were clean. In the kernel this is the second call of
`exynos7_devfreq_mif_preset()`, after `clk_set_rate(mif_pll)` and before `clk_set_parent()`.

## 5. Results per speed

| Speed | Results with centred lanes, 900 mV unless noted |
|---:|---|
| 1792 | 988 GB clean with Samsung's delays. **3DMark Slingshot Extreme Unlimited passed**, and it is stable in daily use so far (section 9). The release speed |
| 1808, 1824, 1840 | 328 GB clean each. Never tried in 3DMark |
| 1856 | 331 and 503 GB clean. **3DMark ran through once and froze the phone the second time** (section 9) |
| 1872 | Always clean in memory tests: 331, 337, 496 and 503 GB with the module, 990 GB with the first finished kernel, which gave it 1000 mV by mistake. **Crashed twice in 3DMark** (section 9) |
| 1888 | 331 and 337 GB clean |
| 1904 | 332, 340 and 335 GB clean, failed once after 67 GB with the RAM supply raised to 1150 mV |
| 1920 | 332, 335 and 340 GB (950 mV) clean, failed once after 9 GB |
| 1936 | Always failed: after 23 and 196 GB at 900 mV, after 300 GB at 950 mV |

The limit moves a little from start to start, probably because the bootloader trains slightly differently each time.
**The amounts of data are memory tests, and those are not enough.** 1792 MHz is the only speed above 1552 MHz that
has been in 3DMark and has not failed there, which is why it is the release speed.

Switching at 1856 MHz: 83,750 round trips to lower speeds without wrong data. At 1872 MHz: 83,600 round trips to lower speeds with each lane's own delays, 55,900 with the shared delays, and
58,009 with the finished kernel's own code. No wrong data in any of them.

Up to 1600 MHz is inside the LPDDR4 specification for this read latency. 1792 MHz is an overclock of the RAM chips.

The PLL can do any multiple of 4 MHz. The 16 MHz steps in this table are only the grid of the tests.

## 6. What didn't help above 1920 MHz

- **Controller voltage, 950 mV:** 1936 MHz lasted 300 GB instead of 23 to 196 GB, then failed.
- **RAM voltage, 1150 instead of 1100 mV:** worse if anything. 1936 MHz failed after 9 GB, and 1904 MHz,
  clean before and after, failed after 67 GB. The supply is
  BUCK7 of the S2MPS15 power chip, which the phone's device tree leaves out. It read exactly 1100 mV.
- **Write reference of the RAM chips (MR14), 3 steps lower on channel 2:** 1936 MHz failed after 333 GB on the same line
  (DQ15), but with a 0 read as 1 instead of a 1 read as 0. The signal on that line simply has no room left.
- **Shifting single lanes by hand:** 1936 MHz still failed.

The weak spot is **writing on channel 2, data lines 8 to 15**, measured at 1920 MHz as steps until the first wrong bit:

| Lane | Down | Up |
|---|---:|---:|
| Channel 2, lines 8 to 15 | 5 to 7 | 7 to 8 |
| All others | 9 to 13 | 7 to 13 |

The errors above 1900 MHz were on lines 10, 13 and 15, the ones with only 5 steps down. Whether that is this phone or the
board layout of every S6 edge+ is unknown.

## 7. Two limits in Samsung's kernel

- **GPU:** from 700 MHz GPU clock, the RAM was held at 1464 MHz (`GPU_PMQOS_MIF_MAX_CLOCK`). Under heavy graphics load the
  phone never used its full RAM speed.
- **Heat:** the RAM chips report a level from 0 to 7. At level 4, which they reached at about 64 °C, they ask for twice the
  refresh. Samsung gave them that and also capped the speed at 1464 MHz. In Inferno 1.0 the cap starts at level 5,
  since 26 December at level 6. The refresh rates are unchanged.

## 8. Sleep

The bootloader wakes the RAM with its own 1552 MHz values. The kernel therefore limits the speed to 1552 MHz before it
sleeps and gives the owner's limit back after waking. That path passes in the emulator. On the phone, a measured run
across real sleep is still missing.

## 9. Three failures in 3DMark, and a voltage nobody asked for

The first finished kernel passed 990 GB of memory tests at 1872 MHz and 58,009 switches. Then 3DMark Slingshot Unlimited
brought the phone down:

| Kernel | 3DMark | What happened |
|---|---|---|
| 1872 MHz, 1000 mV | 0 of 2 runs passed | Kernel panic, a pointer had lost one byte. Then a restart without any message, 30 seconds into graphics test 1 |
| 1856 MHz, 900 mV | 1 of 2 runs passed | Froze in graphics test 2 |
| 1792 MHz, 900 mV | Passed, in the heavier Extreme version | 434 seconds at 1792 MHz, no drop to a lower speed because of heat |
| 1552 MHz, Samsung's limits lifted | 1 of 1 run passed | |

- **Heat wasn't it.** The bootloader read 59, 57 and 52 °C right after the three restarts.
- **The memory test missed it** because its GPU load only moves data. A game also keeps the shaders busy, which draws much more.
- **The voltage was wrong.** Reading the regulator back showed 1000 mV at 1872 MHz instead of 900. The kernel's voltage table
  gives an unknown speed the highest voltage of the domain. All tuning had been done at 900 mV.

The next kernel ran 1856 MHz at 900 mV, as tuned. The kernel's own count (`time_in_state_raw`) shows that the RAM really
was at 1856 MHz in the run that passed. The freeze came one run later, so the wrong voltage was not the whole story.

**The cause is not known.** One thing was never separated from it: the test phone runs an undervolt, 100 mV less on all CPU
cores and 37.5 mV less on the GPU. It was stable for a long time, but with the RAM held at 1464 MHz in games. Faster RAM lets the
CPU and GPU work harder. The missing test is 3DMark with their normal voltages, see [open ends](open-ends.md).

**Don't trust a memory test alone.** About 3.5 TB of clean data at 1856 and 1872 MHz said nothing about this.

A practical note: after a crash that needs a forced restart, `/proc/last_kmsg` doesn't show the end. It holds the first 512 KB of
a 2 MB ring, and the bootloader starts at its beginning again.

### What the lifted limits bring at 1552 MHz

Slingshot Unlimited, single runs: graphics test 1 went from 13.2 to 14.26 fps (+8 %). Test 2 depends on the shaders and
stayed the same (6.56 and 6.65 fps). In Slingshot Extreme, which renders at a higher resolution, 1792 MHz brought no significant
gain: the shaders are the limit there.

## 10. Voltage apps show wrong RAM voltages after the update

hKtweaks keeps a copy of the stock voltages, line by line, and only renews it when the kernel's version text changes. With the
old copy it showed 737.5 mV for 1856 MHz and 700 mV for 1552, while the kernel really used 900 and 837.5. These numbers
are the lowest positions of its sliders. The kernel therefore calls itself `3.10.61-Insomniac Inferno` now, so the copy
is renewed. The true values are in `/sys/class/devfreq/exynos7-devfreq-mif/volt_table`. **Don't restore a RAM voltage
profile that was saved with another kernel.**

## 11. The bad RAM cell of the test phone

Now and then a test failed at Samsung's own 1552 MHz, always by one bit: bit 4 at page offset `0x72a`, a 1 read as 0. For
a while this looked like a leftover of failed overclocks, then like Samsung's slow refresh. Both were wrong. The physical
address was caught twice, in different sessions and with different kernels:

| When | Test | Address |
|---|---|---|
| 21:16 | `miflab cells`, 1552 MHz | `0x859e172a` bit 4 |
| 22:32 | `miflab sleep`, 1872 MHz, 6 seconds in | `0x859e172a` bit 4 |

The same address twice means one bad RAM cell. It has nothing to do with the overclock. It failed with slow and with normal
refresh, and it behaved for 10 minutes while it was watched on purpose. That fits a known DRAM fault, a cell whose
[retention time changes at random](https://arxiv.org/pdf/2306.16037), but the trigger is not proven. The owner leaves it
as it is.

**If a test on your phone fails with a single bit:** run it again. The same address both times is a bad cell, not the
speed. `miflab cells` prints addresses, and `miflab base` tests the stock speed. `pack.sh --block ADDRESS` can build a zip that keeps
Android off that 4 KB page. It has not been tried on a phone.

## 12. Accidents worth knowing about

- **Stopped-phone tests can crash the phone.** To measure delays, all CPUs stop while the RAM runs on doubtful timing. The
  sound chip kept reading the RAM after the lock sound. One such test ended in a loud crackle and a power-off.
- **Going far past the limit freezes the phone**, even with the CPUs stopped. The per-line test went 6 steps past the first
  error and froze at channel 3.
- **2032 MHz froze the phone** in a short test at raised voltages. 2000 MHz survived a 110 MB test, which says nothing
  about daily use.

After any crash, turn the phone fully off for a minute before the next test.

## 13. What limits reads and writes: the crossbar

Section 5 left open why reads and writes gain so little from faster RAM. The crossbar CCORE sits between CPU, GPU and RAM, and the RAM driver gives it 532 MHz at 1552 MHz RAM and at every speed that we added. The CPU and the GPU read and
write in step with it: 12 % less crossbar is 11 to 12 % less speed, 25.6 % more brings 13 to 24 %. Only copies need both, the crossbar and the RAM. 668 MHz crashes 3DMark, 632 MHz passes and is in Kernel Zero 3.0.0. How it works, who shares
the clock, and all runs: [lab/bus/README.md](../lab/bus/README.md).
