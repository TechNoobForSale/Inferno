# Test log

Every test in the order it ran, what it showed, and what we made of it at the time, wrong conclusions included. The short version is
[docs/findings.md](../docs/findings.md).

- One phone: SM-G928F, Samsung LPDDR4 with 8 Gb dies, 4 GB, MIF voltage group 8, SmokkieROM V4, Android 7.0.
- Times are CET. Almost everything happened on 25 December 2026.
- The original output is in [logs/](logs/): [the lab runs](logs/2026-12-25-lab.txt), [the finished kernels](logs/2026-12-25-kernel.txt)
  and [all 77 held speeds as a table](logs/steps.csv).
- In total, about 20 TB went through the RAM in held-speed tests and were compared.

| Section | |
|---|---|
| [1](#1-20-to-24-december-reading-before-touching) | Before the first test |
| [2](#2-1655-can-we-read-the-real-clock) to [4](#4-1810-to-1826-climbing-on-voltage-until-1808-mhz) | First steps, proof, climbing with voltage |
| [5](#5-1834-to-1910-the-delays) | The discovery that mattered: the delays |
| [6](#6-1910-to-2146-the-wall-at-1936-mhz) | Everything tried against the wall at 1936 MHz |
| [7](#7-2000-to-2211-switching-between-speeds) | Switching |
| [8](#8-1943-to-2251-the-errors-at-stock-speed) | The bad RAM cell |
| [9](#9-2217-to-2320-the-first-finished-kernel) to [11](#11-26-december-1792-mhz) | The finished kernels and 3DMark |
| [12](#12-every-held-speed), [13](#13-every-wrong-bit) | All speeds, all wrong bits |
| [14](#14-what-we-got-wrong) | What we got wrong |
| [15](#15-practical-lessons) | Practical lessons |

## 1. 20 to 24 December: reading before touching

- **20 December:** map of the GPU772 kernel against Samsung's source ([gpu772-map.md](gpu772-map.md)). Main result: a request
  above 1552 MHz is silently rounded down to 1552 by the PLL table. A kernel that only relabels its devfreq table would show a fake speed.
- **24 December:** analysis of who controls what ([mif-headroom.md](mif-headroom.md)). The kernel changes the RAM speed by itself, without
  firmware. The timing row has to be recomputed for each speed, because Samsung rounds to the nanosecond. 1600 MHz was called "the last step
  inside the specification". The owner's answer was that a rating is not a wall, so the plan was to go on until something fails.
- **Loading modules:** the kernel refuses modules that Samsung didn't sign (TIMA lkmauth, compiled into `load_module()`). One changed
  instruction gets past it. That needed one flash, everything after it ran from modules until the finished kernel.

## 2. 16:55: can we read the real clock?

A module that only reads (`probe/`). The phone was idle at 635 MHz and the registers said exactly that: PLL with P=6, M=635, S=1, locked,
which is 1270 MHz or twice the RAM clock. The timings on all four channels were Samsung's row for 635 MHz.

**Learned:** modules run (Samsung's RKP doesn't stop them), and the clock can be read back independently of what the kernel claims.

## 3. 17:24 to 18:05: the first steps, and are they real?

| Time | Test | Result |
|---|---|---|
| 17:24 | `base` | The module refused to load (code 205, one of its own checks) |
| 17:28 | `base` | Load from the CPU cores only: **96 °C**, the kernel lowered the RAM, only 7 GB/s. Useless as a load |
| 17:37 | `climb` | Load moved to the GPU, the owner's idea. The GPU didn't finish its work |
| 17:46 | `climb 1568 1600` | GPU load works, 48 to 59 °C. **1568, 1584 and 1600 MHz clean at stock voltage** |

Then the owner asked the right question: is the RAM really faster, or only the number?

- **18:00, first proof attempt.** The LPDDR4 chips have an oscillator that they count themselves (MR18/MR19). It never changed, 4112 at
  every speed, even at Samsung's own 1264 MHz. So it proves nothing. Dropped.
- **18:05, second attempt.** The interface measures one clock period in steps of a delay line:

  | Speed | Voltage | Steps per clock |
  |---:|---:|---:|
  | 1264 MHz | 768.75 mV | 104.33 |
  | 1464 MHz | 800 mV | 95.05 |
  | 1552 MHz | 837.5 mV | 94.78 |
  | 1600 MHz | 837.5 mV | 91.88 |

  1552 and 1600 had the same voltage, so they can be compared: 3.1 % (±0.1) fewer steps for a clock that should be 3.1 % faster.
- **Copy speed** at Samsung's own steps, for scale: 1264 MHz −17.9 %, 1464 MHz −5.8 %, 1600 MHz +2.6 %, with clocks of −18.6, −5.7 and
  +3.1 %. So copying follows the clock almost one to one, while reading and writing hardly move. From here on only the copy speed counted as a
  measure.

## 4. 18:10 to 18:26: climbing on voltage, until 1808 MHz

At 862.5 mV, 1616 to 1728 MHz passed one after the other, 320 GB each. Copying rose from +1.7 to +7.8 %.

**18:14, Samsung's heat rule.** 1744 MHz was clean, but the RAM reached heat level 4 with the hottest sensor at 64 °C, and the kernel
pulled it down to 1464 MHz. From then on the module moved that limit to level 5 while testing. This became one of the two lifted limits.

| Time | Speed and voltage | Result |
|---|---|---|
| 18:21 | 1744, 1760, 1776 MHz, 862.5 mV | Clean |
| 18:21 | 1792 MHz, 862.5 mV | 1 wrong bit in 218 GB |
| 18:26 | 1792 MHz, 900 mV | Clean, 988 GB |
| 18:26 | 1808 MHz, 900 mV | 1 wrong bit in 151 GB |

37.5 mV more had bought a single step. Both wrong bits were a 0 read as 1, in byte 7 of a 64-byte line. Random noise from a weak supply
doesn't pick the same byte twice, so timing became the suspect.

## 5. 18:34 to 19:10: the delays

1. **18:34, reading.** A second module (`lab/phy/`) printed the interface's registers. The write delays sit exactly in the middle of their
   windows, 33 to 42 steps wide, and they were trained at 1552 MHz. The offset registers were all 0.
2. **First attempt to move them.** Stopping all CPUs for 39 ms to test a delay on uncached memory worked. Finding out the sign by trying extreme
   values froze the phone. Samsung's U-Boot code for an older chip gave the answer: sign and magnitude, `0x80 | n` for −n, and a
   pulse in another register to take it over.
3. **18:55, `sweep 1552 1808`.** The result that explains everything. How far each lane can move until data is wrong:

   | Lane | Writing at 1552 | Middle | Writing at 1808 | Middle |
   |---|---:|---:|---:|---:|
   | ch0 a / b | −12..+14 / −14..+16 | +1 / +1 | −4..+14 / −6..+16 | **+5 / +5** |
   | ch1 a / b | −14..+14 / −12..+12 | 0 / 0 | −4..+16 / −2..+14 | **+6 / +6** |
   | ch2 a / b | −14..+10 / −10..+10 | −2 / 0 | −4..+14 / −2..+12 | **+5 / +5** |
   | ch3 a / b | −12..+14 / −14..+14 | +1 / 0 | −4..+14 / −4..+16 | **+5 / +6** |

   At 1808 MHz two lanes had only 2 steps left on one side. The middle for reading was +2 to +5 at both speeds, and the
   read reference voltage changed nothing within ±21 steps.
4. **19:02, `tune 1744 2000`.** Centred each lane at each speed. Without this, 1872 MHz and up gave wrong data within milliseconds. With it, 1936 MHz
   still had 6 to 10 steps of room on each side. The table is in [ram-interface.md](ram-interface.md#delays-measured-per-speed-m).
5. **19:10, `climb 1808 1936 900`.** At the same 900 mV that had failed at 1808: **1808, 1824, 1840, 1856, 1872, 1888, 1904 and 1920 MHz all
   clean**, about 330 GB each, copying up to +18 %. 1936 MHz failed after 196 GB.

## 6. 19:10 to 21:46: the wall at 1936 MHz

The first failure at 1936 MHz looked different: line 10 was wrong in 5 of 8 consecutive transfers. All later ones were single bits.

| Time | Idea | Result |
|---|---|---|
| 19:26 | Read latency 36, RAM supply 1150 mV, controller 950 mV, all together | Wrong data already at 1552 MHz. The latency was to blame, the two voltages alone were fine |
| 19:35 | `levers`: 1936, 1968, 2000 MHz, stock and raised voltages, 110 MB each | **All clean, even at stock voltages.** 2032 MHz froze the phone. 110 MB only finds gross errors |
| 19:39 | 1936 MHz, 950 mV, RAM 1150 mV | Failed after 9 GB |
| 19:41 | `rltest`, read latency 28 and 36 at 1552 MHz | Both wrong. **Loud crackle from the speaker, phone off** |
| 19:52 | 1904 MHz, 900 mV, RAM 1150 mV | Failed after 67 GB, although it was clean before and after at 1100 mV |
| 19:56 | Control after a power-off: 1872 to 1936 MHz, 900 mV | 1872, 1888, 1904 clean. **1920 failed after 9 GB**, clean an hour before |
| 20:46 | `lines 1920`, room of every single data line | Channel 2, lines 8 to 15 is the weak spot. Froze at channel 3 |
| 20:52 | Delays nudged for that lane | 1904 and 1920 clean, 1936 failed after 23 GB |
| 21:42 | 950 mV alone | 1920 clean, 1936 failed after 300 GB |
| 21:44 | 950 mV, write reference of channel 2 three steps lower | 1936 failed after 333 GB, on the same line, now in the other direction |

**What it means:**

- Moving the reference turned "1 read as 0" into "0 read as 1" on line 15. The signal has no room left on either side there. That ended the climb.
- The limit moves between starts (1936, then 1920, then 1936). The bootloader trains anew each time.
- **The latency result means nothing.** The owner pointed out that LPDDR4 allows each latency only between two clocks. 36 at
  1552 MHz is forbidden, so it had to fail. A fair test above 1600 MHz exists (`miflab latency`) and never ran.
- **The crackle:** all CPUs stood still, but the sound chip was still reading the lock sound out of a RAM that ran on wrong
  timing. `miflab quiet` (20:25) showed it: the display is off after about a second, then sound reads 12 KB per 20 ms from 1.8 to 4.9 s after the lock,
  then nobody but the CPUs. Later tests wait for that silence. The phone was unharmed.

## 7. 20:00 to 22:11: switching between speeds

A speed that holds is no use if the change to it fails. `miflab hop` jumps from the fast step to random lower speeds and back,
about 470 times a second.

| Time | Speed | Delays | Round trips | |
|---|---:|---|---:|---|
| 20:00 | 1552 | stock | 29,650 | Clean |
| 20:00 | 1856 | each lane's own | 100 | **7 wrong words** |
| 20:16 | 1856 | each lane's own | 83,750 | Clean, after the fix below |
| 20:31 | 1872 | each lane's own | 83,600 | Clean |
| 22:11 | 1872 | +7 / +3 for all | 55,900 | Clean |

**The fault at 20:00** was in the module: it set the delays back to stock just before it left 1856 MHz, so the RAM ran at full speed with
stock delays for a moment. The wrong bits were in byte 7 again, like the ones before the delays were tuned. Now they change while the RAM runs from
the second PLL. That is the one rule every port has to follow.

**One value for all lanes.** A kernel for everybody can't carry one phone's private delays. The field for that in Samsung's own speed table
(`PHY_DVFS_CON0`) turned out to do nothing (21:50). The same value written to all lanes' offset registers works: +7 for writing and +3 for reading at
1872 MHz, 503 GB clean.

## 8. 19:43 to 22:51: the errors at stock speed

Right after the crackle, a test at Samsung's own 1552 MHz gave one wrong bit. It took three hours and five theories to explain it:

| Time | Theory | Why it fell |
|---|---|---|
| 19:43 | The crash damaged the RAM, or left a bad setting | After a power-off 312 GB were clean |
| 20:54 | Leftovers of a failed speed until the next power-off | Came back on a fresh start (21:02) |
| 21:02 | One weak cell, and Samsung's slow refresh of cool RAM kills it | All hits were at page offset `0x72a`, bit 4. `cells` caught it at physical address `0x859e172a` with slow refresh and not with normal refresh (21:18). But watched on purpose it lost nothing in 150 s of slow refresh (21:30), nor with busy neighbours (21:39) |
| 21:40 | Software clears a bit in memory that it already freed | The next hit was at the same physical address |
| 22:03, 22:05 | | Two more hits, with normal refresh. Slow refresh is not the cause |
| 22:32 | **One bad cell** | `sleep` caught it at `0x859e172a` bit 4 again, after a restart and on another kernel |

Two hits at the same physical address, in different sessions, are one bad cell. Why it only fails now and then is not known. It wasn't the
overclock, not the refresh and not our module.

## 9. 22:17 to 23:20: the first finished kernel

1872 MHz went into the kernel. It booted, passed 990 GB (+16.1 % copy speed) and 58,009 switches made by its own code, with nothing wrong. Then came 3DMark
Slingshot Unlimited:

| Time | RAM | Result |
|---|---|---|
| 22:59:29 | 1872 MHz | **Kernel panic** |
| 23:15 | 1552 MHz, both Samsung limits lifted | Passed. Graphics test 1: 14.26 fps instead of 13.2, test 2: the same (6.56 and 6.65) |
| 23:20:38 | 1872 MHz | **Restart** 30 seconds into graphics test 1, without any message |

**The panic, read closely.** A 3DMark thread had a page fault, and the kernel walked its tree of memory areas (`find_vma`). The registers show
how it went wrong:

- `x0` = `ffffffc0002092c0` is the memory area it was looking at. That address is inside the kernel's own code, so it can't be one. The
  end `2092c0` fits a normal object. Only bits 24 to 31 are missing, all zero.
- `x2` = `128001a0f9408013` is what it read there as the next pointer. Those are two CPU instructions. Following them caused the panic.
- The CPU's own error registers were 0, so its caches reported nothing.

Bits 24 to 31 are the odd byte of a transfer, lines 8 to 15, the same side as every wrong bit in section 13. That fits the RAM link. A CPU
with too little voltage could also do it.

**What it was not:**

- **Heat.** The bootloader read 59 °C right after the restart. An earlier guess of "65 to 95 °C" was wrong: the 95 °C came after the restart.
- **The battery.** 3.65 to 3.7 V at 1 to 1.7 A.
- **The drop to 1552 MHz for heat.** The kernel logs it, and there was none.
- **The bad cell.** Other bits.

**GPU overclock, for comparison** (old kernel, same phone): 852 MHz gave 13.83 fps in test 1 and 7.04 in test 2. So the RAM limits
helped test 1 more than the GPU overclock did, and test 2 is limited by the shaders.

## 10. 23:26 to 23:57: a wrong voltage, and a freeze without it

**23:26: 1000 mV instead of 900.** A command meant to raise the voltage read it back first. Samsung's
`get_match_volt()` doesn't return 0 for a speed that isn't in its table, it returns the highest voltage of the domain. So everything the finished
kernel had done at 1872 MHz was done at 1000 mV, and everything the module had done at 900. Samsung never uses more than
937.5 mV on this supply. 1000 mV is the limit in the phone's device tree.

This was found only because the regulator was read back on the phone. The emulator had not checked it. It does now. **Rule since
then:** read speed and voltage back on the phone before any test of a new kernel.

**23:39: 1856 MHz at 900 mV.** Read back right: 1552 MHz with 837.5 mV after the boot, 1856 MHz with 900 mV after 30 seconds.

| Time | Result |
|---|---|
| 23:49 | 3DMark passed, with a higher score than before. The RAM really was at 1856 MHz for 330 s |
| 23:52 | **Froze** in graphics test 2 of the next run, 62 °C |

The log of the freeze is lost. After a forced restart `last_kmsg` starts at the beginning again and shows only the first 512 KB of a 2 MB buffer.

**What separates 3DMark from 3.5 TB of clean memory tests** at 1856 and 1872 MHz: miflab holds the CPU at 1.2 GHz and its
GPU part only moves data. 3DMark keeps the shaders busy, and that draws far more current. On top of that the phone runs an
undervolt (CPU −100 mV, GPU −37.5 mV) that was proven with the RAM held at 1464 MHz in games. The owner doubts that it is the cause. It was never tested
separately.

## 11. 26 December: 1792 MHz

The next try was to be at least 15 % over stock: 1792 MHz, 900 mV, delays +5/+3.

- **00:04** Read back: 1792 MHz, 900 mV.
- **00:13 3DMark Slingshot Extreme Unlimited passed.** 434 s at 1792 MHz, 56 s at 1552, which is the time before the start script. No drop for heat. The
  score didn't change noticeably: Extreme renders at a higher resolution and the shaders are the limit.
- **12:25** Stable in use since then. This became the release.

The same afternoon the owner asked for more: 1812 MHz, two GPU steps above 852 MHz (939 and 1053 wanted, 940 and 1052 possible), the CPU's heat limit at 98 instead of 95 °C with gradual
throttling as on the InsomniacQ63, and the RAM's heat limit at level 6. That is Insomniac Kernel Zero 2, first test build at 16:18, see
[docs/gpu-and-heat.md](../docs/gpu-and-heat.md). It has passed the emulator only. 1812 MHz has no result from the phone yet either.

## 12. Every held speed

"Clean" and "wrong" are GB of data written, read back and compared. Gain is the copy speed against 1552 MHz in the same run.

| Speed | Voltage | Delays | Clean | Wrong after | Gain |
|---:|---:|---|---|---|---:|
| 1568 | 837.5 | Samsung's | 313 | | +0.7 % |
| 1584 | 837.5 | Samsung's | 314 | | +0.7 % |
| 1600 | 837.5 | Samsung's | 316 | | +1.8 % |
| 1616 | 862.5 | Samsung's | 320 | | +1.7 % |
| 1632 | 862.5 | Samsung's | 321 | | +2.4 % |
| 1648 | 862.5 | Samsung's | 323 | | +3.5 % |
| 1664 | 862.5 | Samsung's | 324 | | +4.5 % |
| 1680 | 862.5 | Samsung's | 326 | | +5.4 % |
| 1696 | 862.5 | Samsung's | 327 | | +5.9 % |
| 1712 | 862.5 | Samsung's | 327 | | +7.3 % |
| 1728 | 862.5 | Samsung's | 327 | | +7.8 % |
| 1744 | 862.5 | Samsung's | 330 | | +8.8 % |
| 1760 | 862.5 | Samsung's | 330 | | +9.5 % |
| 1776 | 862.5 | Samsung's | 330 | | +10.1 % |
| 1792 | 862.5 | Samsung's | | 218 | +10.3 % |
| **1792** | **900** | Samsung's | **988** | | **+11.1 %** |
| 1808 | 900 | Samsung's | | 151 | +12.5 % |
| 1808 | 900 | per lane | 328 | | +12.1 % |
| 1824 | 900 | per lane | 328 | | +12.8 % |
| 1840 | 900 | per lane | 328 | | +13.9 % |
| 1856 | 900 | per lane | 331, 503 | | +14.7, +15.8 % |
| 1872 | 900 | per lane | 331, 337, 496 | | +15.6 to +16.6 % |
| 1872 | 900 | +7/+3 for all | 503 | | +16.6 % |
| 1872 | 1000 | +7/+3 for all | 990 | | +16.1 % |
| 1888 | 900 | per lane | 331, 337 | | +16.6, +17.4 % |
| 1904 | 900 | per lane | 332, 340, 335 | | +17.3 to +18.5 % |
| 1904 | 900, RAM 1150 | per lane | | 67 | +18.4 % |
| 1920 | 900 | per lane | 332, 335 | 9 | +18.0 to +19.0 % |
| 1920 | 950 | per lane | 340 | | +19.8 % |
| 1936 | 900 | per lane | | 196, 23 | +19.0, +19.1 % |
| 1936 | 950 | per lane | | 300 | +20.8 % |
| 1936 | 950, reference −3 | per lane | | 333 | +20.3 % |
| 1936 | 950, RAM 1150 | per lane | | 9 | +20.4 % |

- **The finished kernel at 1792 MHz uses +5/+3**, which has only been through 3DMark and daily use. The 988 GB were with Samsung's delays, which
  are closer to the edge.
- **1616 MHz is slower than 1600**, because the timings get one unit longer there in several places.
- **Stock over 31 runs:** read 17.5 to 18.5, write 15.1 to 15.8, copy 9.8 to 10.3 GB/s, latency 237 to 279 ns. The latency changed more from run to
  run than from speed to speed, so no gain can be claimed there.
- **Reading and writing alone** gained 5 to 6 % and 2 % at 1872 to 1936 MHz. Something else in the chip limits them. (Found on 29 December: the crossbar, section 16.)
- **Temperature:** 56 to 66 °C at the hottest sensor in all of these. Nothing here has been tested cold or above 66 °C.

## 13. Every wrong bit

Made from the log with `logs/wrong_bits.py`.

| Time | Speed | Test | Byte of the 64-byte line | Data line | Read |
|---|---:|---|---:|---:|---|
| 18:21 | 1792 | Held, Samsung's delays | 7 | 13 | 0 as 1 |
| 18:26 | 1808 | Held, Samsung's delays | 7 | 14 | 0 as 1 |
| 20:00 | 1856 | Switching with the fault, 2 of 7 shown | 7 | 13, 14 | 1 as 0 |
| 19:10 | 1936 | Held | 1, 3, 5, 7, 13 | 10 | 1 as 0 (4), 0 as 1 (1) |
| 19:39 | 1936 | 950 mV, RAM 1150, 1 of 2 shown | 9 | 15 | 1 as 0 |
| 19:52 | 1904 | RAM 1150 | 9 | 13 | 1 as 0 |
| 19:56 | 1920 | Held | 9 | 15 | 1 as 0 |
| 20:52 | 1936 | Nudged | 9 | 15 | 1 as 0 |
| 21:42 | 1936 | 950 mV | 9 | 15 | 1 as 0 |
| 21:44 | 1936 | 950 mV, reference −3 | 33 | 15 | 0 as 1 |
| 19:43, 20:54, 21:02, 22:03, 22:05 | 1552 | Stock | 42 | 4 | 1 as 0 |

- **Every error of a held speed or of switching is on lines 8 to 15**, the odd byte of a transfer. None is on lines 0 to 7.
- With Samsung's delays it was always byte 7, with tuned delays mostly byte 9. So there are two different limits: the delays below 1900 MHz, the
  weak lines above.
- The stock errors are something else in every column. That is the bad cell of section 8.
- The line numbers assume that the two bytes of a transfer are lines 0 to 7 and 8 to 15 in that order.

## 14. What we got wrong

| We said | It was |
|---|---|
| "1600 MHz is the last safe step, the PLL may not lock above" | The PLL locks at 2000 MHz too, and the RAM ran clean up to 1920 |
| "The RAM's own voltage can't be reached" | BUCK7 of the power chip can be set. It just doesn't help |
| "More controller voltage is what gives room" | It gave one step. The delays gave eight |
| "Stock errors are leftovers of failed speeds" | One bad cell |
| "Samsung's slow refresh kills that cell" | It failed with normal refresh too |
| "Read latency 36 doesn't work" | It was tested at a speed where it isn't allowed |
| "Samsung's speed table has a field for the write delay" | The field does nothing here |
| "The finished kernel gives 900 mV" | 1000 mV, never read back until 23:26 |
| "0 wrong in 990 GB, so it's stable" | 3DMark crashed it in a few minutes |
| "The crash was a soft reboot" | A full restart after a kernel panic |
| "The chip was at up to 95 °C when it crashed" | 59 °C |
| "The undervolt is ruled out" | It never was. It is still untested |

## 15. Practical lessons

- **Speeds:** prove the clock with something the driver doesn't write. Here that was the copy speed and the delay line, against
  Samsung's own steps as a scale.
- **Load:** let the GPU move the data. The CPU cores alone reach 96 °C before the RAM is busy. Then also run a real 3D benchmark, more than once.
- **Voltage:** read the regulator, not the table.
- **Order of tests:** short test at the new speed with nothing at stake, held speed, switching, finished kernel, 3D load, daily use. Each step found
  something that the one before had missed.
- **Stopped-phone tests** need everybody else off the RAM, not only the CPUs. Count the traffic, the power domains don't tell
  (`aud` and `modem_phy` are always on).
- **Climb in small steps and stop at the first error.** Six steps past it froze the phone, extreme delays froze it, 2032 MHz froze it.
- **After a crash** save `/proc/last_kmsg` before anything else, and turn the phone fully off for a minute before the next test.
- **Root over adb:** `adb shell "su -c '…'"`, with those quotes. Without them only the first command runs as root.
- **`dmesg` is restricted** on this kernel. Modules should answer through `/proc`.
- **Ctrl+C in the Windows console** kills the test on the phone. The module now goes back to stock by itself when that happens.

## 16. 29 December: the crossbar

The missing gain in reads and writes had been in our own table since 25 December: 29 bytes per clock of `aclk_ccore_532`, at every RAM speed. All numbers are in [lab/bus/README.md](../lab/bus/README.md).

| Time | What | Result |
|---|---|---|
| 15:42 | The owner drops the GPU's memory timing and asks for crossbar and INT | |
| until 18:30 | `buslab`: RAM, crossbar and INT in turns | Reads and writes follow the crossbar one to one, INT does nothing |
| 18:32 | Crossbar at 668 MHz (BUS1_PLL), one minute of `buslab` | +23 % GPU read, +24 % GPU write, no wrong data |
| 18:38 to 19:08 | Slingshot at 668, six runs: less undervolt, INT 400 and 560, RAM held, RAM controller at 937.5 mV | **Crashed six times.** With the crossbar at 532 and all else the same it passed |
| 19:18, 19:31 | 600 MHz, BUS1_PLL slowed down | Passed twice |
| 19:31 | `crosswatch`: who else uses BUS1_PLL | Display and **storage**, 41 % of the time. The owner stops this way: nobody gets a slower clock |
| 20:06 to 20:12 | 600 MHz borrowed from MFC_PLL, first module | Refused to start: the bootloader sets 468 MHz with other dividers than Samsung's source. Next one works |
| 20:17 | Slingshot, 600 MHz, nothing held | Passed, 93.7 % of the time at 600 |
| 20:37 | Slingshot, 632 MHz, the PLL comes back at once | **Passed, 97.8 %** |
| 20:39 | Kernel 3.0.0 with 632 MHz | Built, passes all emulator and installer tests |
| 20:40 | GPU at 872 MHz again | 900 mV crashes, 925 and 937 mV seem to run. Flickering squares: the same ones at stock clocks, so 3DMark or the driver |

What we got wrong that day: INT's voltage as a suspect (the owner doubted it, and he was right), "the storage doesn't use this PLL" (it does, the bootloader has set it), and the squares as a sign of the GPU's limit.

## Decisions, and whose they were

| Decision | Why |
|---|---|
| Booting never depends on the overclock | A phone that can't take the speed must still start. The owner's rule |
| The fast step comes 30 seconds after the boot | Not tied to unlocking the phone, so it also works in a pocket |
| Samsung's refresh rates stay in the public kernel | The bad cell is one phone's problem |
| The bad cell is documented, not blocked | It rarely shows and the block was never tried |
| Samsung's module check stays off | The owner takes responsibility for it. How to keep it: [kernel/README.md](../kernel/README.md) |
| Crossbar at 632 MHz, nothing above it tried | "648 is flying too close to the sun". The owner's choice |
| Nobody gets a slower clock for the crossbar | The storage and the camera matter more. The owner's rule |
| An off switch in the 30 seconds after the boot | A phone that freezes at these speeds can be told by adb to stay at stock |
| No port to the S6 and S6 edge by us | Nobody here has one to test |
| First plan for the daily speed: well below the first failure | Sensible, but the first failure of the wrong test. 3DMark decides |
