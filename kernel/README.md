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
| `emu_bake.py`, `emu_limits.py` | Run the patched kernel's own RAM code in an emulator: all level changes, limits, heat, sleep, start |
| `pack.sh` | Puts the kernel into a flashable zip |
| `init.inferno.rc`, `ramdisk.sh` | The start script (fast step 30 seconds after the boot) and how the installer adds or removes it |
| `block_page.py` | Keeps Android off the page of a bad RAM cell, for one phone. Never tried on a phone |

## Build it yourself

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
