# Addresses

Everything the module and the kernel patch touch. Two kinds, don't mix them up:

- **Hardware addresses** are the same on every Exynos 7420.
- **Kernel addresses** are only right for the GPU772 `Image` (SHA-256 `39522f98…56df`). It has no KASLR, so they're the same after every start.
  Another kernel has the same functions at other places.

Converting, for GPU772: offset in the `Image` = kernel address − `0xffffffc000205000`. In the boot image, add `0x800`. RAM starts at physical
`0x40000000`, which is kernel address `0xffffffc000000000`.

## Hardware

| Address | |
|---|---|
| `0x10570000` | TOPC, clocks: PLL lock time `+0x14`, PLL control `+0x150`, selection `+0x214`, status `+0x414` |
| `0x10800000`, `0x10900000`, `0x10a00000`, `0x10b00000` | Memory controller (DREX), channels 0 to 3 |
| `0x10820000`, `0x10920000`, `0x10a20000`, `0x10b20000` | Signal interface (PHY), channels 0 to 3 |
| `0x10830000`, `0x10930000`, `0x10a30000`, `0x10b30000` | Traffic counters for everything but the CPUs, channels 0 to 3 |
| `0x10860000`, `0x10960000`, `0x10a60000`, `0x10b60000` | Traffic counters for the CPUs, channels 0 to 3 |
| `0x105c0000` | Power management. Status of the power domains: sound `+0x4004`, cameras `+0x4044` and `+0x4064`, display `+0x4084`, GPU `+0x4104`, modem link `+0x724` |

