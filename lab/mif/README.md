# MIF steps above 1552 MHz (GPU772 lab kernel)

- `inferno_mif.c`, `mif_rows.h`: the module. It lends the kernel's own switch
  routine a different top row, then puts Samsung's rows back under the same
  lock, so anything that moves the memory later lands on stock.
- `miflab.c`: runs on the phone. Bandwidth, latency, wrong data, temperature,
  and the memory controller's own cycle count against the system timer.
- `test_rows.c`: timing rows against the JEDEC minimums and Samsung's 1552 row.
- `emu_test.py`: runs the built module against the real GPU772 `Image`.
- `test_miflab.c`: the tool with a fake kernel side and a planted wrong bit.

Not covered: RL 36 / WL 16 (the band above 1600 MHz). The DREX bit layout for
WL 16 is not known, so all steps keep RL 32 / WL 14.

```sh
make -C $OUT ARCH=arm64 CROSS_COMPILE=aarch64-linux-android- M=$PWD modules
python3 emu_test.py Image kallsyms.txt inferno_mif.ko
python3 -m ziglang cc -target aarch64-linux-musl -mcpu=cortex_a57 -O3 -static -s -o miflab miflab.c
```
Load errors 201 to 206 are the numbered checks in `check_kernel()`.
