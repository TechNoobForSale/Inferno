# The crossbar between CPU, GPU and RAM

All traffic to the RAM passes the block CCORE. Its clock, `aclk_ccore_532`, is set by the RAM driver, one entry for each RAM level
(`aclk_ccore_532[]` at `0xffffffc001543c38`, used by `exynos7_devfreq_ccore_set_freq()`):

| RAM, MHz | 1812 and 1552 | 1264 | 1026 | 836, 635 | 543 | 416 |
|---|---|---|---|---|---|---|
| Crossbar, MHz | 532 | 468 | 400 | 334 | 266 | 200 |
| Source | CCI_PLL | MFC_PLL | BUS0_PLL / 4 | BUS1_PLL / 2 | CCI_PLL / 2 | BUS0_PLL / 8 |

So the faster RAM never got a faster crossbar. The lab log of 25 December already shows the limit (GPU at 772 MHz):

| RAM, MHz | Crossbar, MHz | GPU writes, GB/s | Bytes per crossbar clock |
|---|---|---|---|
| 1264 | 468 | 13.6 | 29.1 |
| 1464 | 532 | 15.4 | 28.9 |
| 1552 | 532 | 15.6 | 29.3 |
| 1872 | 532 | 15.8 | 29.7 |

A GPU at 600 instead of 772 MHz wrote just as fast. Reads (17.7 to 18.9 GB/s) hardly follow the RAM either, but they are above 32 bytes per clock, so
the crossbar alone doesn't explain them yet **[?]**.

**668 MHz (+25.6 %) needs no other PLL setting:** BUS1_PLL is set to 668 MHz at all times. Linux switches it off while nobody uses it (seen on the phone on 29 December, MFC_PLL too), and Samsung's driver moves
a clock to a PLL without waiting until it is steady, so the module switches BUS1_PLL on first, waits, and keeps it on while 668 is chosen. And the kernel even contains a source entry for it (`0xffffffc001543f28`) that no
level uses. Only the switch in front of CCORE moves, no clock of the camera, display or storage. Speeds in between would need another setting of CCI_PLL, which the
INT levels 560, 550, 334 and 266 use too. The supply is probably VDD_MIF, because the RAM driver changes the crossbar and that voltage in a fixed order **[?]**. Samsung runs
532 MHz at 800 mV already (RAM at 1464), at 1812 it is 900 mV.

