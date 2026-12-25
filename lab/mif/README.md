# MIF steps above 1552 MHz (GPU772 lab kernel)

- `inferno_mif.c`, `mif_rows.h`: the module. It lends the kernel's own switch
  routine a different top row, then puts Samsung's rows back under the same
  lock, so anything that moves the memory later lands on stock.
- `gpu.h`: the RAM load, bandwidth and error check as GLES 3.1 compute on the
  Mali. The CPU stays slow and nearly idle. Without a GPU driver the CPU does it.
- `miflab.c`: runs on the phone. Bandwidth, latency, wrong data, temperature,
  and the memory controller's own cycle count against the system timer.
- `miflab proof MHZ`: is a step real? The RAM chips' own oscillator count (MR18/19)
  against Samsung's 1264, 1464 and 1552 MHz steps, then bandwidth in turns.
- `test_rows.c`: timing rows against the JEDEC minimums and Samsung's 1552 row.
- `emu_test.py`: runs the built module against the real GPU772 `Image`.
- `test_miflab.c`: the tool with a fake kernel side and a planted wrong bit.

Not covered: RL 36 / WL 16 (the band above 1600 MHz). The DREX bit layout for
WL 16 is not known, so all steps keep RL 32 / WL 14.

```sh
make -C $OUT ARCH=arm64 CROSS_COMPILE=aarch64-linux-android- M=$PWD modules
python3 emu_test.py Image kallsyms.txt inferno_mif.ko
$NDK/aarch64-linux-android24-clang -mcpu=cortex-a57 -O3 -s -o miflab miflab.c -lEGL -lGLESv3 -lm
# host test on Mesa's software GPU, then: EGL_PLATFORM=surfaceless ./test_miflab climb 1600 1648 850
# FAKE=1 ./test_miflab proof 1600 must show 1552 for the RAM chips
gcc -O2 -o test_miflab test_miflab.c -lEGL -lGLESv2 -lpthread -lm
```
Load errors 201 to 206 are the numbered checks in `check_kernel()`.
