# The kernel patch

`mif/` turns the kernel of [Insomniac Kernel Zero GPU772](https://github.com/TechNoobForSale/Insomniac-Kernel-Zero)
into Inferno. 483 bytes change, 400 of them are new code in unused padding.

| File | |
|---|---|
| `bake.py` | The patch. Compares every place with what must be there before it changes, and refuses any other kernel |
| `cave.S` | The new code: delays, automatic voltage, sleep, unsupported RAM |
| `emu_bake.py` | Runs the patched kernel's own RAM code in an emulator: all level changes, limits, heat, sleep, start |
| `pack.sh` | Puts the kernel into a flashable zip |
| `init.inferno.rc`, `ramdisk.sh` | The start script (1856 MHz 30 seconds after the boot) and how the installer adds it |
| `block_page.py` | Keeps Android off the page of a bad RAM cell, for one phone. Never tried on a phone |

## Build it yourself

You need Python 3, the Android NDK (r26d was used) and the release's `Inferno-r3-1856-TEST-G928F.zip` for the installer around the kernel.

1. Take the kernel `Image` out of the published GPU772 release. SHA-256 `39522f98cd6716174ee1d30a898b82515e8f8298ef7a9c6b539c8a785fc756df`.
2. Get the kernel's symbol list from a phone that runs GPU772:
   ```sh
   adb shell "su -c 'echo 0 > /proc/sys/kernel/kptr_restrict; cat /proc/kallsyms'" > kallsyms.txt
   ```
3. Build:
   ```sh
   LLVM=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
   python3 lab/patch_lkmauth.py Image Image.lab         # modules without Samsung's signature
   python3 kernel/mif/bake.py --capped Image.lab Image.inferno kallsyms.txt $LLVM
   kernel/mif/pack.sh --autostart Inferno-r3-1856-TEST-G928F.zip Image.inferno "Inferno r3 for SM-G928F: 1856 MHz RAM" Inferno-r3-1856-G928F.zip
   ```

`Image.lab` must be `01e3fc50…6f10`, `Image.inferno` must be `ea900af5…f293`, and the zip `cd512f88…0a8e86`, the same as the release.

- **Keep Samsung's module check:** leave out `patch_lkmauth.py` and give `bake.py` the original `Image`.
- **Your own delays:** add eight hex words to `bake.py`, writing for channels 0 to 3, then reading. `605` means 6 steps for
  lines 8 to 15 and 5 steps for lines 0 to 7. The default is `707` four times and `303` four times.
- **Without `--capped`** the kernel would allow 1856 MHz during the boot. Don't release that.

## Test it without a phone

```sh
pip install unicorn pyelftools
python3 kernel/mif/emu_bake.py Image.inferno kallsyms.txt inferno_mif.ko
```