What is at which offset inside a PHY: [ram-interface.md](ram-interface.md#registers-of-the-signal-interface-phy). The ones that make the overclock:

| Register | Channel 0 | 1 | 2 | 3 | 1792 MHz | 1552 MHz |
|---|---|---|---|---|---|---|
| Write delay (OFFSETW) | `0x10820030` | `0x10920030` | `0x10a20030` | `0x10b20030` | `0x0505` | `0` |
| Read delay (OFFSETR) | `0x10820020` | `0x10920020` | `0x10a20020` | `0x10b20020` | `0x0303` | `0` |

**Write delay of each data line**, never written by us. Add the offset to the PHY address of the channel. Which offset belongs to which line is a guess:

| Lines | 0, 8 | 1, 9 | 2, 10 | 3, 11 | 4, 12 | 5, 13 | 6, 14 | 7, 15 |
|---|---|---|---|---|---|---|---|---|
| Write (WR_DESKEW) | `0x1f0` | `0x1fc` | `0x208` | `0x214` | `0x220` | `0x22c` | `0x238` | `0x244` |
| Read (RD_DESKEW) | `0x190` | `0x19c` | `0x1a8` | `0x1b4` | `0x1c0` | `0x1cc` | `0x1d8` | `0x1e4` |

Low byte: the first line, high byte: the second. So the weak lines 10, 13 and 15 of channel 2 would be the high bytes at `0x10a20208`, `0x10a2022c` and `0x10a20244`.

Offsets of the traffic counters: control `+0x4`, data read and written `+0x34` and `+0x38`, clock cycles `+0x48`. The cycle count against the system timer is
the "counted" speed that miflab prints.

**Power chip (S2MPS15)**, over the kernel's `sec_reg_read()` and `sec_reg_write()`: BUCK7 control `0x25`, voltage `0x26`. In steps of 6.25 mV from 300 or
400 mV, depending on the version of the chip. The module finds out which by comparing BUCK1 with `vdd_mif`.

**Commands to the RAM chips**, written to DREX `+0x10`, answers at DREX `+0x54`. Bit 20 selects the second chip:

| Value | |
|---|---|
| `0x09001000` | Read MR4, the heat level (bits 2:0) |
| `0x09011800` | Read MR14, the write reference |
| `0x00011800 \| value << 2` | Write MR14 |
| `0x002008b4` | Set MR2: read latency 32, write latency 14 |

## Kernel functions in GPU772

| Address | |
|---|---|
| `0xffffffc000843034` | `exynos7_devfreq_mif_set_freq()`, the speed change |
| `0xffffffc000840b1c` | `exynos7_devfreq_mif_preset()`, loads the timings |
| `0xffffffc000842fd8` | `exynos7_devfreq_mif_set_volt()` |
| `0xffffffc000844634` | `exynos7_devfreq_mif_target()`, called by devfreq |
| `0xffffffc000844a08` | `exynos7_devfreq_mif_probe()`, with `exynos7_init_mif_table()` compiled into it |
| `0xffffffc0008438cc` | `exynos7_devfreq_thermal_monitor()`, heat and refresh |
| `0xffffffc000844854`, `0xffffffc000844810` | Suspend and resume of the driver |
| `0xffffffc0008330bc` | `samsung_pll145xx_set_rate()` |
| `0xffffffc00021efb0` | `get_match_volt()`, the source of the 1000 mV |
| `0xffffffc0008350e4` | `exynos7420_cl_dvfs_start()` |
| `0xffffffc00027b55c` | `load_module()` |

## Kernel data in GPU772

| Address | |
|---|---|
| `0xffffffc001543800` | List of speeds: index, kHz, µV, 8 bytes each |
| `0xffffffc00153fe48` | PLL rows: rate (8 bytes), P, M, S, K |
| `0xffffffc0015413c0` | Timings for Samsung 6 and 8 Gb dies, 64 bytes per speed |
| `0xffffffc001541700` | PHY rows for Samsung RAM, 96 bytes per speed |
| `0xffffffc001541080` | Timings for Samsung 12 Gb dies |
| `0xffffffc001541be0`, `…1f20`, `…2260` | The same three for other makers |
| `0xffffffc001543280` | The driver's clocks: name and pointer |
| `0xffffffc001a36648` | Pointer to the driver's own structure, below |
| `0xffffffc001540530` | Zero's undervolt per speed, all 0 in this build |
| `0xffffffc001542758` | State of the heat rule, the RAM's levels at `+0x78` |
| `0xffffffc001547b90` | Highest speed allowed at the start |
| `0xffffffc001547b28` | Speed at start and for sleep |
| `0xffffffc001341830` | GPU rule: RAM limit from 700 MHz GPU clock on (1464000, 0 = none) |
| `0xffffffc001341920` | GPU table: RAM speed that each GPU speed asks for |
| `0xffffffc0015328b8` | The same for the big CPU cores |

Offsets in `struct devfreq_data_mif`, read out of the code:

| Offset | | Offset | |
|---:|---|---:|---|
| `0x08` | devfreq device | `0xc0` | PHY of channels 0 to 3 |
| `0x10` | Regulator `vdd_mif` | `0xe0` | Voltage and temperature monitors |
| `0x18` | Present voltage | `0x108` | RAM maker, 1 = Samsung |
| `0x28` | The driver's lock | `0x120` | Present speed |
| `0x70` | TOPC | `0x12c` | Density, 3 = 12 Gb dies |
| `0xa0` | DREX of channels 0 to 3 | `0x148` | Pointer to `set_freq()` |

## Every place the patch changes

Taken from [`kernel/mif/bake.py`](../kernel/mif/bake.py), which compares each one with the old value first.

**In both kernels:**

| Address | Old | New | |
|---|---|---|---|
| `0xffffffc00027ba38` | `cbz w21` | jump always | No check for Samsung's module signature (`lab/patch_lkmauth.py`) |
| `0xffffffc001341830` | 1464000 | 0 | GPU rule off |
| `0xffffffc000843bc8` | `sub w2, w26, #4` | `#6` | Heat rule from level 6 (`#5`, `#2` and +1 entry in Inferno 1.0) |
| `0xffffffc000843bd0` | `cmp w2, #3` | `#1` | The same |
| `0xffffffc000843bdc` | | +2 entries | The same, jump table |
| `0xffffffc0012c06fe`, `0xffffffc000a88078` | Insomniac Kernel Zero | Insomniac Inferno | Name |

**Only with a faster step:**

| Address | |
|---|---|
| The tables above | Rows 0 and 1: new speed, then 1552 MHz with Samsung's old level 0 |
| `0xffffffc000844b40` | `cbnz w0` to `cbnz x5`: level 0 keeps its own 900 mV instead of the domain's highest voltage |
| `0xffffffc000844884` | Sleep voltage from level 1 |
| `0xffffffc000844c9c` | Chips fused for 1464 MHz lose levels 0 and 1 |
| `0xffffffc0013418f4`, `0xffffffc001341920` and on, `0xffffffc0015328b8` | GPU and CPU ask for the new speed |
| `0xffffffc001547b90` | Highest speed at the start: 1552 MHz with `--capped` |
| `0xffffffc00020f340` | 400 bytes of new code in unused padding (`kernel/mif/cave.S`) |

**Calls that go to the new code:**

| Address | In | Now goes to |
|---|---|---|
| `0xffffffc000843394` | `set_freq()`, second preset | `new_preset`: **sets the delays, then goes on to Samsung's function** |
| `0xffffffc000844778`, `0xffffffc0008436fc`, `0xffffffc0008437c0` | `target()`, temperature notifier | `new_cl_stop` |
| `0xffffffc0008447a0`, `0xffffffc0008437ec` | The same | `new_cl_start_…`: automatic voltage stays off at the new step |
| `0xffffffc00084486c` | Suspend | `new_suspend`: down to 1552 MHz |
| `0xffffffc000844830` | Resume | `new_resume`: gives the old limit back |
| `0xffffffc000844ce8` | Probe | `new_opp_disable`: no new step on other RAM |

`0xffffffc001540564` is an unused word that holds the limit during sleep.

## The GPU steps and gradual throttling

From [`kernel/gpu/bake_gpu.py`](../kernel/gpu/bake_gpu.py) and [`kernel/heat/bake_heat.py`](../kernel/heat/bake_heat.py). What they do: [docs/gpu-and-heat.md](../docs/gpu-and-heat.md).

| Address | |
|---|---|
| `0xffffffc00106a8c0` | GPU PLL rows (`u64` rate, then P, M, S, K as `u32`), two new ones in front |
| `0xffffffc0013414d8` to `0xffffffc00106a9d0` | The driver's settings move to unused read-only space |
| `0xffffffc0013414e0` | The GPU table takes their place: ten rows of 48 bytes (was `0xffffffc001341900`, eight) |
| `0xffffffc0005376b4`, `…6c4`, `…6ec` | Three functions that point to the settings |
| `0xffffffc00053769c` | ASV table 12: 700 MHz is level 4 now |
| `0xffffffc00106a360`, `0xffffffc00106a4a0` | Zero's `volt_table` and `max_clock` files: ten rows, at most 1100 mV |
| `0xffffffc001540574`, `…578`, `…57c` | Owner's highest GPU speed, the chip's, the one at the start |
| `0xffffffc001540580` | The owner's voltage offsets, ten words |
| `0xffffffc00020f500` | New code: start-up, cold voltage, CL-DVFS levels, speed monitor, PLL wait, `/sys/kernel/gpu` |
| `0xffffffc00053c728`, `…af04`, `…b8c0`, `…af24`, `…b8e0`, `…afa4`, `…b964`, `0xffffffc000538b94` | Calls that lead to it |
| `0xffffffc0005379d0`, `0xffffffc0008331bc`, `0xffffffc000536ac0` | Speed monitor's divider, end of the PLL function, sysfs files |
| `0xffffffc00106adb0` | Data of the new sysfs files |
| `0xffffffc000207c90` | Throttling: `heat_guard()` |
| `0xffffffc0007b7344` to `…75dc` | Throttling: the rest, in the place of `step_wise_throttle()` |
| `0xffffffc00152fe08`, `0xffffffc0007ba198` | Pointer to the throttling function, hook in `exynos_tmu_read()` |
| `0xffffffc0015405c8` | Its 48 bytes of memory (up to beta 2 `…5a8`, which overlaps the voltages from the 11th GPU step on) |

`struct exynos_context` (GPU driver): table `0x60`, number of rows `0x68`, present level `0x6c`, load `0x70`, highest and lowest lock
`0x98` and `0x9c`, clock `0x10c`, voltage `0x110`, cold extra voltage `0x114`, highest clock `0x118`, its limit `0x11c`, lowest `0x120`,
first level with CL-DVFS `0x1a8`. `kbase_device` has the pointer to it at `0x1d50`, and `0xffffffc001700c18` points to that.

## The bad cell of the test phone

Physical `0x859e172a`, bit 4. Page `0x859e1000`, page frame 547297. For the error report as a 32-bit word: address `0x859e1728`, bit 20.
Only on this one phone, see the [test log](test-log.md#8-1943-to-2251-the-errors-at-stock-speed).
