# Inferno

**1856 MHz RAM on the Galaxy S6 edge+ (SM-G928F, Exynos 7420), from the kernel alone.**

> **On hold, 26 December 2026.** 1872 MHz crashed the phone twice in 3DMark Slingshot Unlimited, and 1856 MHz passed one run and froze
> in the next, although both are clean in memory tests ([findings](docs/findings.md), section 9). 1792 MHz passed 3DMark Slingshot
> Extreme Unlimited and is being tested in daily use for a few days. If it fails, the release will be the kernel without Samsung's 1464 MHz limits, at the stock 1552 MHz. Everything below that
> speaks of 1856 MHz is a test result, not a recommendation. Wait until this note is gone.

Samsung runs the LPDDR4 of this phone at 1552 MHz. Inferno adds a real 1856 MHz step, 19.6 % more clock, without
touching the bootloader, the RAM voltage or the system. It is a patch for
[Insomniac Kernel Zero GPU772](https://github.com/TechNoobForSale/Insomniac-Kernel-Zero), and everything here can be
rebuilt byte for byte.

| | Samsung, 1552 MHz | Inferno, 1872 MHz | |
|---|---:|---:|---:|
| RAM clock | 1552 MHz | 1872 MHz | +20.6 % |
| Copy | 10.15 GB/s | 11.78 GB/s | **+16.1 %** |
| Read | 17.81 GB/s | 18.69 GB/s | +5.0 % |
| Write | 15.43 GB/s | 15.74 GB/s | +2.0 % |
| Latency | 252.0 ns | 241.6 ns | −4.1 % |
| Wrong data | 0 | **0 in 990 GB** | |

Measured on the phone with the finished kernel, GPU at 772 MHz (`miflab kernel 10`, 25 December 2026). Reading and
writing alone gain less because something else in the chip limits them before the RAM does.

## Is it for my phone?

Only for the **SM-G928F** on a **Samsung-based Android 7 ROM**. The installer refuses other models and Android versions.

- RAM chips differ. This has run on **one phone** so far. Do the test below before you trust it with your data.
- The new step is only switched on for Samsung RAM with 6 or 8 Gb dies. Other RAM stays at 1552 MHz.
- Some chips are fused by Samsung for 1464 MHz or less. Those get 1264 MHz at most, because 1464 was given up for the
  new step. They are better off with Zero.
- The Galaxy S6 and S6 edge need their own port, see [docs/porting.md](docs/porting.md).

## Install

Back up **Boot**, **EFS** and **Data** in TWRP first and copy them to a PC.

1. Flash `Inferno-1856-TEST-G928F.zip` in TWRP. It has the same kernel, but stays at 1552 MHz until it is told otherwise.
2. Test it in airplane mode:
   ```sh
   adb push miflab /data/local/tmp/miflab
   adb shell chmod 755 /data/local/tmp/miflab
   adb shell "su -c '/data/local/tmp/miflab kernel 10'"
   ```
   It compares 1552 with 1856 MHz, then switches between 1856 and the lower speeds for 10 minutes. About 13 minutes in
   total. Any wrong data at 1856 means: don't use it on this phone. It must also say `1856 MHz gets 900.00 mV`.
3. Test sleep: start `miflab sleep 15` the same way, unplug the cable, turn the screen off, wait 16 minutes, then
   `miflab report`.
4. Allow the new speed until the next boot, and run a heavy 3D benchmark three times. A game loads the chip in a way the
   memory test doesn't:
   ```sh
   adb shell "su -c 'echo 1856000 > /sys/class/devfreq/exynos7-devfreq-mif/max_freq'"
   ```
5. If all of it passes, flash `Inferno-1856-G928F.zip`. The phone boots at 1552 MHz and goes to 1856 MHz 30 seconds after
   Android has started, so no boot depends on the overclock.

Check: `adb shell "su -c 'cat /sys/class/devfreq/exynos7-devfreq-mif/max_freq'"` says `1856000` about a minute after
the boot. Writing `1552000` to that file turns the overclock off until the next boot.

**Voltage apps** (hKtweaks and others): don't restore a RAM voltage profile that was saved with another kernel. The list
of speeds has changed, so the values could land on the wrong ones.

**Way back:** restore Boot in TWRP, or flash Zero.

## What it changes

- 1856 MHz is the new top speed and 1552 MHz the second one. Samsung's 1464 MHz is gone, all lower speeds are unchanged.
- The signal delays of the RAM interface move with the speed. That is what makes 1856 MHz work, see
  [docs/findings.md](docs/findings.md).
- The memory controller gets 900 mV at 1856 MHz (837.5 mV at 1552 on this phone). The RAM's own voltage stays stock.
- Two Samsung limits are lifted: 1464 MHz whenever the GPU runs at 700 MHz or more, and 1464 MHz as soon as the RAM
  reports heat level 4 of 7. The heat limit now starts at level 5 and goes to 1552 MHz. The faster refresh for warm RAM
  stays as Samsung made it.
- The RAM goes back to 1552 MHz for sleep, because the bootloader wakes it at that speed.
- **Samsung's check for kernel modules is off**, so root can load modules that Samsung didn't sign. That was needed for
  the experiments and stayed on purpose. If you don't want it, build without it, see [kernel/README.md](kernel/README.md).

## What isn't known yet

- Long sleep and screen-off music at 1856 MHz have not been measured. The kernel code for it passes in an emulator.
- Battery life and heat against stock have not been compared. The hottest sensor showed 65 °C under full load.
- How many phones reach 1856 MHz.

Ideas and untested leads, with everything needed to continue: [docs/open-ends.md](docs/open-ends.md).

## What is where

| | |
|---|---|
| [docs/findings.md](docs/findings.md) | How it works, every result, what failed and why |
| [docs/open-ends.md](docs/open-ends.md) | Data lines, 1936 MHz and up, read latency 36, tighter timings |
| [docs/porting.md](docs/porting.md) | The change in terms of Samsung's source, for other kernels |
| [kernel/](kernel/) | The kernel patch, its emulator test and the packing script |
| [lab/](lab/) | Module and test tool for trying speeds without flashing |
| [research/](research/) | Notes from before the first test, map of the GPU772 kernel |
| `pll-readback` branch | An earlier way to read the RAM's real clock. Never flashed, the module does the same |

## Credits

Samsung for the kernel source ([mirror](https://github.com/fakemanoan/Samsung_Kernel_Sources)), the author of SmokkieROM
and SmokkieKERNEL v2, on which Zero is based, osm0sis for AnyKernel3 and topjohnwu for magiskboot. TechNoob ran every
test on their own phone. Analysis, patches and tools were made together with AI assistants (Claude, and Codex for the
GPU772 map).

Everything here is GPL-2.0, like the kernel. No warranty: running RAM out of its specification can corrupt data.
