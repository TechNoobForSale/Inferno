# Open ends

Leads that were not followed to the end. Each one says what is known, what is missing and where to start. The tools are in
[lab/](../lab/). They need the lab kernel zip and a phone you can afford to lose data on.

## The 16 data lines of each channel

This is the most promising lead above 1920 MHz.

- **Known:** all errors above 1900 MHz were on channel 2, lines 10, 13 and 15, or in the same byte. Those lines have 5
  steps of room on one side at 1920 MHz, others have 9 to 13. Inferno only moves whole groups of 8 lines (lanes).
- **Idea:** the PHY also has a delay per line. Going by the register names, reading is `RD_DESKEW` at +0x190 and writing is
  `WR_DESKEW` at +0x1f0. Moving only lines 10, 13 and 15 should give channel 2 the same room as the others.
- **Never tried:** nothing has been written to those registers. No public document describes them, the names and offsets are inferred.
- **Already read once:** the 128 write and read delays per line are in the [first dump](../research/logs/2026-12-25-lab.txt), the write ones as a
  table in [ram-interface.md](../research/ram-interface.md#what-the-bootloader-trains-m).
- **Start with:** reading them after several starts, and comparing with the windows from `miflab lines`. That test must
  stop at a line's first error. In its present form it goes too far and froze the phone, so it is blocked
  (`MIFLAB_STOP_TESTS=1` unblocks it).
- **Also unknown:** whether other phones have the same weak lines. If they do, it is the board. If not, it is this phone.

## Read latency 36

- **Known:** the RAM specification wants 36 clocks between 1600 and 1866 MHz (with DBI). Inferno stays at Samsung's 32,
  which is outside the specification there and passed every memory test up to 1920 MHz. 36 failed at 1552 MHz, but the specification doesn't allow
  36 there, so that result means nothing.
- **Never tried:** 36 at the speeds it is made for. `miflab latency 1648 1744 1872` is written for that and has not run on
  the phone.
- **Might bring:** more room at 1936 MHz, at the cost of about 2 ns latency.
- The register fields are in `lab/mif/mif_rows.h`. Write latency also stays at 14, where the specification wants 16.

## Why 3DMark fails where memory tests pass

**This is the question that decides how far it goes.** 1872 and 1856 MHz are clean in memory tests and fail in 3DMark within one or two
runs, see [findings](findings.md), section 9. Not separated yet, in the order worth trying:

1. **The CPU and GPU undervolt of the test phone.** Run 3DMark three times at 1856 MHz with their normal voltages. If it
   passes, the RAM was never the problem.
2. **A supply that dips under a heavy GPU load.** Try 925 and 950 mV at 1856 MHz. That needs no new kernel: write
   `1856000 925000` to `/sys/class/devfreq/exynos7-devfreq-mif/volt_table`. It counts from the next speed change on.
3. **Delays that are right for each lane.** The kernel uses one value for all lanes. `bake.py` takes one per lane.
4. **The speeds between 1792 and 1856 MHz.** Nobody has reported 3DMark there yet. The owner of the test phone has a 1812 MHz build to try next. `bake.py --fast` takes any multiple of 4 MHz from
   1744 to 1904.
5. **Read latency 36**, see the section above. 3DMark may simply hit what the specification warns about.

`miflab game` loads CPU, GPU and RAM together and tells wrong arithmetic from wrong memory. It has not run on the phone, and its
GPU part doesn't keep the shaders busy, so 3DMark stays the real test.

## 950 mV above 1920 MHz

1936 MHz lasted 300 GB at 950 mV, and 23 and 196 GB at 900 mV. These are single runs, so the difference may be chance.
Together with a fix for the weak lines it may be worth another try. The voltage rail allows up to 1000 mV.

## Tuning at each start

The limit moved between 1920 and 1936 MHz from one start to the next. A kernel that measures and centres its delays after
each boot could use more of the room. Each stopped-phone measurement takes about 40 ms, but it has to know
that nobody else, such as sound, modem or Wi-Fi, reads the RAM at that moment. `miflab quiet` counts foreign traffic.

## Does one phone's delay fit all?

One fixed path of about 250 picoseconds explains the write delays of all measured speeds, see the
[model](../research/ram-interface.md#why-the-write-delay-has-to-grow-with-the-speed-i). If it's right, other S6 edge+ phones need nearly the same
values, and `miflab tune` on a second phone would show it at once.

## Tighter timings

The 1792 MHz row keeps the JEDEC minimums in nanoseconds. Nobody has tried less. At 1872 MHz reading gained only
5 % and latency 4 %, so this could bring more than another 16 MHz. The formula for each field is in `lab/mif/mif_rows.h`. Refresh times
(`tRFC`) are the risky ones, because errors there depend on heat and appear late.

## The crossbar above 632 MHz

632 MHz passes 3DMark, 668 crashes it, 640 to 656 were not tried (`lab/bus/crossbar.c` takes them in steps of 8). More voltage on the RAM controller (937.5 mV) or on INT (806 mV) didn't save 668, so it isn't known which supply feeds the crossbar.
Whoever finds it might get 668 MHz. How much 632 MHz brings in GB/s isn't measured yet either: `buslab 8 1812:532 1812:632`, a minute.

## Sleep, battery, heat

- `miflab sleep 15` with the cable out: does all data survive sleep at 1792 MHz? Repeat it with music and the screen off.
  That deep idle state switches the memory controller off and keeps its registers, so the delays should survive.
- Battery drain and temperature against stock, at the same load.
- A cold phone. Every test so far ran with the hottest sensor between about 50 and 66 °C.

## Other phones

- **More SM-G928F:** does +5/+3 at 1792 MHz fit them? `miflab tune` shows each phone's own values. Please report the RAM type, the
  highest clean speed and the values.
- **Galaxy S6 and S6 edge (SM-G920F, SM-G925F):** same chip, same driver, same 1552 MHz. A port looks feasible and
  nobody has done it. See [porting.md](porting.md).
- **Galaxy Note 5:** the same, possibly with other RAM dies.
- **Newer Exynos chips:** what the kernels of the 8890, 8895 and 9810 show is in [other-chips.md](../research/other-chips.md).
