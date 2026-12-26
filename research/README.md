# Research

| | |
|---|---|
| [test-log.md](test-log.md) | Every test in order, all speeds, all wrong bits, the crashes read closely, and what we got wrong |
| [ram-interface.md](ram-interface.md) | Registers, timings, trained delays, voltages, refresh and heat rules |
| [addresses.md](addresses.md) | Every hardware and kernel address, and every place the patch changes |
| [other-chips.md](other-chips.md) | S6 and Note 5, and who switches the RAM on Exynos 8890, 8895 and 9810 |
| [logs/](logs/) | What the phone printed: [lab runs](logs/2026-12-25-lab.txt), [finished kernels](logs/2026-12-25-kernel.txt), [all held speeds as a table](logs/steps.csv) |
| [gpu772-map.md](gpu772-map.md) | From before the first test: map of the GPU772 kernel |
| [mif-headroom.md](mif-headroom.md) | From before the first test: what the kernel controls and where the limit was expected |

`python3 logs/steps.py logs/2026-12-25-lab.txt` makes `steps.csv` again, `logs/wrong_bits.py` decodes the wrong bits, and
[tools/kdis.py](tools/kdis.py) shows functions of a kernel image, which is how the places to patch were found.
