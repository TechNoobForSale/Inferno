# MIF steps above 1552 MHz (GPU772 lab kernel)

- `inferno_mif.c`, `mif_rows.h`: the module. It lends the kernel's own switch
  routine a different top row, then puts Samsung's rows back under the same
  lock, so anything that moves the memory later lands on stock.
- `gpu.h`: the RAM load, bandwidth and error check as GLES 3.1 compute on the
  Mali. The CPU stays slow and nearly idle. Without a GPU driver the CPU does it.
- `miflab.c`: runs on the phone. Bandwidth, latency, wrong data, temperature,
  and the memory controller's own cycle count against the system timer.
- `miflab proof MHZ`: is a step real? The delay line in the RAM interface, then
  bandwidth, in turns with Samsung's 1264, 1464 and 1552 MHz steps.
- `mif_shot.h`, `miflab sweep MHZ ...`: how far each byte lane's delays can move at
  a speed. All CPUs are stopped, the screen is off and only uncached test memory is
  used while the RAM runs on the timing under test.
- `miflab tune FROM TO`: the bootloader trains the write delays at 1552 MHz. At 1808
  all lanes are 5 to 6 steps too early, which is what limited the speed. This
  centres each lane per speed; `try`, `climb` and `proof` then use the result.
- `test_rows.c`: timing rows against the JEDEC minimums and Samsung's 1552 row.
- `emu_test.py`: runs the built module against the real GPU772 `Image`.
- `test_miflab.c`: the tool with a fake kernel side and a planted wrong bit.

- `miflab levers FROM TO`: at each speed, the same short stopped-phone tests with one
  thing changed at a time: read latency 36, the RAM's own supply, the controller's.
- `rl36`, `ram=mV` and `mv=mV` set the same things for the other commands.

Read latency 36: the field sits in DREX_TimingData, DREX_Train_Timing, PHY_DVFS_CON1
and the MR2 command; the encoding follows from Samsung's rows (RL 6 to 32). Write
latency stays 14, WL 16 is not in any of their rows. On the phone (1552 MHz) the
chips accept it, but one byte lane of the PHY captures 4 clocks late. `miflab rltest`
tries the remaining fields; until then miflab refuses `rl36` with Android running.

RAM supply: the phone's device tree leaves out BUCK7 of the S2MPS15. In
`exynos7420-espresso7420.dts` it is `vdd_mem`, 900 to 1300 mV. The module only
touches it if it reads 1050 to 1168.75 mV, goes up in 6.25 mV steps to at most
1168.75 (LPDDR4 allows 1170) and puts it back on release, suspend and reboot.

The first stopped-phone tests kept CPUs, storage and display off the RAM, but not sound.
`miflab quiet` showed the lock sound reading the RAM without a pause for about five
seconds after the screen goes off, and one test in that time ended in a loud crackle and a
power-off. Every test now needs 2 ms without a transfer by anybody else before it changes
the speed, counts on during the test, and gives up at once if somebody turns up. sweep,
tune, table, levers and rltest stay blocked until this has proven itself with lines.

`miflab lines [MHZ]` (blocked): the room of each of the 16 data lines of every channel around
the tuned delays. Went 6 steps past the first wrong line and froze the phone at channel 3.
Result at 1920 MHz, writing, steps down/up: channel 2 lines 8 to 15 have 5 to 7 / 7 to 8, all
others 9 to 13 / 7 to 13. The wrong bits above 1900 MHz were on lines 10, 13 and 15.

`miflab nudge w2b+1 ...`: moves the saved delays of a lane; `unnudge` undoes it.

`miflab vref`: shows the write reference (MR14) the bootloader trained into the RAM chips. The
option `vref2=-2` moves it by two steps (0.4 % of the supply each) on channel 2 while a step runs.

`miflab cells [ROUNDS]`: finds RAM cells that lose their charge at stock speed and prints their
physical address. Runs with the kernel's refresh (slower than normal while the RAM is cool), then
with the module's `refresh 1` (never slower than normal).

`miflab cell ADDRESS`: watches only that cell while the memory around it is busy, half a minute
with each refresh rate in turns.

`miflab hunt [MINUTES]`: catches stock errors with their full address, with new memory each round. A
bad cell stays at one address, a stray write by software moves around.

`miflab shared [MHZ [DELAY]]`: tried one write delay through PHY_DVFS_CON0, a field the kernel's own
speed table has. It does nothing on the SM-G928F. The option `shift=7` (`rshift=3` for reads) puts one
value into all lanes' offset registers instead, for try, climb and hop.

`miflab latency [MHZ ...]`: read latency 32, 36 and 40 at the speeds they are made for. The
chips allow each one only between two clocks (with DBI: 32 up to 1600 MHz, 36 up to 1866, 40
up to 2133), so the failures of 28 and 36 at 1552 MHz in rltest say nothing.

`miflab hop MHZ [mV] [MIN]`: switching test, stock first, then the step held for 30 s,
then the step with switching.

The delay offsets are changed by a clock notifier on mif_pll, while the RAM runs from
the bus PLL. Up to step14 the module cleared them just before leaving the step, so the
RAM ran at full speed with stock delays for a moment: 7 wrong words in 100 round trips
at 1856 MHz. A kernel with this overclock has to change them at the same place.
`hop N LEVEL` (module): N switches from the top row to random lower levels and back.

For the finished kernel, without the module:

- `miflab kernel [MIN]`: 1552 MHz against the kernel's fast step, with its real voltage, then switching through the kernel's own limits.
- `miflab game [MIN] [MHZ]`: the load of a 3D game, which the steady tests don't make: CPU and GPU at full speed together,
  pointers followed and proven one by one, sudden pauses. 1552 MHz for a minute first, then the fast step. It gets hot: it rests from
  85 °C and goes on at 68 °C. It also tells a CPU error (wrong arithmetic) from a RAM error.
- `miflab sleep [MIN] [MHZ]`: fills memory, goes on in the background and checks it after every sleep. Wrong bits at one single
  address point to a bad RAM cell, not to the speed.
- `miflab report`: the end of the log.

```sh
make -C $OUT ARCH=arm64 CROSS_COMPILE=aarch64-linux-android- M=$PWD modules
python3 emu_test.py Image kallsyms.txt inferno_mif.ko
$NDK/aarch64-linux-android24-clang -mcpu=cortex-a57 -O3 -s -o miflab miflab.c -lEGL -lGLESv3 -lm
# host test on Mesa's software GPU, then: EGL_PLATFORM=surfaceless ./test_miflab climb 1600 1648 850
gcc -O2 -o test_miflab test_miflab.c -lEGL -lGLESv2 -lpthread -lm
```
Load errors 201 to 206 are the numbered checks in `check_kernel()`.
