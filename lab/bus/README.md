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

- `crossbar.c`: module with `/proc/crossbar`. Reads the clocks, and sets 400, 468, 532 or 668 MHz for the highest RAM level only. Refuses more than 532 below 875 mV.
  A second number (`668 925`) gives the RAM controller (`vdd_mif`) 912.5, 925 or 937.5 mV instead of 900 at the highest RAM level only. Samsung's own table ends at 937.5 mV (1552 MHz, weakest
  chips), more is refused. Never run on a phone yet.
  Sleep always starts at Samsung's 532.
- `crosswatch.c`: read-only module with `/proc/crosswatch`. Looks every 2 ms who uses BUS1_PLL besides the crossbar and what the crossbar runs at (`echo 1`, play, `echo 0`, `cat`).
  `test_crosswatch.py` runs it in the emulator.
- `buslab.c`: GPU and CPU speed for each setting of RAM, crossbar and INT, in turns, with a check of the copied data.
- `test_crossbar.py Image kallsyms.txt crossbar.ko`: the module with the kernel's own code in an emulator. `test_buslab.c`: the tool on a pretend phone.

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

**The owner's choice: 600 MHz for the kernel.** GPU score unchanged, CPU score a little up. Who uses the source at which level (Samsung's tables): display 334 and 167, BUS0/BUS1 at INT 334, video codec at
INT 400 to 540, scalers for the display (VPP) at INT 400, scaler (MSCL) at INT 334, internal memory. No camera or ISP block. How often that happens in a game is what `crosswatch` measures.

For steps in between, the module slows BUS1_PLL down (536 to 664 MHz, 4 MHz apart), only while nobody uses that PLL. For tests with the camera closed. A kernel can't do it that way, because
camera, display and INT share that PLL.

The version for the kernel is `kernel/mif/bake_crossbar.py`. The module loads on such a kernel too, to compare 532 with 668.

```sh
make -C $KERNEL_OUT ARCH=arm64 CROSS_COMPILE=aarch64-linux-android- M=$PWD modules
$NDK/aarch64-linux-android24-clang -mcpu=cortex-a57 -O2 -s -o buslab buslab.c -lEGL -lGLESv3
```
