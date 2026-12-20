# GPU772 MIF PLL diagnostic

This experimental boot image adds one root-readable sysfs file. Its first hardware test is pending. A kernel fault can cause a reboot or boot loop. Keep the known-good GPU772 image on the PC and verify that TWRP can see the restore image before testing. The only intended flash target is **Boot** on the exact SM-G928F running the verified GPU772 baseline.

## Reproduce from the repository root

Use Python 3.11 or newer with keystone-engine 0.9.2 and unicorn 2.1.4. Put the [GPU772 release](https://github.com/TechNoobForSale/Insomniac-Kernel-Zero/releases/tag/galaxys6edge%2B) in the working directory.

```sh
python pll/test_pll.py -v
python pll/build.py Insomniac-Kernel-Zero-G928F-GPU772.img Inferno-GPU772-PLL-r1.img
```

The expected SHA-256 for r1 is `a05a287b85e957067162dd86a8143d94e41afeefe1ea3b927eb5f60110d179e2`. The builder checks the input digest, uses exclusive output creation and performs no device operations.

GPU772 already retains a legacy boot-header ID that differs from the computed Android v0 component digest. This build follows GPU772's header-preservation convention. Verify the complete file SHA-256. Bootloader acceptance of r1 still needs a device test.

## Read a sample after boot

```sh
adb shell "su -c 'cat /sys/class/devfreq/exynos7-devfreq-mif/debug/mif_pll_raw'" | python pll/decode.py
```

The three hex words are MIF_CON, MUX_SEL_TOPC5 and MUX_STAT_TOPC5. EAGAIN indicates a busy driver, a pause, a mux transition or inconsistent reads. ENODEV indicates a failed driver or mapping check. Preserve raw values alongside bracketing cur_freq reads. Discard samples where the requested level changed. First test at existing levels only.

The decoder assumes a 24 MHz reference. It checks enable and lock, SEL5 bits 16 and 20, STAT5 bits 22:20 equal to 1 and bits 27:24 clear. The PLL output is derived from hardware factors. The MIF estimate uses the driver's factor of two. Confirming downstream channel clocks and active DRAM timing requires further evidence.

## Audit notes

Offsets are relative to the GPU772 kernel. The assembly and metadata fit in alignment padding at 0x2d00–0x2f0f, following the original GPU772 code. The debug group's attribute-list pointer at 0x133e948 selects a copy of the eight original pointers, the new 0400 attribute and a null terminator. The original boot header, ramdisk, DT and all DVFS instructions and tables are preserved.

The read callback follows dev_attr_show at 0x36f93c and dev_get_drvdata at 0x37274c. It checks the device backlink and use_dvfs, then tries the target mutex at data +0x28. It uses the driver's existing TOPC mapping at data +0x70. PAUSE at +0x1008 brackets two snapshots of +0x414, +0x214 and +0x150. The mutex is released before formatting. No sampling runs in the frequency switch path.

The padding audit scans the original kernel for kallsyms entries, absolute pointers, PC-relative branches, literals, ADR and page references. Computed indirect targets remain outside the scope of this static check.

GPU772 checks the PLL output status at 0x62db1c and the transition nibble at 0x63cf54. The parent array at 0x133aa80 orders BUS0 then MIF. The selector at 0x1409960 uses bit 20. The emulation invokes the original dispatch and driver lookup, with synthetic objects and register values. Mutex and formatting calls are simulated. Boot, physical register access and recovery remain hardware checks.
