# Inferno · Exynos 7420 MIF

## First coordination round

Codex owns orchestration and implementation. ChatGPT Web maintains the original kernel history. Gemini gathers reference material. Claude reviews engineering assumptions and will package reviewed changes. The device owner handles testing and recovery. Use the existing Brave threads and send only new evidence or a specific unresolved question.

The target is the SM-G928F zenlte rev009 running SmokkieROM V4. The preferred baseline is Insomniac Kernel Zero GPU772, a binary modification of SmokkieKERNEL v2. The project records reproducible builds from a private boot backup at patch revision d4c41648. [Provenance](https://github.com/TechNoobForSale/Insomniac-Kernel-Zero/blob/ea9540f5f9bee58c238cfd3b6df7c1b83051b74b/PROVENANCE.md) · [Validation and hashes](https://github.com/TechNoobForSale/Insomniac-Kernel-Zero/blob/ea9540f5f9bee58c238cfd3b6df7c1b83051b74b/VALIDATION.md)

## Evidence

- ChatGPT Web reports MIF ASV group 8, 12 exposed rates and a 1552 MHz driver ceiling. Historical evidence includes live frequency and nonzero residency. The 348 MHz row had zero residency and was absent from available_frequencies. Original logs and a current device capture are pending.
- Claude identified the need for independent clock evidence. Check the selected parent and divider alongside PLL configuration and active memory timing. Historical regulator readings alone cannot establish the applied rate.
- Gemini could not inspect the pinned files. Codex checked the build selection and driver directly. The Samsung reference defines 13 rows from 1552 to 100 MHz and disables index 8 (348 MHz). Additional top-level exclusions depend on configuration and chip data. [Makefile](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/drivers/devfreq/Makefile) · [OPP table](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/drivers/devfreq/exynos7420_bus.c#L3313-L3327) · [Exclusions](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/drivers/devfreq/exynos7_bus_mif.c#L260-L298)
- The reference driver selects an intermediate clock, requests twice the target rate at the MIF PLL (3104 MHz for 1552 MHz), presets timing set 0, selects the target PLL and waits for the switch. The request alone establishes no measured clock. [Transition implementation](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/drivers/devfreq/exynos7420_bus.c#L4862-L4991)

## GPU772 binary map

The [v1.0.0 image](https://github.com/TechNoobForSale/Insomniac-Kernel-Zero/releases/tag/galaxys6edge%2B) is saved alongside this log as `Insomniac-Kernel-Zero-G928F-GPU772.img`. Both digests match the [GPU772 manifest](https://github.com/TechNoobForSale/Insomniac-Kernel-Zero/blob/ea9540f5f9bee58c238cfd3b6df7c1b83051b74b/layout-772.json).

| Component | Bytes | SHA-256 |
|---|---:|---|
| Android boot image | 29,360,128 | `958e9060584b583f468a1db85a363489af9b4ed73df502e8a54570e5833ed26c` |
| ARM64 kernel | 21,056,828 | `39522f98cd6716174ee1d30a898b82515e8f8298ef7a9c6b539c8a785fc756df` |

All offsets below are hexadecimal relative to the kernel payload. Add `0x800` for the boot file offset. The linked address base is `0xffffffc000205000`, checked against direct branch destinations and profile pointers. The kernel contains 66,077 kallsyms entries with addresses at `0xba1700`, compressed names at `0xc22900` and tokens at `0xcea000`. The comparisons use Samsung reference commit `7f951eb62e6f80d131e4a94b604423d6c055a271`.

### Request and observation paths

| Kernel offset | GPU772 evidence |
|---|---|
| `0x133e800` | 13 operating points, 24 bytes each. Index, frequency in kHz and initial voltage fields match the reference. The initial 900000 µV fields precede runtime voltage selection. |
| `0x63fa08` | Probe loads the frequency at table offset `0xc8` (row 8, 348 MHz) at `0x63fcdc` and calls `opp_disable` at `0x63fce8`. |
| `0x1342b28` | MIF profile points to target `0x63f634` and status `0x63f574`. Its initial get_cur_freq slot at +0x20 is zero. |
| `0x63a128` | Generic show_freq tries get_cur_freq and otherwise loads previous_freq at `0x63a174`. MIF status reads that same field at `0x63f5ac`. Treat cur_freq and residency as driver evidence. |
| `0x63f3b8` | MIF init stores set_freq at object offset +0x148. The target routine resolves operating point indices and calls through that slot at `0x63f790`. |
| `0x63e034` | set_freq calls preset with timing set 1 at `0x63e298` and switches to the intermediate parent at `0x63e2d0`. |
| `0x63e368` | Computes table address with a 24-byte stride. Multiplies the selected kHz value by 2000 and calls clk_set_rate at `0x63e384`. The next instruction overwrites the return value. |
| `0x63e394` | Presets target timing set 0, updates HPM divider, selects target parent at `0x63e3a8`, then calls the pause and mux wait routines. |

[Devfreq readout](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/drivers/devfreq/devfreq.c#L774-L786) · [MIF profile](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/drivers/devfreq/exynos7_bus_mif.c#L217-L225) · [Callback registration](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/drivers/devfreq/exynos7420_bus.c#L5821)

### PLL ceiling

The clock descriptor contains the mif_pll name pointer at `0x1406f28` and table pointer at `0x1406f78`. All 19 rate rows at `0x133ae48` and the zero terminator match Samsung. All 13 operating points have corresponding doubled rates. The highest row is 3,104,000,000 Hz with P=3, M=388, S=0. [Rate table](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/drivers/clk/samsung/clk-exynos7420.c#L712-L733) · [MIF descriptor](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/drivers/clk/samsung/clk-exynos7420.c#L874-L877)

The 145xx operations table pairs samsung_pll_round_rate at `0x62da48` with samsung_pll145xx_set_rate at `0x62e0bc`. The rounding loop returns the first descending row at or below the request, falling back to the last row. Any request above 3104 MHz through this table rounds to 3104 MHz. Raising the devfreq label alone could therefore overstate the actual clock. [Rounding logic](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/drivers/clk/samsung/clk-pll.c#L33-L51)

### Memory timing selection

The preset function at `0x63bb1c` branches on vendor and density. All 13 rows of each array below match the indicated reference data with DMC_DQS_MODE2, L6_RL_WL_DECREASE enabled, MR11_DRAM_DQ_ODT=0, dvfs_dqs_osc_en=0 and dvfs_offset=0. These values reproduce the bytes. The active device branch still needs a runtime observation. [Table definitions](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/drivers/devfreq/exynos7420_bus.c#L3680-L3994) · [Selection](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/drivers/devfreq/exynos7420_bus.c#L4410-L4434)

| Array | SEC | Non-SEC | Bytes per row |
|---|---|---|---:|
| DREX 12 Gb die | `0x133c080` | `0x133cbe0` | 64 |
| DREX other density | `0x133c3c0` | `0x133cf20` | 64 |
| PHY | `0x133c700` | `0x133d260` | 96 |
| VTMON shared | `0x9602f8` | `0x9602f8` | 8 |

## Read-only phone capture · 2026-12-20

ADB reported the port's SM-G955F model. Bootloader G928FXXU5CVG1, the Exynos7420 ZEN LTE EUR mPOP device tree, Android 7.0 API 24 and kernel 3.10.61-Insomniac Kernel Zero identify the target. SHA-256 of the BOOT partition matched the full GPU772 image above. Both MIF sysfs paths resolve to the same device.

### Voltage selection

The current asv_summary and all 13 per-level VDD_MIF records in asv_group report group 8. The generic domain header says 0. The retained last_kmsg fuse report gives table version 15, packed MIF group 2184 (0x888), SSA0 enabled with MIF code 6 and SSA1 disabled. These historical fields reproduce every live ASV row.

In GPU772, cal_get_volt selects the v15 MIF table at `0x89e800` with 68-byte rows, loads the group column and takes the greater of the table and SSA voltages at `0x1be08`. The SSA0 calculation at `0x1b0cc` yields 550000 + 6 × 25000 = 700000 µV for the applicable low levels. MIF probe calls get_match_volt at `0x63fb30`, falls back to the initial value on zero, stores the result and calls opp_add at `0x63fb6c`.

| MIF MHz | Group 8 table µV | Live ASV µV | Active volt_table µV |
|---:|---:|---:|---:|
| 1552 | 837500 | 837500 | 806250 |
| 1464 | 800000 | 800000 | 768750 |
| 1264 | 768750 | 768750 | 737500 |
| 1026 | 743750 | 743750 | 712500 |
| 836 | 725000 | 725000 | 693750 |
| 635 | 681250 | 700000 | 668750 |
| 543 | 668750 | 700000 | 668750 |
| 418 | 600000 | 700000 | 668750 |
| 348 | 600000 | 700000 | disabled |
| 259, 167, 133, 100 | 600000 | 700000 | 668750 |

All 12 exposed rows are 31250 µV below ASV. The capture represents an undervolted configuration. With simple_exynos and limits of 100–1552 MHz, sequential cur_freq / vdd_mif / cur_freq reads returned 1552000 / 806250 / 1552000 and 1026000 / 712500 / 1026000 in kHz and µV. The regulator and driver readings agree at both points.

### DRAM and clock evidence

The retained boot log reports 4G. All eight temperature-level nodes across four channels returned 1. GPU772 reads MR5 at initialization and stores the vendor nibble at data +0x108 (`0x63f280`). It extracts MR8 density bits at `0x63f2f4` and stores the decoded value at data +0x12c (`0x63f39c`). The vendor and density messages were absent from the retained log windows. Capture early boot lines containing DEVFREQ(MIF), LP4_SEC, LP4_Non_SEC and mem_density on the next normal boot. [Samsung initialization](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/drivers/devfreq/exynos7420_bus.c#L5693-L5801)

The inspected kernel exposes no clk_summary or equivalent MIF clock readback through the surveyed debugfs and sysfs paths. Clock rate and parent trace events were disabled. Independent applied-rate verification still requires simultaneous observation of PLL configuration, selected parent and divider. The running image and settings were left in place.

## Normal reboot capture and PLL review

The next boot confirmed ASV table 15 at 0.257 s. At 2.294 s the MIF driver logged `LP4_SEC`, density code 2, `LP4_8Gb_Die` and `f_val: 0`. This selects Samsung LPDDR4 with 8 Gb dies, the SEC DREX array at `0x133c3c0` and the SEC PHY array at `0x133c700`. These offsets identify the source arrays selected by the driver. Active hardware timing still needs readback.

Claude suggested sampling after the target mux wait. GPU772 calls that wait at `0x63e3b8` and resumes at `0x63e3bc`. The same helper also runs during intermediate switching. Its timeout path logs and returns, so check TOPC +0x0414 bits 27:24 for zero before accepting the target sample. The binary contains no register_kprobe or register_kretprobe symbol. A sampling mechanism remains to be validated.

The GPU772 clock descriptor at `0x1406f38` agrees with Samsung's TOPC offsets for MIF_LOCK (+0x0014), MIF_CON (+0x0150), mux selection (+0x0214) and status (+0x0414). For each completed transition, verify PLL enable, lock status and P/M/S, selected parent, effective divider and active DREX timing across all channels. At 1552 MHz the expected P/M/S is 3/388/0. Reject inconsistent or unsettled samples. No live PLL measurement was taken. [Clock definitions](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/arch/arm64/mach-exynos/include/mach/regs-clock-exynos7420.h) · [Mux wait](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/drivers/devfreq/exynos7420_bus.c#L4354-L4367)
