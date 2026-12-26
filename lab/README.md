# Inferno MIF lab: unsigned-module kernel + read-only probe

Step 1 of the MIF overclock work (see `../research/mif-headroom.md`).

## What is here
- `patch_lkmauth.py` — the one-instruction kernel change that lets GPU772 load
  unsigned modules (the final Inferno has it too, see `../kernel/README.md`).
- The read-only diagnostic module is in `../probe/`.
- `mif/`: the module and tool that tried the speeds, `phy/`: a read-only dump of the RAM interface's trained delays.

## Build the lab kernel zip (reproducible)
1. Take the published GPU772 kernel `Image` (sha256 `39522f98…56df`), e.g. from
   the AnyKernel zip built in the S6 Zero work.
2. `python3 patch_lkmauth.py Image Image.patched`
   → sha256 `01e3fc50…6f10`, a single 4-byte change at `0x76a38`.
3. Repackage with AnyKernel3 (osm0sis `ae28b9d`), the same `anykernel.sh` as the
   S6 Zero zip (it keeps the ROM's ramdisk, Magisk, cmdline and boot header),
   with the patched `Image` and the stock `dt`. Delivered zip:
   `Inferno-MIFLAB-G928F-GPU772.zip`.

## Build the probe module
Against an out-of-tree build of fakemanoan/Samsung_Kernel_Sources `7f951eb`,
`nobleltebmc_00_defconfig`, LineageOS GCC 4.9 aarch64, with
`CONFIG_TIMA_LKMAUTH` and `CONFIG_LOCALVERSION_AUTO` off and
`CONFIG_LOCALVERSION="SmokkieKERNEL_v2"`:
```sh
make -C $OUT ARCH=arm64 CROSS_COMPILE=aarch64-linux-android- M=$(pwd) modules
```
vermagic reads `3.10.61SmokkieKERNEL_v2 SMP preempt mod_unload aarch64` and all
four undefined symbols (`__ioremap`, `__iounmap`, `printk`, `init_uts_ns`) are
in GPU772's export table, so it resolves and loads.

## Use
1. TWRP backup of **Boot** and **EFS** (and Data if room), copied to PC. Keep the
   stock GPU772 image on the PC.
2. Flash `Inferno-MIFLAB-G928F-GPU772.zip` in TWRP. Reboot. The phone runs
   exactly as before (same ramdisk, same settings); only unsigned modules now
   load. A normal reboot does not change this; to fully revert, flash the stock
   GPU772 image or restore the Boot backup.
3. `su -c 'insmod /data/local/tmp/inferno_probe.ko'`
   `su -c 'cat /proc/inferno_probe'`
   `su -c 'rmmod inferno_probe'`
   This only reads registers. It confirms modules run and records the true
   stock 1552 MHz baseline. If the phone reboots instead of printing, nothing is
   persisted.

   Result on the phone (25 December 2026): it ran, and the clock and all timings
   matched Samsung's tables, see `../research/test-log.md`, section 2.
