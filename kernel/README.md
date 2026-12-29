# The kernel patch

`mif/` turns the kernel of [Insomniac Kernel Zero GPU772](https://github.com/TechNoobForSale/Insomniac-Kernel-Zero)
into Inferno. There are two ways to build it:

- `--limits` only lifts Samsung's two 1464 MHz limits. 125 bytes change, most of them in the kernel's name. No new code.
- `--fast MHZ` also adds a faster RAM step, with 400 bytes of new code in unused padding. The release uses 1792 MHz.
  **1856 and 1872 MHz failed in 3DMark**, see [findings](../docs/findings.md), section 9.

| File | |
|---|---|
| `bake.py` | The patch. Compares every place with what must be there before it changes, and refuses any other kernel |
| `cave.S` | The new code: delays, automatic voltage, sleep, unsupported RAM |
| `bake_crossbar.py`, `cave_crossbar.S` | Crossbar at 600 instead of 532 MHz (`--mhz` 600 to 656) while the RAM is at the new speed, see [lab/bus](../lab/bus/README.md#600-mhz-from-mfc_pll). Last step, after `heat/`. Not run on a phone yet, the module `lab/bus/crossbar.c` does the same and passed 3DMark at 600 and 632 MHz |
| `clktree.py`, `world.py`, `phones.py` | The kernel's complete clock tree in the emulator, registered by its own code, Samsung's INT, RAM and power domain code on top, and the tests for the crossbar |
| `emu_crossbar.py` | Runs the crossbar kernel next to the one it was made from and compares all clocks |
| `emu_bake.py`, `emu_limits.py` | Run the patched kernel's own RAM code in an emulator: all level changes, limits, heat, sleep, start |
| `pack.sh` | Puts the kernel into a flashable zip |
| `init.inferno.rc`, `ramdisk.sh` | The start script (fast step 30 seconds after the boot) and how the installer adds or removes it |
| `ssrm.rc` | Goes into the start script with `--no-ssrm`: takes the GPU and CPU limits away from Samsung's heat service. Only Kernel Zero 2 uses it |
| `block_page.py` | Keeps Android off the page of a bad RAM cell, for one phone. Never tried on a phone |

## Insomniac Kernel Zero 2

`gpu/` adds 872, 904 and 940 MHz for the GPU (other steps with `--mhz` and `--add`) and `heat/` gradual throttling, see [docs/gpu-and-heat.md](../docs/gpu-and-heat.md). They
build on an image from `mif/bake.py`. `dt` and the installer come from the published AnyKernel zip of Kernel Zero:

```sh
python3 kernel/mif/bake.py --fast 1812 --capped Image.lab Image.ram kallsyms.txt $LLVM
python3 kernel/gpu/bake_gpu.py --name "3.10.61-Insomniac Kernel Zero 2" Image.ram Image.gpu kallsyms.txt $LLVM
python3 kernel/heat/bake_heat.py Image.gpu Image.full kallsyms.txt $LLVM
python3 kernel/gpu/bake_gpu.py --dt dt dt.gpu && python3 kernel/heat/bake_heat.py --dt dt.gpu dt.heat
kernel/mif/pack.sh --dt dt.heat --autostart 1812 --no-ssrm Insomniac-Kernel-Zero-G928F-Nougat.zip Image.full "Insomniac Kernel Zero 2 …" out.zip

python3 kernel/mif/emu_bake.py Image.full kallsyms.txt inferno_mif.ko     # RAM
python3 kernel/gpu/emu_gpu.py Image.full dt.heat kallsyms.txt             # GPU driver, all chip grades
python3 kernel/heat/emu_heat.py Image.full dt.heat kallsyms.txt           # throttling
python3 kernel/test_zip.py out.zip Insomniac-Kernel-Zero-G928F-GPU772.img # installer
```

**3.0.0** (29 December) is `Image.full` plus the crossbar at 632 MHz:

```sh
python3 kernel/mif/bake_crossbar.py --mhz 632 --name "3.10.61-Insomniac Kernel Zero 3" Image.full Image.zero3 kallsyms.txt $LLVM      # the name can have 31 characters at most
kernel/mif/pack.sh --dt dt.heat --autostart 1812 --no-ssrm --off-file Insomniac-Kernel-Zero-G928F-Nougat.zip Image.zero3 "Insomniac Kernel Zero 3 for SM-G928F by TechNoob (based on SmokkieKERNEL v2)" Insomniac-Kernel-Zero-3-G928F.zip
python3 kernel/mif/emu_crossbar.py Image.full Image.zero3 kallsyms.txt 200 1 632                          # all clocks, next to Image.full (steps, seed, MHz)
python3 kernel/mif/emu_bake.py --mhz 632 Image.zero3 kallsyms.txt inferno_mif.ko                          # RAM, then emu_gpu.py, emu_heat.py and test_zip.py as above
```

`Image.zero3` a957cc9a…3dc9, zip 09101aa4…fa38. `--off-file` is new: in 2.0.0 nothing could stop the start script in its 30 seconds, because it overwrites a lower limit and `stop inferno_ram` would even
start the overclock at once. Now it waits as long as `/data/local/tmp/zero_stock` exists, and `adb shell touch` can make that file without root.

An earlier 2.1 test (668 MHz, commit 33ed281) was never handed out, because 668 MHz froze in 3DMark.

**Release 2.0.0** (26 December): `Image.full` 0d8e244f…7f86, zip 643c4e80…6909. The kernel is beta 5 with another name, 16 bytes differ, and the start script
also switches off the limits of Samsung's heat service. A first zip without that, 678f53cf…add6, was never published. The Zero repository has
a copy of these scripts under `zero2/`. Beta 5 calls itself `3.10.61-Insomniac Zero 2 beta 5`: `Image.full` 37c49899…75ac, zip ec0e4bb9…2091. Beta 3 was built with
`--mhz 1052,1004,972,940 --add 175000,75000,50000,25000` and calls itself `3.10.61-Insomniac Zero 2 beta 3`: `Image.full` 091e01fe…4224, zip 7e9a218b…180e. The RAM image and `dt.heat`
are those of beta 1. Beta 2 had a memory overlap, see [docs/gpu-and-heat.md](../docs/gpu-and-heat.md). Give every build its own name, or hKtweaks shows voltages it saved for another step list.

On the phone, [`lab/gpu/gpulab.c`](../lab/gpu/README.md) finds the voltages and proves the speeds.

## Build it yourself

The checksums below belong to Inferno 1.0, commit `c76b0e9`. Later sources start the RAM's heat limit at level 6 instead of 5, so they give other ones.


You need Python 3, the Android NDK (r26d was used, only for `--fast`) and `Inferno-MIFLAB-G928F-GPU772.zip` for the installer around the kernel.

1. Take the kernel `Image` out of the published GPU772 release. SHA-256 `39522f98cd6716174ee1d30a898b82515e8f8298ef7a9c6b539c8a785fc756df`.
2. Get the kernel's symbol list from a phone that runs GPU772:
   ```sh
   adb shell "su -c 'echo 0 > /proc/sys/kernel/kptr_restrict; cat /proc/kallsyms'" > kallsyms.txt
   ```
3. Build:
   ```sh
   LLVM=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
   python3 lab/patch_lkmauth.py Image Image.lab         # modules without Samsung's signature

   # Samsung's speeds without the 1464 MHz limits
   python3 kernel/mif/bake.py --limits Image.lab Image.1552
   kernel/mif/pack.sh Inferno-MIFLAB-G928F-GPU772.zip Image.1552 "Inferno 1552 for SM-G928F: RAM without the 1464 MHz limits" Inferno-1552-G928F.zip

   # with 1792 MHz, 30 seconds after the boot
   python3 kernel/mif/bake.py --fast 1792 --capped Image.lab Image.1792 kallsyms.txt $LLVM
   kernel/mif/pack.sh --autostart 1792 Inferno-MIFLAB-G928F-GPU772.zip Image.1792 "Inferno 1792 for SM-G928F: 1792 MHz RAM, 30 s after the boot" Inferno-1792-G928F.zip
   ```

The TEST zip is the same without `--autostart 1792`, under the name `Inferno 1792 TEST for SM-G928F: stays at 1552 MHz until told otherwise`.
The files must come out like this:

| File | SHA-256 |
|---|---|
| `Image.lab` | `01e3fc50…6f10` |
| `Image.1552` | `f8f16d8c…6649` |
| `Image.1792` | `35bc62a1…eca6` |
| `Inferno-1552-G928F.zip` | `3429090a…ac8b` |
| `Inferno-1792-G928F.zip` | `c9bd2852…d6d6` |
| `Inferno-1792-TEST-G928F.zip` | `70694a26…d48e` |

- **Keep Samsung's module check:** leave out `patch_lkmauth.py` and give `bake.py` the original `Image`.
- **Your own delays:** add eight hex words to `bake.py`, writing for channels 0 to 3, then reading. `605` means 6 steps for
  lines 8 to 15 and 5 steps for lines 0 to 7. The default is one step per 45 MHz above 1552 for writing (`505` at 1792 MHz) and
  `303` for reading.
- **Without `--capped`** the kernel would allow the fast step during the boot. Don't release that.

## Test it without a phone

```sh
pip install unicorn pyelftools
python3 kernel/mif/emu_bake.py Image.1792 kallsyms.txt inferno_mif.ko
```
