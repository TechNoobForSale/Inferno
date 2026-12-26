# The RAM interface of the Exynos 7420

What we know about the registers, timings, delays, voltages and heat rules behind the RAM speed. Samsung never published a manual for
this, so every statement says where it comes from:

- **[S]** Samsung's kernel source, commit [`7f951eb`](https://github.com/fakemanoan/Samsung_Kernel_Sources/tree/7f951eb62e6f80d131e4a94b604423d6c055a271)
- **[M]** measured on the phone, see the [test log](test-log.md)
- **[I]** inferred. It fits everything we saw, but nobody confirmed it

## Clock

| Register (TOPC, `0x10570000`) | Offset | |
|---|---:|---|
| MIF PLL lock time | `0x0014` | P × 150 reference clocks |
| MIF PLL control | `0x0150` | P, M, S, enable bit, lock bit |
| Clock selection | `0x0214` | RAM PLL or bus PLL |
| Selection status | `0x0414` | Bits 27:24 are 0 when the change is done |

- **[S]** PLL output = 24 MHz × M / (P × 2^S), and the RAM clock is half of it. With P = 3 and S = 0 the RAM clock is **M × 4 MHz**, so any
  multiple of 4 MHz can be set. 1552 MHz is 3/388/0, 1792 is 3/448/0.
- **[M]** The PLL locked at every step tested up to 2000 MHz (output 4000 MHz). Samsung's highest is 3104. 2032 MHz froze the phone, cause unknown.
- **[M]** Reading the control register back is a true reading: at 635 MHz idle it showed 6/635/1, as in Samsung's table.
- **[S]** A request above the highest row of the PLL table is rounded down to that row without an error.

## How a speed change works [S]

`exynos7_devfreq_mif_set_freq()` in `drivers/devfreq/exynos7420_bus.c`:

1. Load timing set 1 for the bus PLL's speed (first call of `exynos7_devfreq_mif_preset()`), move the RAM there.
2. Set the RAM's PLL to the new rate and wait for its lock.
3. Load timing set 0 for the new speed (second call). **This is the moment to change the delays.**
4. Move the RAM back.

Voltage goes up before and down after. The controller switches between its two timing sets in hardware, and the RAM chips between their two
sets of mode registers.

## Timings of the memory controller (DREX)

