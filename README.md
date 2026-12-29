# Inferno

**1792 MHz RAM on the Galaxy S6 edge+ (SM-G928F, Exynos 7420), from the kernel alone.**

Samsung runs the LPDDR4 of this phone at 1552 MHz, and holds it at 1464 MHz as soon as the GPU works hard. Inferno lifts that
limit and adds a real 1792 MHz step, without touching the bootloader, the RAM voltage or the system. It is a patch for
[Insomniac Kernel Zero GPU772](https://github.com/TechNoobForSale/Insomniac-Kernel-Zero), and everything here can be
rebuilt byte for byte.

| | Samsung | Inferno | |
|---|---:|---:|---:|
| RAM clock | 1552 MHz | 1792 MHz | **+15.5 %** |
| RAM clock with the GPU at 700 MHz or more | 1464 MHz | 1792 MHz | **+22.4 %** |
| Copying memory | 10.2 GB/s | 11.3 GB/s | +11 % |

The copy speed was measured with the lab module at the same speed and voltage, 988 GB without wrong data. Reading and writing
alone gain less, because the crossbar between CPU, GPU and RAM limits them before the RAM does. See the next section.

## New on 29 December: the crossbar, from 532 to 632 MHz

Everything between the CPU, the GPU and the RAM passes one crossbar (`aclk_ccore_532`), and Samsung runs it at 532 MHz however fast the RAM is. Reads and writes of CPU **and** GPU follow its clock one to one
and hardly notice the RAM:

| Against RAM 1812, crossbar 532 | RAM 1552 | Crossbar 468 (-12.0 %) | Crossbar 668 (+25.6 %) |
|---|---:|---:|---:|
| GPU read | 0.0 % | -12.0 % | +23.1 % |
| GPU write | 0.0 % | -11.5 % | +23.9 % |
| CPU read | 0.0 % | -10.7 % | +13.4 % |
| CPU write | -1.5 % | -11.2 % | +18.8 % |

- **632 MHz (+18.8 %) passed 3DMark Slingshot** at the normal 900 mV, and 600 MHz passed it three times. 668 MHz crashed it six times out of six, with more voltage too. Nothing in between was tried.
- The clock is borrowed from the video decoder's PLL while nobody uses it, 97.8 % of the time in Slingshot. The storage, the camera and the decoder get their normal speed back first, every time.
- It ships in **[Insomniac Kernel Zero 3.0.0](https://github.com/TechNoobForSale/Insomniac-Kernel-Zero)**, 30 seconds after the boot together with the RAM. The kernel passed its tests in the emulator. The runs above used a module that does the same.

Everything about it, with all runs and traps: **[lab/bus/README.md](lab/bus/README.md)**.

## The RAM

**How well is it tested?** On one phone. 1792 MHz passed 3DMark Slingshot Extreme Unlimited, and its owner has used it without a
crash since 26 December 2026, so not for long yet. 1856 and 1872 MHz were just as clean in memory tests and still crashed in
3DMark, so please do the test below.

**The newer kernel is [Insomniac Kernel Zero 3](https://github.com/TechNoobForSale/Insomniac-Kernel-Zero):** the crossbar at 632 MHz, 1812 MHz RAM, GPU steps above 852 MHz and
gradual throttling. 1812 MHz passed 3DMark Slingshot several times on the same phone. The two kernels below are the RAM work on its own:

| | RAM | For |
|---|---|---|
| `Inferno-1792-G928F.zip` | 1792 MHz, 900 mV | The overclock |
| `Inferno-1552-G928F.zip` | Samsung's speeds and voltages, without the 1464 MHz limits | If your RAM doesn't take 1792 MHz, or you don't want an overclock |

## Is it for my phone?

Only for the **SM-G928F** on a **Samsung-based Android 7 ROM**. The installer refuses other models and Android versions.

- RAM chips differ. This has run on **one phone** so far. Do the test below before you trust it with your data.
- The new step is only switched on for Samsung RAM with 6 or 8 Gb dies. Other RAM stays at 1552 MHz.
- Some chips are fused by Samsung for 1464 MHz or less. Those get 1264 MHz at most, because 1464 was given up for the
  new step. They are better off with `Inferno-1552-G928F.zip`, which leaves the speed list alone.
- The Galaxy S6 and S6 edge need their own port, see [docs/porting.md](docs/porting.md).

## Install

Back up **Boot**, **EFS** and **Data** in TWRP first and copy them to a PC.

1. Flash `Inferno-1792-TEST-G928F.zip` in TWRP. It has the same kernel, but stays at 1552 MHz until it is told otherwise.
2. Test it in airplane mode:
   ```sh
   adb push miflab /data/local/tmp/miflab
   adb shell chmod 755 /data/local/tmp/miflab
   adb shell "su -c '/data/local/tmp/miflab kernel 10'"
   ```
   It compares 1552 with 1792 MHz, then switches between 1792 and the lower speeds for 10 minutes. About 13 minutes in
   total. Any wrong data at 1792 means: don't use it on this phone. It must also say `1792 MHz gets 900.00 mV`.
3. **The test that counts:** allow the new speed until the next boot, and run a heavy 3D benchmark three times in a row. Two faster
   steps passed step 2 and failed here.
   ```sh
   adb shell "su -c 'echo 1792000 > /sys/class/devfreq/exynos7-devfreq-mif/max_freq'"
   ```
4. If all of it passes, flash `Inferno-1792-G928F.zip`. The phone boots at 1552 MHz and goes to 1792 MHz 30 seconds after
   Android has started, so no boot depends on the overclock. If anything fails, flash `Inferno-1552-G928F.zip`.

Check about a minute after the boot (on Linux and macOS put a `\` before each `$`). The first number is the speed in kHz, the second the voltage in microvolts. At full speed
that is `1792000` and `900000`:

```sh
adb shell "su -c 'cat /sys/class/devfreq/exynos7-devfreq-mif/cur_freq $(dirname $(grep -l vdd_mif /sys/class/regulator/*/name))/microvolts'"
```

Writing `1552000` to `max_freq` turns the overclock off until the next boot.

**Voltage apps** (hKtweaks and others): don't restore a RAM voltage profile that was saved with another kernel. The list
of speeds has changed, so the values could land on the wrong ones.

**Way back:** restore Boot in TWRP, or flash Zero.

## What it changes

- 1792 MHz is the new top speed and 1552 MHz the second one. Samsung's 1464 MHz is gone, all lower speeds are unchanged.
- The signal delays of the RAM interface move with the speed. That is what makes speeds like this work, see
  [docs/findings.md](docs/findings.md).
- The memory controller gets 900 mV at 1792 MHz (837.5 mV at 1552 on this phone). The RAM's own voltage stays stock.
- Two Samsung limits are lifted: 1464 MHz whenever the GPU runs at 700 MHz or more, and 1464 MHz as soon as the RAM
  reports heat level 4 of 7. The heat limit now starts at level 5 (level 6 in the source since 26 December) and goes to 1552 MHz (1464 in the 1552 kernel). The
  faster refresh for warm RAM stays as Samsung made it.
- The RAM goes back to 1552 MHz for sleep, because the bootloader wakes it at that speed.
- **Samsung's check for kernel modules is off**, so root can load modules that Samsung didn't sign. That was needed for
  the experiments and stayed on purpose. If you don't want it, build without it, see [kernel/README.md](kernel/README.md).

## What isn't known yet

- Why 1856 and 1872 MHz fail in 3DMark although memory tests pass, see [open ends](docs/open-ends.md).
- Long sleep and screen-off music have not been measured. The kernel code for it passes in an emulator.
- Battery life and heat against stock have not been compared. The hottest sensor showed 65 °C under full load.
- How many phones reach 1792 MHz, and how many take the crossbar at 632.
- How far the crossbar goes between 632 and 668 MHz, and which supply feeds it.

Ideas and untested leads, with everything needed to continue: [docs/open-ends.md](docs/open-ends.md).

## What is where

| | |
|---|---|
| [docs/findings.md](docs/findings.md) | How it works, the results, what failed and why |
| [research/test-log.md](research/test-log.md) | **Everything we tried**, in order: all speeds, every wrong bit, the crashes, the dead ends, what we got wrong |
| [research/ram-interface.md](research/ram-interface.md) | Reference: registers, timings, trained delays, voltages, refresh and heat rules |
| [research/addresses.md](research/addresses.md) | Every hardware and kernel address, and every place the patch changes |
| [research/logs/](research/logs/) | What the phone printed, and all 77 measured steps as a table |
| [docs/open-ends.md](docs/open-ends.md) | The 3DMark question, data lines, 1936 MHz and up, read latency 36, tighter timings |
| [lab/bus/README.md](lab/bus/README.md) | **The crossbar**: measurements, who shares its clock, all 3DMark runs, how the kernel borrows the PLL |
| [docs/gpu-and-heat.md](docs/gpu-and-heat.md) | The GPU above 852 MHz, throttling, Samsung's heat service |
| [docs/porting.md](docs/porting.md) | The change in terms of Samsung's source, for other kernels |
| [kernel/](kernel/) | The kernel patch, its emulator test and the packing script |
| [lab/](lab/) | Module and test tool for trying speeds without flashing |
| [research/](research/) | The rest: newer Exynos chips, notes from before the first test, map of the GPU772 kernel |
| `pll-readback` branch | An earlier way to read the RAM's real clock. Never flashed, the module does the same |

## Credits

Samsung for the kernel source ([mirror](https://github.com/fakemanoan/Samsung_Kernel_Sources)), the author of SmokkieROM
and SmokkieKERNEL v2, on which Zero is based, osm0sis for AnyKernel3 and topjohnwu for magiskboot. TechNoob ran every
test on their own phone. Analysis, patches and tools were made together with AI assistants (Claude, and Codex for the
GPU772 map).

Everything here is GPL-2.0, like the kernel. No warranty: running RAM out of its specification can corrupt data.
