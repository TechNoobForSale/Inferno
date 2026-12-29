# Porting to other Exynos 7420 kernels

Inferno patches a finished kernel image, because Zero exists only as one. With a kernel you build from source, the same
change is much simpler. This page describes it with the names of
[Samsung's source](https://github.com/fakemanoan/Samsung_Kernel_Sources/tree/7f951eb62e6f80d131e4a94b604423d6c055a271),
line numbers from commit `7f951eb`.

**This source version has never been compiled or run.** What ran on the phone is the binary patch in
[kernel/mif/](../kernel/mif/), which does the same things. If they disagree, trust the patch.

## 1. Tables

The number of levels stays 13: level 0 is new, level 1 becomes what level 0 was, and 1464 MHz goes. Copy **every** field of the
old level 0 to level 1, in every table that is indexed by level.

| Table | New level 0 |
|---|---|
| `devfreq_mif_opp_list` (`exynos7420_bus.c:3313`) | `3584000/2`, 900000 µV |
| `table_mif` (`clk-exynos7420.c:712`) | `{3584000000U, 3, 448, 0, 0}` |
| `dfs_drex_mif_table` (`exynos7420_bus.c:3724`) | first five values `0x2929, 0x515A9754, 0x5942BBE0, 0x48550447, 0x5A03`, the rest as at 1552 |
| `dfs_phy_mif_table` (`exynos7420_bus.c:3822`) | `PHY_DVFS_CON3` = `0x08700000, 0x04000700`, the rest as at 1552 |

**Samsung's voltage table beats the 900000 µV above.** `get_match_volt()` doesn't return 0 for a speed it doesn't know, it
returns the highest voltage of the whole domain, 1000 mV. Inferno's first kernel ran 1872 MHz at 1000 mV because of this. In
`exynos7_init_mif_table()` (`exynos7_bus_mif.c:238`) skip that call for level 0, and check on the phone: `microvolts` of the
regulator `vdd_mif` must read 900000 at 1792 MHz.

The first five DREX values are the timings in units of 4 clocks, for **Samsung 6 and 8 Gb dies**. `lab/mif/mif_rows.h`
computes them for any speed. RAM of other makers or with 12 Gb dies has its own tables and was never tested: disable
level 0 there with `opp_disable()`.

## 2. Delays

In `exynos7_devfreq_mif_set_freq()`, between `clk_set_rate(mif_pll, …)` and the second `exynos7_devfreq_mif_preset()`
(lines 4977 to 4980), for each of the four channels:

```c
	/* the RAM runs from the bus PLL here, the only safe moment */
	__raw_writel(target_idx == 0 ? 0x0505 : 0, phy_base[ch] + 0x30);	/* OFFSETW, one byte per lane */
	__raw_writel(target_idx == 0 ? 0x0303 : 0, phy_base[ch] + 0x20);	/* OFFSETR */
```

`phy_base[ch]` stands for the four PHY mappings the driver already has. **Do this nowhere else.** Changing the delays while
the RAM runs from its own PLL gave wrong data after 100 switches.

## 3. Automatic voltage (CL-DVFS)

It only knows Samsung's levels. Don't start it at level 0. For 1552 MHz, pass it level 0 as before, although the speed is now level 1
(`exynos7_bus_mif.c:148` and `154`, `exynos7420_bus.c:5144` and `5150`).

## 4. Sleep

The bootloader wakes the RAM at 1552 MHz. In `exynos7_devfreq_mif_suspend()` limit `devfreq->max_freq` to 1552000 and call
`update_devfreq()` under `devfreq->lock`; in `exynos7_devfreq_mif_resume()` restore it. The suspend voltage must come from
level 1 (`SUSPEND_LV`), and `DEVFREQ_INITIAL_FREQ` stays at 1552000.

## 5. Limits

- **Fused chips** (`exynos7_init_mif_table()`): where Samsung disables level 0, levels 0 and 1 have to go now. Those chips
  were never meant for 1552 MHz.
- **GPU** (`gpu_exynos7420.c`): `GPU_PMQOS_MIF_MAX_CLOCK` from 1464000 to 0. Change 1552000 to 1792000 in the GPU table and in
  the RAM list of `exynos7420-atlas-cpufreq.c`, or nobody asks for the new speed.
- **Heat** (`exynos7_devfreq_thermal_monitor()`): start `throttling` at level 6 instead of 4 (Inferno 1.0: 5). Leave the refresh rates alone.

## 6. Start at 1552 MHz

Set `max_freq` of the devfreq device to 1552000 at probe, and raise it when Android is up. `kernel/mif/init.inferno.rc`
does that 30 seconds after the boot. A phone that can't take 1792 MHz then still boots, and can be repaired from Android
or TWRP.

## 7. The crossbar

`aclk_ccore_532[]` in `drivers/devfreq/exynos7420_bus.c` holds the crossbar's clock for each RAM level. Don't just put a faster PLL there: BUS1_PLL and MFC_PLL are shared with the storage and others, in ways that the bootloader sets and Samsung's tables
don't show. With the source at hand, the same thing as our patch is: take MFC_PLL in the RAM driver when it goes to its highest level and the PLL is off, give it back in the PLL's `enable`, take it again in its `disable`, and move `aclk_vpp0_400[]` and
`aclk_vpp1_400[]` from MFC_PLL to CCI_PLL at INT 266, 200 and 100, with the INT voltage of the next higher level. `kernel/mif/cave_crossbar.S` has the exact order, [lab/bus/README.md](../lab/bus/README.md) the reasons.

## Galaxy S6 and S6 edge

Same chip and same driver, so the tables, the delays and the moment to change them should carry over. What has to be
checked on the phone:

1. The RAM. `dmesg` prints `LP4_SEC` and the die size early in the boot. The values above are for `LP4_SEC` with 6 or 8 Gb.
2. The delays. The bootloader trains each phone on its own. +5/+3 at 1792 MHz is the starting point, not a promise.
3. The kernel image. `bake.py` holds addresses of the GPU772 kernel for the SM-G928F and refuses anything else. Another
   binary kernel needs its own addresses, [research/addresses.md](../research/addresses.md) lists what each one is, and
   [research/tools/kdis.py](../research/tools/kdis.py) helps to find them.

Then test in this order: speed held, switching, sleep, and a heavy 3D benchmark several times. Each finds errors that the one before
never shows.
