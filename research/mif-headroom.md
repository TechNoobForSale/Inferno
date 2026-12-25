# MIF headroom on the SM-G928F (Exynos 7420): what the kernel controls, and where the limit is

Written 2026-12-24 by Claude for the Inferno project. Read-only analysis from before the first test.

> **What the tests changed later** (see [docs/findings.md](../docs/findings.md)): 1600 MHz was far from the end, 1920 MHz ran
> clean. The limit is the signal delays, not the voltage. The RAM supply can be reached after all (BUCK7 of the S2MPS15). RKP
> doesn't stop modules, and the PLL locks well above 3104 MHz.

Every reference is to the Samsung source at commit `7f951eb` ([fakemanoan/Samsung_Kernel_Sources](https://github.com/fakemanoan/Samsung_Kernel_Sources/tree/7f951eb62e6f80d131e4a94b604423d6c055a271)) or to the GPU772 kernel image (SHA-256 `39522f98…56df`, offsets relative to the kernel payload, link base `0xffffffc000205000`). I checked GPU772's MIF rows byte for byte against the source rows quoted below (DREX rows 0–1 at `0x133c3c0`, PHY rows 0–1 at `0x133c700`, OPP row 0 at `0x133e800`, PLL row 0 at `0x133ae48`).

## 1. The kernel, not firmware, performs every MIF frequency change

Unlike Snapdragon (RPM/AOP) or newer Exynos parts (ACPM firmware with ECT tables), the 7420 kernel driver does the whole DRAM frequency switch itself, in [`exynos7_devfreq_mif_set_freq`](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/drivers/devfreq/exynos7420_bus.c#L4862-L4999):

1. It moves the memory clock to the BUS0 "switching" PLL (L4950) and programs timing set 1 for that safe level.
2. With the DRAM on BUS0, it relocks `mif_pll` to twice the target (L4977). The 145xx `set_rate` spins until the lock bit is set ([clk-pll.c L767–L780](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/drivers/clk/samsung/clk-pll.c#L740-L783)). The lock time is P × 150 reference cycles, which is 18.75 µs for P = 3.
3. [`exynos7_devfreq_mif_preset`](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/drivers/devfreq/exynos7420_bus.c#L4410-L4560) loads timing set 0 for the target. For each of the four channels, it writes:
   - **The DREX timing registers:** TimingRfcPb, TimingRow, TimingData, TimingPower and RdFetch.
   - **Training controls:** the hardware periodic training registers (Train_Timing, Hw_Ptrain_Period, Hwpr_Train_Config/Control).
   - **The LPDDR4 PHY DVFS registers.**
   - **LPDDR4 mode registers through DIRECTCMD:** MR13 (frequency set point select: `0x50` for set 1, `0x90` for set 0, L4490 and L4547), then MR2 (read/write latency), MR22 and MR11 (ODT). The MR14 write is commented out.
4. It switches back to `mif_pll` (L4986) and waits for the pause and mux handshakes.

DREX timing sets 1 and 0 map onto the LPDDR4 frequency set points FSP1 and FSP0. The kernel therefore already does what a DRAM frequency change needs, including new latency codes, and the whole switch finishes in well under a millisecond. All callers hold `data->lock` ([exynos7_bus_mif.c L106–L151](https://github.com/fakemanoan/Samsung_Kernel_Sources/blob/7f951eb62e6f80d131e4a94b604423d6c055a271/drivers/devfreq/exynos7_bus_mif.c#L93-L164)).

## 2. What is retrained on a switch, and what is not

**Done automatically at runtime (source facts, functions inferred from register names):**
- **Hardware periodic training** is enabled in the rows for levels 0–3 (`Hwpr_Train_Config` `0x01010101`, `Hwpr_Train_Control` `0x3`) and disabled at level 4 and below.
- **The PHY's DQS gate re-training** runs on the switch. The source comment at L4956 says the voltage is set early so it happens at the right voltage.
- **The SoC-side read Vref is reused, not retrained.** It is read back from `PHY_ZQ_CON9`, where the bootloader's training left it (L4436–L4439), and copied into both sets.

**Not done by the kernel:**
- Periodic write training (`PERIODIC_WR_TRAIN 0`, L3637).
- DQS oscillator compensation (`DQS_OSC_UPDATE_EN 0`, L3636).
- CA training, write leveling and DRAM VrefDQ training (MR14 is never written).
- MR1 (nWR) and MR3/MR12.

All of those keep the values the bootloader trained and wrote at boot. A full retraining sequence needs the memory to be idle, so it runs from on-chip SRAM in the bootloader. The kernel runs out of the same DRAM, so it can't run one. No multi-second "retrain freeze" exists on this platform.

Samsung signs the bootloader and the SoC only boots a signed one. The only public Exynos BootROM unsigned-code bug, [exynos-usbdl](https://fredericb.info/2020/06/exynos-usbdl-unsigned-code-loader-for-exynos-bootrom.html), covers the 8890 and 8895, not the 7420. The fake S26 Ultra's approach, a modified preloader that retrains at each boot, has no equivalent here. The headroom is whatever margin the boot-time training leaves at the higher clock.

## 3. The DRAM's own rating and the LPDDR4 latency bands

- The phone's DRAM is Samsung LPDDR4 with 8 Gb dies (GPU772 boot log: `LP4_SEC`, `LP4_8Gb_Die`, see [gpu772-map.md](gpu772-map.md)).
- The Note 5, which shares the platform, uses [K3RG2G20BM-DGCH](https://www.techinsights.com/blog/samsung-galaxy-note-5-teardown). Samsung lists the same-generation [K4F6E304HB-MGCH](https://static6.arrow.com/aropdfconversion/817bb2c490e9336379c57fbe4dc8ce19ade99e16/pgurl_k4f6e304hb-mgchia3107.pdf) at 3200 Mbps, so the "CH" suffix means LPDDR4-3200, a 1600 MHz clock. The S6 edge+ part itself is not confirmed.
- Samsung's LPDDR4 datasheet ([K4F6E3S4HM](https://community.nxp.com/pwmxy87654/attachments/pwmxy87654/imx-processors/188157/2/K4F6E3S4HM-MGCJ_200F_10x15_.pdf), Table 4) gives MR2 code `101b` as RL 28/32, WL 14 (set A), nWR 30, **up to 1600 MHz**. Code `110b` covers up to 1866 MHz with RL 32/36, WL 16 and nWR 34.
- Samsung's top two rows (1552 and 1464) write MR2 = `0x2D`, which is RL code `101b` and WL code `101b`. The 1264 row writes `0x24` (code `100b`, up to 1333 MHz). The table follows the JEDEC bands exactly.
- **Up to 1600 MHz, no DRAM mode register changes.** Latency codes, nWR, ODT and the PHY's read-latency field (`0x20` = 32 in PHY_DVFS_CON1 for both top rows) all stay the same.
- **Above 1600, three things change at once.** MR2 must change (the kernel can do that). MR1 nWR would need 34 but stays at the bootloader's value, because the kernel never writes MR1. And the DRAM runs past its rating. That is a much larger step.

## 4. The 1552 MHz timing row must be recomputed, not reused

The DREX row fields decode in units of 4 DRAM clocks. I inferred this from consistency, because no public DREX manual exists. With this layout, Samsung's rows reproduce the JEDEC minimums at every level I checked: tRFCab 180 ns and tRFCpb 90 ns (8 Gb dies), tWR 18 ns, tWTR 10 ns, tRTP 7.5 ns, tFAW 40 ns and tXSR = tRFCab + 7.5 ns (with +1 tick). Examples:

| Level | Tick | tRFCpb | tRFCab | tWR | tXSR |
|---|---:|---:|---:|---:|---:|
| 1552 | 2.577 ns | 35 = 90.2 ns | 70 = 180.4 ns | 7 = 18.0 ns | 74 = 190.7 ns |
| 1464 | 2.732 ns | 33 = 90.2 ns | 66 = 180.3 ns | 7 = 19.1 ns | 70 = 191.3 ns |
| 1264 | 3.165 ns | 29 = 91.8 ns | 57 = 180.4 ns | 6 = 19.0 ns | 61 = 193.0 ns |
| 836 | 4.785 ns | 19 = 90.9 ns | 38 = 181.8 ns | 4 = 19.1 ns | 41 = 196.2 ns |

Because Samsung rounds to the nanosecond, the 1552 row run at 1600 MHz would violate:
- tRFCpb: 87.5 ns, below 90
- tRFCab: 175 ns, below 180
- tWR: 17.5 ns, below 18
- tRC: 62.5 ns, below 63
- tXSR: 185 ns, below 187.5

Those are refresh and write-recovery violations, which show up as temperature-dependent, silent corruption. Each frequency step needs its own row.

One oddity: Samsung's 1552 row has tRP = 8 ticks (20.6 ns). That meets tRPpb (18 ns) but is 0.4 ns short of tRPab (21 ns). Every lower row meets tRPab. The rows below use tRPab.

### Candidate rows (rule: JEDEC minimum, rounded up, keeping Samsung's extra margins)

| Target | PLL (P/M/S) | TimingRfcPb | TimingRow | TimingData | TimingPower | RdFetch | PHY_DVFS_CON3 set1/set0 |
|---|---|---|---|---|---|---|---|
| 1552 (stock) | 3104 (3/388/0) | `0x2323` | `0x46588652` | `0x4732BBE0` | `0x404A0336` | `0x4E03` | `0x0860E000` / `0x0400060E` |
| 1568 | 3136 (3/392/0) | `0x2424` | `0x47598652` | `0x4832BBE0` | `0x404B0336` | `0x5003` | `0x08620000` / `0x04000620` |
| 1584 | 3168 (3/396/0) | `0x2424` | `0x48598652` | `0x4832BBE0` | `0x404C0336` | `0x5103` | `0x08630000` / `0x04000630` |
| 1600 | 3200 (3/400/0) | `0x2424` | `0x48598692` | `0x4832BBE0` | `0x404C0336` | `0x5103` | `0x08640000` / `0x04000640` |

How these rows were filled:
- **Copied from the 1552 row:** every other DREX field (training, MR13/MR2/MR22/MR11/MR14 words) and the other PHY fields.
- **RdFetch:** its meaning is unknown, but Samsung's values all sit near 200 ns (78 × 2.577, 74 × 2.732, 64 × 3.165, 42 × 4.785), so it is scaled as a ~200 ns constant plus one tick.
- **PHY_DVFS_CON3:** its 12-bit field holds the level's frequency in MHz (1550, 1464, 1264, …), so it gets the new frequency.

**Open risks:**
- **PLL:** 3104 MHz is the highest VCO setting in any Samsung PLL1450x table (MIF 3104, Atlas 2496). 3136–3200 is beyond what Samsung uses, and the PLL's VCO limit is not public. The lock bit is the proof. If the PLL never locks, `set_rate` spins forever while the DRAM sits on the safe BUS0 clock. MIF scaling then freezes until a reboot, without corrupting memory.
- **Voltage:** two separate rails. **VDD_MIF** (the SoC memory controller and PHY) is kernel-owned through the `vdd_mif` regulator (`exynos7_bus_mif.c:383`, `regulator_set_voltage` at `exynos7420_bus.c:4571`), so the tuning module gets a per-step VDD_MIF slider. It is 806.25 mV at 1552 on this phone (the user's −31.25 mV undervolt), 837.5 mV in ASV group 8. Start a higher step at 837.5 mV, hard-cap around 900 mV. Since the DRAM dies are not retrained, the limit above 1600 is PHY/controller margin, which is what VDD_MIF buys. The **DRAM die rails** (VDD1/VDD2/VDDQ) are fixed PMIC (S2MPS) rails with no kernel regulator handle — a module cannot change them; that would need direct PMIC register writes, a larger later step.
- **Gain:** 1600/1552 is +3.1% peak bandwidth, the last fully in-spec step. The user has asked not to stop there: the module steps past 1600 in 16 MHz increments and stops at the first RAM-test error or PLL that won't lock. Above 1600 is exploratory for the reasons in §3.

## 5. Trying speeds without reflashing: one patched kernel, then modules

From GPU772's kallsyms (66,077 entries) and a disassembly of `load_module`:
- **Module loading is built in:** `load_module`, `sys_init_module` and `sys_finit_module` are present.
- **Samsung module authentication IS present.** `CONFIG_TIMA_LKMAUTH=y`. The `lkmauth()` function is inlined into `load_module` (the TrustZone/MobiCore `mc_open_device`, `mc_map`, `mc_notify`, `mc_wait_notification` call chain is visible at kernel offset `0x766xx`–`0x76a5c`). The result is checked at `0x76a38` (`cbz w21, …`): a non-success return takes the `-ENOEXEC` path and the module is refused. An unsigned `.ko` therefore does **not** load on stock GPU772. (An earlier note here claimed no authentication — that was wrong; the name doesn't appear as a symbol because the compiler inlined it.)
- **No symbol version checks:** the `__kcrctab` sections are empty, so `MODVERSIONS` is off.
- **No module signature:** `CONFIG_MODULE_SIG` is off (the TrustZone check is Samsung's replacement for it).
- **`kallsyms_lookup_name` is exported.**
- **RKP is present**, but it protects credentials and page tables, not the driver's `.data`. Whether RKP lets an out-of-tree module *execute* is unproven; the read-only probe tests that.

So the route is **one** flashed kernel that skips the `lkmauth` result check (force the `0x76a38` branch to the success path), after which any correctly-built `.ko` loads with no further flashing. The user has approved this one-time flash and asked to leave the check off in the lab kernel.

The vermagic a module must carry is `3.10.61SmokkieKERNEL_v2 SMP preempt mod_unload aarch64` — confirmed matched by a test module built against the Samsung tree (`7f951eb`, `nobleltebmc_00_defconfig`) with the LineageOS GCC 4.9 aarch64 toolchain, `CONFIG_TIMA_LKMAUTH` and `LOCALVERSION_AUTO` off. `struct module` is 0x220 bytes in that build. 3.10 has no KASLR, so the MIF tables sit at link address + offset, and a module can verify every byte before it touches anything.

**A lab module could run the whole loop from a root shell:**
1. Refuse to load unless the table bytes match GPU772.
2. Under `data->lock`, swap the 1552 level's PLL row, DREX row, PHY row and voltage for a candidate row.
3. Force a level change.
4. Read back MIF_CON/SEL/STAT and every channel's active DREX timing registers.
5. Restore the stock rows when unloaded or on any reboot.

Nothing is written to storage and nothing loads at boot. The module's own readback would also replace the untested PLL readback image (`pll-readback` branch, r1).

**Main build risk:** without symbol versions, `struct module` in our build must match the Smokkie layout exactly. A mismatch crashes on `insmod`, which means one reboot back to stock. The first test should be a module that only reads.