- `crossbar.c`: module with `/proc/crossbar`. 600 MHz from MFC_PLL while the RAM is at its highest level and nobody else uses that PLL, see
  [below](#600-mhz-from-mfc_pll). For tests it also takes 608 to 656 MHz, 8 MHz apart. `cat` shows for how much of the time that speed really held and who else used the PLL. On a kernel
  that does it by itself it changes nothing and only measures.
  The module that made the measurements on this page is the one of commit 7cbdabe: it took 400, 468, 532 or 668 MHz (or 536 to 664 from a slower BUS1_PLL) and
  up to 937.5 mV on `vdd_mif`. For tests only, because it slowed the display and the storage down.
- `crosswatch.c`: read-only module with `/proc/crosswatch`. Looks every 2 ms who uses BUS1_PLL besides the crossbar and what the crossbar runs at (`echo 1`, play, `echo 0`, `cat`).
  `test_crosswatch.py` runs it in the emulator.
- `buslab.c`: GPU and CPU speed for each setting of RAM, crossbar and INT, in turns, with a check of the copied data. `buslab 8 1812:532 1812:600 1812:632` compares the new speeds (72 s).
- `test_crossbar.py Image kallsyms.txt crossbar.ko [steps [seed]]`: the module in an emulator, on the kernel's complete clock tree and next to a second kernel without it.
  `test_buslab.c`: the tool on a pretend phone.

## On the phone, 29 December: the crossbar is the limit

GPU 772 MHz, 8 rounds with the settings in turns, 0 wrong data. Changes against RAM 1812, crossbar 532, INT 400:

| | Base | Crossbar 468 (-12.0 %) | Crossbar 400 (-24.8 %) | RAM 1552 | RAM 1264, crossbar 468 | INT 560 |
|---|---|---|---|---|---|---|
| GPU read, GB/s | 12.85 | -12.0 % | -24.8 % | 0.0 % | -12.3 % | 0.0 % |
| GPU write, GB/s | 10.03 | -11.5 % | -24.2 % | 0.0 % | -11.8 % | 0.0 % |
| GPU copy, GB/s | 7.67 | -7.8 % | -18.9 % | -5.5 % | -19.1 % | +0.2 % |
| CPU read, GB/s | 11.19 | -10.7 % | -23.3 % | 0.0 % | -11.3 % | -0.3 % |
| CPU write, GB/s | 10.62 | -11.2 % | -23.8 % | -1.5 % | -14.6 % | +0.1 % |
| CPU copy, GB/s | 17.01 | -6.0 % | -16.7 % | -7.9 % | -21.3 % | -0.2 % |
| CPU delay, ns | 218.2 | +3.1 % | +7.6 % | +0.7 % | +5.4 % | +0.1 % |

- Reads and writes of GPU **and** CPU follow the crossbar one to one and hardly notice the RAM. Copies need both.
- INT does nothing for CPU and GPU, it stays at stock.
- The absolute numbers are lower than those of `lab/mif` (GPU write 10.0 instead of 15.6 GB/s at the same clocks), the reason is not known. So the 29 bytes per clock above depend on the
  test, only the proportions count.
- The CPU may have run at the user's own clocks (2100 / 1500) instead of the test's 1600 / 1200 MHz.

### 668 MHz

Same evening, RAM 1812 at 900 mV, GPU 772, 8 rounds in turns, 56 to 73 °C, **0 wrong data**:

| | 532 | 668 (+25.6 %) | |
|---|---|---|---|
| GPU read, GB/s | 13.06 | 16.07 | +23.1 % |
| GPU write, GB/s | 10.02 | 12.41 | +23.9 % |
| GPU copy, GB/s | 7.67 | 8.32 | +8.1 % |
| CPU read, GB/s | 11.19 | 12.69 | +13.4 % |
| CPU write, GB/s | 10.63 | 12.63 | +18.8 % |
| CPU copy, GB/s | 16.97 | 17.49 | +2.6 % |
| CPU delay, ns | 214.8 | 208.5 | -3.8 % |

About one minute in total, so this says nothing about stability yet. 3DMark, camera and sleep are open.

**First Slingshot at 668 MHz, 18:38: the phone restarted by itself** with the bright LED, like in the GPU crashes of 26 December (the chip stopped answering). GPU 772 MHz at 819 mV (-43 mV), powered from
a PC's USB port, weak battery. The log ends 16 s after the start, so it says nothing. Not settled yet whether it was the GPU's voltage, the battery or the crossbar. One difference to `buslab`:
INT was held at 400 MHz there. In a game it can fall to 100, because the GPU's request for INT is switched off in Samsung's source (`GPU_PMQOS_INT_DISABLE`).

More Slingshot runs the same evening, all with a restart (not a full power-off) after each crash:

| Time | Crossbar | GPU 772 at | Held | Result |
|---|---|---|---|---|
| 18:38 | 668 | 819 mV, PC's USB port | | restart with bright LED |
| 18:44 | 668 | 830 mV, charger | | got much further, then off (offline charging), no freeze seen |
| 18:47 | 668 | 862.5 mV (stock) | | froze, the earliest of all |
| 18:51 | 668 | 862.5 mV | INT from 400, RAM at 1812 | froze |
| 18:57 | **532** | 862.5 mV | RAM at 1812, no module | **passed** |
| 19:04 | 668 | 862.5 mV | INT from 560, RAM at 1812 | froze |
| 19:08 | 668 | 862.5 mV | **VDD_MIF at 937.5 mV**, INT from 400, RAM at 1812 | froze |
| 19:18 | **600** | 862.5 mV | INT from 400, RAM at 1812, 900 mV | **passed, first try** |

So **668 MHz at 900 mV is the cause**, not the GPU's undervolt, not the changes between RAM levels. The clean minute in `buslab` did not show it, only 3DMark did. More voltage on
VDD_MIF (937.5 mV, read back) did not help either.

Ideas that are still open: the clock source (BUS1_PLL instead of CCI_PLL, 536 MHz from BUS1_PLL would show it), or the bridges at the ends of the GPU's and CPU's road, which run with the
crossbar's clock but maybe on the GPU's or CPU's own voltage. `buslab` holds GPU and CPU at a high clock and so at a high voltage, 3DMark does not.

INT at 400 has only 725 mV on this chip and 806 mV at 560 (Samsung's table, group 8), so holding INT at 400 did not rule out VDD_INT as the crossbar's supply. The run with
INT at 560 did: it froze as well (the voltage itself was not read back).

The owner's first choice was 600 MHz for the kernel (GPU score unchanged, CPU score a little up). **After the clean run at 632 MHz it became 632** ([below](#on-the-phone-29-december)).
648 MHz was not tried ("flying too close to the sun"), so the edge is somewhere between 632 and 668.

## Who else needs BUS1_PLL

`crosswatch`, 29 December 19:31, a whole Slingshot run with the crossbar at 600 MHz (slowed BUS1_PLL) and the RAM at 1812 MHz, 224 s:

| BUS1_PLL used by | Part of the time |
|---|---|
| anybody besides the crossbar | **41.2 %**, 1836 times, up to 10 s in one piece |
| display: `sclk_decon_int_eclk`, `sclk_decon_ext_eclk` | 39.0 % |
| display: `aclk_disp_400` | 38.1 % |
| display's scalers: `aclk_vpp0_400`, `aclk_vpp1_400` | 35.6 % |
| **storage: `sclk_ufsunipro20`** | 4.2 % |
| internal memory: `aclk_imem_200` | 0.0 % |

The storage was missing in the list made from the source: its switch is set by the bootloader and is in none of Samsung's level tables. So a slower BUS1_PLL would slow down
the display and the storage, and giving it back every time would take 600 MHz away for 41 % of a game. **The owner's decision: nobody gets a slower clock, the storage least of all.** BUS1_PLL stays
as Samsung made it, and the kernel patch of commit 7cbdabe (never on a phone) is not used. INT was held at 400 MHz or more during that run, by our own command.

## 600 MHz from MFC_PLL

The fourth source of the crossbar is MFC_PLL, 468 MHz, made for the video decoder. It is the same kind of PLL as BUS1_PLL and CCI_PLL (`pll_1452x`). The owner's bootloader sets it to
24 MHz x 117 / 3 / 2 (Samsung's source says 234 / 6 / 2, the same speed). With P = 3 it can go up in steps of 8 MHz: 600 MHz is 24 x 75 / 3, the setting that Samsung uses for the GPU's PLL. It is
switched off most of the time. Who uses it, by Samsung's tables, by a walk through all 972 clocks, and by the phone:

| | when |
|---|---|
| **storage: `sclk_phy_fsys1_26m`** | 26 MHz (468 / 18) for the UFS link, about 3 % of the time, a few times per second. Set by the bootloader, so again in none of Samsung's tables |
| display's scalers (VPP) | INT 266, 200, 100 (234, 156, 117 MHz) |
| video codec | INT 560 |
| scaler (MSCL) | INT 550 |
| camera and ISP blocks | some levels |
| the crossbar itself | RAM 1264 |
| video decoder's own clocks (`sclk_mfc_pll_b`, `dout_sclk_mfc_pll`) | seen once at 632, 0.0 % |
| 72 switches could choose it | nobody else does |

- **Nobody ever gets another speed than 468 MHz.** The kernel has to switch the PLL on for its first user (`clk_enable()`). At that point the crossbar goes back to 532 and the PLL to 468 MHz, and only then
  that user gets it. When the last user leaves (`clk_disable()`), the crossbar takes the PLL again, about 30 µs later. All of it happens under the clock code's own lock, so nobody can come in between.
- **The display's scalers move away from it.** At INT 266, 200 and 100 they get CCI_PLL with the same divider: 266, 177 and 133 MHz, 14 % more than Samsung's 234, 156 and 117. Samsung allows
  266 MHz with the voltage of INT 334, so INT 266, 200 and 100 get the voltage of the next higher level, for the kernel in all 14 tables and 16 chip grades (at most 50 mV more).
- In the kernel's own books the crossbar stays at 532 MHz from CCI_PLL, so Samsung's RAM driver needs no change.

### On the phone, 29 December

| Time | Crossbar | Slingshot | At that speed while the RAM was at 1812 MHz | Interrupted by |
|---|---|---|---|---|
| 20:17 | 600 (first version, up to 50 ms until it comes back) | **passed** | 93.7 % of 258 s | storage 2.2 % of all 403 s, the crossbar itself at RAM 1264 0.7 % |
| 20:37 | **632** (`crossbar.c` as it is here) | **passed** | **97.8 %** of 253 s | storage 2.1 % of all 283 s, the crossbar itself at RAM 1264 0.5 % |

INT was free both times and stayed at 100 MHz (700 mV) for 87 % of the run. So INT's speed and voltage don't matter for the crossbar. The first module of the evening refused to start, because it only
accepted Samsung's 234 / 6 / 2.

Three traps, all found in the emulator:

- `vpp_get_int_freq()` reads the scalers' speeds from the same table, to find the INT level that the display needs. This phone's screen needs 127 MHz: 117 is too slow, so INT stays at 200 or more.
  With 133 in the table, the display would let INT fall to 100. So Samsung's table stays as it is, and only the driver that switches the clocks gets another copy.
- A PLL's `clk->hw` is not the entry of `exynos7420_pll_clks[]`. The driver wraps each one in a `clk_composite` (`clk_composite_enable()`, the entry is `gate_hw`). The kernel patch of 7cbdabe
  missed that and would never have given the PLL back.
- Power domains switch their clocks on before they have power, so the PLL's first user really is `clk_enable()`, never the hardware by itself.

The tests (`kernel/phones.py`) run in the emulator: the kernel registers its own 972 clocks (`kernel/clktree.py`), Samsung's INT, RAM and power domain code works on them (`kernel/world.py`), and a second
kernel without the change gets the same orders. After every step all clocks are compared, and every single write is checked: scalers never faster than their voltage allows, the crossbar never above 532 MHz
unless the RAM is at its highest level, the storage always at 26 MHz or nothing. Random steps, each of the 72 switches by itself (both orders), a PLL that never gets steady, sleep, unloading, other kernels.
`test_crossbar.py` does this with the module, `kernel/mif/emu_crossbar.py` with the kernel from `kernel/mif/bake_crossbar.py`.

```sh
make -C $KERNEL_OUT ARCH=arm64 CROSS_COMPILE=aarch64-linux-android- M=$PWD modules
$NDK/aarch64-linux-android24-clang -mcpu=cortex-a57 -O2 -s -o buslab buslab.c -lEGL -lGLESv3
```