| Field | Register, set 0 / set 1 | Bits | Rule [I] |
|---|---|---|---|
| Refresh, one bank | TimingRfcPb `0x20` | 7:0 / 15:8 | 90 ns |
| Refresh, all banks | TimingRow `0x34` / `0xE4` | 31:24 | 180 ns |
| tRRD | | 23:20 | 10 ns, at least 5 |
| tRP | | 19:16 | 21 ns (Samsung has 8 units at 1552) |
| tRCD | | 15:12 | 18 ns, at least 8 |
| tRC | | 11:6 | 63 ns |
| tRAS | | 5:0 | 42 ns, plus 1 |
| tWTR | TimingData `0x38` / `0xE8` | 31:28 | 10 ns |
| tWR | | 27:24 | 18 ns |
| tRTP | | 23:20 | 7.5 ns |
| Read latency | | 5:0 | In clocks, 32 |
| tFAW | TimingPower `0x3C` / `0xEC` | 31:26 | 40 ns |
| tXSR | | 25:16 | 187.5 ns, plus 1 |
| tXP | | 11:8, 7:4 | 7.5 ns, at least 3 |
| tMRD | | 3:0 | 14 ns, at least 6 |
| Fetch | RdFetch `0x4C` / `0x50` | 15:8 | About 200 ns. Meaning unknown |
| Refresh interval | TimingAref `0x30` | | See [heat](#heat-and-refresh) |

All fields count units of **4 RAM clocks**, rounded up. With that rule the formula gives Samsung's own 1552 MHz row back, except tRP. It's in
`lab/mif/mif_rows.h`. For Samsung 6 and 8 Gb dies:

| MHz | PLL | RfcPb | Row | Data | Power | RdFetch | PHY CON3, set 1 / set 0 |
|---:|---|---|---|---|---|---|---|
| 1552, Samsung | 3/388/0 | `2323` | `46588652` | `4732bbe0` | `404a0336` | `4e03` | `0860e000` / `0400060e` |
| 1600 | 3/400/0 | `2424` | `48598692` | `4832bbe0` | `404c0336` | `5003` | `08640000` / `04000640` |
| 1616 | 3/404/0 | `2525` | `49598692` | `5842bbe0` | `444d0446` | `5103` | `08650000` / `04000650` |
| 1696 | 3/424/0 | `2727` | `4d5986d3` | `5842bbe0` | `44510446` | `5503` | `086a0000` / `040006a0` |
| 1744 | 3/436/0 | `2828` | `4f5a8714` | `5842bbe0` | `48530447` | `5803` | `086d0000` / `040006d0` |
| **1792** | 3/448/0 | `2929` | `515a9754` | `5942bbe0` | `48550447` | `5a03` | `08700000` / `04000700` |
| 1812 | 3/453/0 | `2929` | `525a9755` | `5942bbe0` | `4c560447` | `5b03` | `08714000` / `04000714` |
| 1856 | 3/464/0 | `2a2a` | `545a9795` | `5942bbe0` | `4c580447` | `5d03` | `08740000` / `04000740` |
| 1872 | 3/468/0 | `2b2b` | `555a9795` | `5942bbe0` | `4c590447` | `5e03` | `08750000` / `04000750` |
| 1920 | 3/480/0 | `2c2c` | `575b97d6` | `5942bbe0` | `505b0447` | `6003` | `08780000` / `04000780` |
| 1936 | 3/484/0 | `2c2c` | `585b97d6` | `5942bbe0` | `505c0447` | `6103` | `08790000` / `04000790` |

These are the JEDEC minimums. Nobody has tried tighter ones yet.

## Read latency

**[I]** The latency sits in five places, and all of Samsung's rows agree on them:

| Place | 32 clocks | 36 clocks |
|---|---|---|
| TimingData bits 5:0 | `0x20` | `0x24` |
| Train_Timing (`0x410` / `0x414`) bits 8:4 = latency / 4 + 12 | `0x319ba14a` | `0x319ba15a` |
| PHY_DVFS_CON1, set 1 / set 0 | `0x2000b000` / `0x002000b0` | `0x2400b000` / `0x002400b0` |
| MR2, sent through DIRECTCMD `0x10` | `0x002008b4` (code `0x2D`) | `0x002008b8` (code `0x2E`) |

LPDDR4 allows each latency only up to one clock and from the one before (with DBI, which this phone uses): 28 to 1333 MHz, **32 to 1600**, 36 to 1866,
40 to 2133 ([Samsung datasheet](https://community.nxp.com/pwmxy87654/attachments/pwmxy87654/imx-processors/188157/2/K4F6E3S4HM-MGCJ_200F_10x15_.pdf)).
So Inferno runs 1792 MHz with a latency made for 1600. **[M]** At 1552 MHz, 28 and 36 both gave wrong data, as they should. With 36, one lane had the right data and the
other had it 4 clocks later, so the RAM chips had accepted it. 36 above 1600 MHz was never tested.

The write latency stays 14. The specification wants 16 above 1600. The kernel also never writes MR1 (write recovery, 30 clocks from the
bootloader, 34 wanted above 1600).

## Registers of the signal interface (PHY)

One block per channel. The DVFS registers are in Samsung's kernel source **[S]**. **The other names are inferred [I]** from Samsung's older chips and
from gaps in the map that match. The marked ones were proven by their effect.

| Offset | Name | |
|---:|---|---|
| `0x20` to `0x28` | OFFSETR | Read delay, one byte per lane. **Proven** |
| `0x30` to `0x38` | OFFSETW | Write delay, one byte per lane. **Proven, this is what Inferno sets** |
| `0x50` | OFFSETD | Bit 24 is the pulse that takes new offsets over |
| `0x6c` | WR_LVL | Write leveling |
| `0xb0`, `0xb4` | MDLL | Delay line. `0xb4` bits 16:8 are the steps per clock. **Proven** |
| `0xb8` to `0xcc` | DVFS_CON0 to 5 | One set of values for each timing set |
| `0xc0` bits 11:0 | freq_train | The speed it was trained at: `0x610`, 1552 MHz |
| `0x100` / `0x110` / `0x120` | Read window | Middle, distance to the left edge, right edge |
| `0x130` / `0x140` / `0x150` | Write window | Middle, left edge, right edge |
| `0x160` / `0x170` / `0x180` | Window of the data mask | |
| `0x190` to `0x1e4` | RD_DESKEW | Read delay per line, every 12 bytes, two lines each |
| `0x1f0` to `0x244` | WR_DESKEW | Write delay per line, the same way |
| `0x3ec` | ZQ_CON9 | Read reference voltage, `0x16` on both lanes |

- **Two lanes per channel:** the low byte is lines 0 to 7 (a), the high byte lines 8 to 15 (b).
- **Offsets are sign and magnitude:** +7 is `0x07`, −7 is `0x87`. Not two's complement.
- **[M] Fields that look useful and do nothing here:** `dvfs0_offset` in PHY_DVFS_CON0 (write delay) and the reference voltage in
  PHY_DVFS_CON4, ±21 steps without any effect.

## What the bootloader trains [M]

Read at 18:34 on 25 December, from [the log](logs/2026-12-25-lab.txt). In steps, at 1552 MHz:

| Lane | Write: left, middle, right | Width | Read: room left / right |
|---|---:|---:|---:|
| ch0a | 50, 67, 84 | 34 | 16 / 22 |
| ch0b | 44, 64, 84 | 40 | 17 / 23 |
| ch1a | 48, 64, 81 | **33** | 15 / 22 |
| ch1b | 44, 63, 82 | 38 | 16 / 23 |
| ch2a | 50, 69, 88 | 38 | 16 / 24 |
| ch2b | 47, 65, 83 | 36 | 16 / 24 |
| ch3a | 45, 66, 87 | 42 | 15 / 22 |
| ch3b | 51, 68, 86 | 35 | 18 / 25 |

Writing is centred exactly. Reading sits 3 to 4 steps left of the middle on every lane.

Write delay per line (WR_DESKEW, low byte first), for whoever goes on with the [weak lines](../docs/open-ends.md#the-16-data-lines-of-each-channel):

| Lane | Eight lines, in the order of the registers |
|---|---|
| ch0a | 74 72 73 74 69 72 70 71 |
| ch0b | 69 70 70 70 67 72 66 70 |
| ch1a | 71 72 74 71 62 67 66 68 |
| ch1b | 70 70 66 71 68 69 69 70 |
| ch2a | 74 75 72 73 66 69 72 69 |
| **ch2b** | 67 68 67 67 62 69 67 68 |
| ch3a | 70 73 69 73 69 71 70 72 |
| ch3b | 72 73 70 73 69 73 71 71 |

That the order of the registers is the order of the lines is a guess.

## Delays, measured per speed [M]

`miflab tune` at 900 mV, 19:02. Offset that centres the lane / room on each side, lanes a and b per channel:

| MHz | Write ch0 | ch1 | ch2 | ch3 | Samsung's delays |
|---:|---|---|---|---|---|
| 1744 | +3/11 +3/12 | +4/11 +4/11 | +5/11 +4/8 | +4/11 +4/11 | Clean |
| 1776 | +6/10 +5/11 | +5/10 +5/9 | +5/10 +5/8 | +6/10 +5/11 | Clean |
| 1808 | +5/10 +5/10 | +5/10 +5/9 | +5/9 +5/8 | +6/9 +6/10 | Clean |
| 1840 | +7/10 +6/10 | +6/10 +6/8 | +6/9 +6/6 | +6/9 +6/9 | Clean |
| 1872 | +7/9 +7/10 | +7/9 +8/8 | +7/9 +7/7 | +8/9 +8/10 | Wrong data |
| 1904 | +8/9 +7/10 | +7/10 +7/10 | +7/8 +7/6 | +8/9 +8/9 | Wrong data |
| 1936 | +10/8 +9/9 | +8/8 +8/8 | +8/9 +7/6 | +9/8 +8/10 | Wrong data |

| MHz | Read ch0 | ch1 | ch2 | ch3 |
|---:|---|---|---|---|
| 1744 | +3/13 +2/15 | +1/11 +4/12 | +3/13 +4/12 | +4/12 +3/12 |
| 1776 | +3/12 +2/15 | +1/10 +4/11 | +4/12 +4/12 | +4/12 +3/11 |
| 1808 | +3/12 +2/13 | +2/10 +4/10 | +4/11 +4/11 | +4/11 +3/11 |
| 1840 | +3/11 +2/13 | +2/10 +4/10 | +4/11 +4/11 | +4/11 +3/11 |
| 1872 | +4/11 +2/13 | +2/9 +4/10 | +4/10 +4/11 | +4/11 +3/10 |
| 1904 | +3/11 +2/13 | +2/9 +5/10 | +4/10 +4/10 | +4/10 +3/10 |
| 1936 | +3/10 +2/12 | +2/8 +5/9 | +4/10 +4/10 | +4/10 +3/10 |

"Clean" here is a few hundred MB. 1808 MHz with Samsung's delays failed later, after 151 GB.

The values a later run saved on the phone (22:01) differ by up to 2 steps, which is how exact the measurement is. They're in the log.

**Room of each line at 1920 MHz**, writing, steps down/up from the tuned delay (20:46):

| Channel | Lines 0 to 7 | Lines 8 to 15 |
|---|---|---|
| 0 | 11/7 11/10 11/8 11/10 11/9 11/9 11/8 11/10 | 13/11 11/11 13/12 13/11 13/9 13/11 13/11 13/12 |
| 1 | 10/12 10/12 10/12 10/13 10/9 10/11 10/9 10/13 | 10/9 10/8 10/9 9/10 10/8 9/9 9/11 10/11 |
| 2 | 9/11 9/10 9/9 9/10 9/10 9/10 9/10 9/10 | **9/8 6/7 5/7 7/7 7/7 5/8 5/7 5/7** |
| 3 | Not measured, the phone froze | |

## Why the write delay has to grow with the speed [I]

Worked out after the tests, so take it as a model, not as a finding.

One step is one step of the delay line. At 1552 MHz and 900 mV it counted 103 steps per clock (the tool prints `67`, in hexadecimal), so a step is 6.3
picoseconds. At 1808 MHz it was 87.

The interface stretches and shrinks the trained delay together with the clock. A part of the real path, the wires and drivers, doesn't
shrink. For a fixed part F, the missing steps are F × (1 − 1552 / MHz). One single value for F, 40 steps or about 250 ps, fits all speeds:

| MHz | Measured, average of 8 lanes | Model | Inferno's rule, 1 step per 45 MHz |
|---:|---:|---:|---:|
| 1744 | 3.9 | 4.4 | 4.3 |
| 1776 | 5.2 | 5.1 | 5.0 |
| 1808 | 5.2 | 5.7 | 5.7 |
| 1840 | 6.1 | 6.3 | 6.4 |
| 1872 | 7.4 | 6.9 | 7.1 |
| 1904 | 7.4 | 7.5 | 7.8 |
| 1936 | 8.4 | 8.0 | 8.5 |

If that's right, every phone of this board needs nearly the same offsets, because the fixed part is the board and the chip. Other phones can test it.

A step also gets shorter with more voltage: 95 steps per clock at 837.5 mV, 103 at 900 mV, both at 1552 MHz. That is why delays tuned at 900 mV
don't fit 1000 mV exactly.

## Reference voltage of the RAM chips

**[M]** MR14, the level that separates 0 from 1 when writing, is `0x10` on all four channels and both chips: 16.4 % of the supply. The
same value everywhere looks like a fixed setting, not like training. One step is 0.4 %. Samsung's kernel has a column for it in its tables and never writes it.

## Voltages

**Memory controller, `vdd_mif`:** set by the kernel for each speed.

| MHz | 1552 | 1464 | 1264 | 1026 | 836 | 635 and less |
|---|---:|---:|---:|---:|---:|---:|
| mV, voltage group 8 [M] | 837.5 | 800 | 768.75 | 743.75 | 725 | 700 |

- **[S]** The device tree allows up to 1000 mV. Samsung's own highest value for any chip is 937.5 mV.
- **[M]** `get_match_volt()` returns the domain's highest voltage, 1000 mV, for a speed that isn't in the table. See
  [test log, section 10](test-log.md#10-2326-to-2357-a-wrong-voltage-and-a-freeze-without-it).
- **[S]** The automatic fine control (CL-DVFS) only knows Samsung's levels and must stay off at a new one.
- **`volt_table`** in `/sys/class/devfreq/exynos7-devfreq-mif/`: write `KHZ MICROVOLTS`. The kernel takes 150 mV below to 100 mV above the default, within
  500 to 1000 mV, in steps of 6.25 mV. It counts from the next speed change and is gone after a restart.

**RAM chips, `vdd_mem`:** BUCK7 of the S2MPS15 power chip, control register `0x25`, voltage register `0x26`, 6.25 mV per step. The phone's
device tree leaves it out. Samsung's `exynos7420-espresso7420.dts` names it, with 900 to 1300 mV **[S]**. It read exactly 1100 mV **[M]**. LPDDR4 allows 1060 to 1170 mV.
Raising it made things worse if anything.

## Heat and refresh

The RAM chips report no degrees, only a level from 0 to 7 (MR4). The kernel asks every 0.5 seconds, more often when hot **[S]**:

| Level | Refresh | TimingAref | Samsung's speed limit | Inferno's |
|---:|---|---|---|---|
| 0, 1 | A quarter of normal | `0x300174` | | |
| 2 | Half | `0x1800ba` | | |
| 3 | Normal | `0x0c005d` | | |
| 4 | Double | `0x06002e` | 1464 MHz | |
| 5 | Four times | `0x030017` | 1464 MHz | 1552 MHz in 1.0, none since |
| 6 | Four times | `0x030017` | 1464 MHz | 1552 MHz |
| 7 | Four times, then the phone shuts down | `0x030017` | 1464 MHz | 1552 MHz |

**[M]** Level 4 came at about 64 °C on the hottest sensor, level 3 at about 50 to 55 °C. A phone that had just crashed and restarted at 95 °C reported level 5, and the
limit to 1552 MHz worked.

**The GPU rule [S]:** from 700 MHz GPU clock, `GPU_PMQOS_MIF_MAX_CLOCK` holds the RAM at 1464 MHz until the GPU goes idle.

## Who else reads the RAM [M]

`miflab quiet`, airplane mode, seconds after switching the screen off:

| Seconds | |
|---:|---|
| 0.7 | Display, GPU: 718 KB in 20 ms |
| 1.8 to 4.9 | Sound (the lock sound): 12 KB per 20 ms, without a pause |
| From 4.9 | Only the CPUs |

The power domains of sound and modem are always on, so only the counted traffic tells.
