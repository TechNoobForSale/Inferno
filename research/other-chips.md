# Other phones and other Exynos chips

What we found out about them while working on the SM-G928F. Nothing here has been tried on a phone.

## The same chip: Galaxy S6, S6 edge, Note 5

The Exynos 7420 driver is the same, with the same 1552 MHz. Everything about tables, delays and the right moment should carry over, see
[docs/porting.md](../docs/porting.md). Open are the RAM type of each phone, and whether +5/+3 fits. If the
[model for the delays](ram-interface.md#why-the-write-delay-has-to-grow-with-the-speed-i) is right, it depends on the board.

The Note 5 of a [teardown](https://www.techinsights.com/blog/samsung-galaxy-note-5-teardown) had Samsung's K3RG2G20BM-DGCH, rated for 1600 MHz by its suffix.

## Newer Exynos: who switches the RAM?

That decides whether a kernel patch is enough.

| Chip | Phones | Who switches | Chance from the kernel |
|---|---|---|---|
| **7420** | S6, Note 5 | The kernel | Done here |
| **8890** | S7 | The kernel | Looks possible, harder |
| **8895** | S8, Note 8 | Firmware on a small extra core (ACPM) | Poor |
| **9810** | S9, Note 9 | The same kind of firmware | Poor |

**8890, read in the [S7 kernel source](https://github.com/ivanmeler/android_kernel_samsung_herolte/tree/3f2866f574f7b34802c54045de07054da272adb5/drivers/soc/samsung/pwrcal/S5E8890):**

- `S5E8890-dfs.c` changes the PLL and the clock paths itself, like the 7420.
- `S5E8890-drampara.c` writes the timings and more mode registers than the 7420 does: MR1, 2, 3, 11, 12, 14 and 22.
- **The speeds and timings aren't in the kernel.** The bootloader passes them in a table (ECT). A kernel would have to
  change that table after the boot.
- Above 1600 MHz another clock has to run at 936 MHz from a further PLL (`BUS3_PLL_ENABLE_THRESHOLD`).
- Stock is said to reach 1794 MHz, so there may be less room left. Not checked on a phone.
- Good first step: a module that only reads the table and the registers, as here.

**8895 and 9810:** the kernel only sends a request. In the [8895](https://github.com/ace2nutzer/samsung_dreamlte_kernel/blob/59a04194a0a2b6efa9bbd0c08ea0b4d89eba6ecd/drivers/soc/samsung/cal-if/acpm_dvfs.c) and
[9810](https://github.com/LineageOS/android_kernel_samsung_exynos9810/blob/6a9461f9460ca51d1217e5069a5d5556fcc79e63/drivers/soc/samsung/cal-if/exynos9810/acpm_dvfs_exynos9810.h) sources, `dvfs_mif` is one of the clocks the firmware owns.
Clock, voltage and timings happen there.

**The bootloader way:** the 8890 and 8895 have a [known hole in the boot ROM](https://fredericb.info/2020/06/exynos-usbdl-unsigned-code-loader-for-exynos-bootrom.html) that loads unsigned code over USB. The 7420
isn't on that list. With it, training at a higher speed would be thinkable. It's far riskier than a kernel.

## What to take along to another chip

1. Read the real clock back first. A table entry proves nothing.
2. Compute the timings per speed. Copying the row of the old top speed breaks the refresh times.
3. **If more voltage buys only one step, look at the delays.** The bootloader trained them for the old speed.
4. Change delays only while the RAM runs from another clock.
5. Read the voltage back from the regulator.
6. Held speed, switching, sleep and a heavy 3D benchmark find different errors.
