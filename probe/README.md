# inferno_probe — read-only MIF diagnostic (GPU772)

A loadable kernel module for the SM-G928F running Insomniac Kernel Zero GPU772.
It reads the live MIF PLL (CMU_TOPC) and every DRAM channel's active timing set,
shows them in `/proc/inferno_probe`, and changes **nothing**. It is the first step of
the MIF overclock work: it proves out-of-tree modules run on this kernel and
records the true stock baseline (so a reported clock can be checked against the
real PLL registers, not trusted blindly).

## Prerequisite

Stock GPU772 refuses unsigned modules (Samsung TIMA/lkmauth, see
`../research/mif-headroom.md` §5). This module loads only on a kernel built with
that check skipped. Build and flash that kernel once first (separate step).

## Build

Against the matching source tree + toolchain:

```sh
export PATH=$ANDROID_GCC_4_9/bin:$PATH   # LineageOS aarch64-linux-android-4.9
make -C $KERNEL_OUT ARCH=arm64 CROSS_COMPILE=aarch64-linux-android- \
     M=$(pwd) modules
```

`$KERNEL_OUT` is an out-of-tree build of fakemanoan/Samsung_Kernel_Sources
`7f951eb`, `nobleltebmc_00_defconfig`, with `CONFIG_TIMA_LKMAUTH` and
`CONFIG_LOCALVERSION_AUTO` off and `CONFIG_LOCALVERSION="SmokkieKERNEL_v2"`, so
vermagic reads `3.10.61SmokkieKERNEL_v2 SMP preempt mod_unload aarch64`.

## Run (on the phone, as root)

```sh
su -c 'insmod /data/local/tmp/inferno_probe.ko'
su -c 'cat /proc/inferno_probe'
su -c 'rmmod inferno_probe'
```

The first version wrote to the kernel log, but `dmesg` is restricted on this kernel.
This is the second one, which ran on the phone on 25 December 2026
([its output](../research/logs/2026-12-25-lab.txt)).

If `insmod` returns with no error and the file is there, modules run.
If the phone reboots instead, the `struct module` layout did not match; nothing
is persisted, and the build is corrected. A normal reboot always returns to
stock settings — this module stores nothing and does not load at boot.

## What it prints

- `MIF_CON / SEL / STAT` raw, then decoded PLL P/M/S, enable, lock, the mux
  selection and the per-channel mux status. At stock 1552 MHz: P3 M388 S0,
  locked, `Fout 3104 MHz -> MIF 1552 MHz`.
- Per channel (0-3): the active DREX timing registers (RfcPb, Row0, Data0,
  Power0, RdFetch0, Etc0) and PHY DVFS CON0/1/3 and ZQ_CON9.
