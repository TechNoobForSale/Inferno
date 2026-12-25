# Open ends

Leads that were not followed to the end. Each one says what is known, what is missing and where to start. The tools are in
[lab/](../lab/). They need the lab kernel zip and a phone you can afford to lose data on.

## The 16 data lines of each channel

This is the most promising lead above 1920 MHz.

- **Known:** all errors above 1900 MHz were on channel 2, lines 10, 13 and 15, or in the same byte. Those lines have 5
  steps of room on one side at 1920 MHz, others have 9 to 13. Inferno only moves whole groups of 8 lines (lanes).
- **Idea:** the PHY also has a delay per line. Going by the register names, reading is `RD_DESKEW` at +0x190 and writing is
  `WR_DESKEW` at +0x1f0. Moving only lines 10, 13 and 15 should give channel 2 the same room as the others.
- **Never tried:** nothing has been written to those registers. No public document describes them, the names and offsets are inferred.
- **Start with:** reading them after several starts, and comparing with the windows from `miflab lines`. That test must
  stop at a line's first error. In its present form it goes too far and froze the phone, so it is blocked
  (`MIFLAB_STOP_TESTS=1` unblocks it).
- **Also unknown:** whether other phones have the same weak lines. If they do, it is the board. If not, it is this phone.

## Read latency 36

- **Known:** the RAM specification wants 36 clocks between 1600 and 1866 MHz (with DBI). Inferno stays at Samsung's 32 up
  to 1856 MHz, which is outside the specification and works. 36 failed at 1552 MHz, but the specification doesn't allow
  36 there, so that result means nothing.
- **Never tried:** 36 at the speeds it is made for. `miflab latency 1648 1744 1872` is written for that and has not run on
  the phone.
- **Might bring:** more room at 1936 MHz, at the cost of about 2 ns latency.
- The register fields are in `lab/mif/mif_rows.h`. Write latency also stays at 14, where the specification wants 16.

## 1872 MHz at 900 mV under a full GPU load

1872 MHz was always clean in memory tests, but restarted the phone twice in 3DMark. Both times it ran at 1000 mV by mistake,
see [findings](findings.md), section 9. Nobody has run 3DMark at 1872 MHz and 900 mV, so either the voltage or the speed
itself may be to blame. `FAST` in `kernel/mif/bake.py` sets the speed.

## 950 mV above 1920 MHz

1936 MHz lasted 300 GB at 950 mV, and 23 and 196 GB at 900 mV. These are single runs, so the difference may be chance.
Together with a fix for the weak lines it may be worth another try. The voltage rail allows up to 1000 mV.

## Tuning at each start

The limit moved between 1920 and 1936 MHz from one start to the next. A kernel that measures and centres its delays after
each boot could use more of the room. Each stopped-phone measurement takes about 40 ms, but it has to know
that nobody else, such as sound, modem or Wi-Fi, reads the RAM at that moment. `miflab quiet` counts foreign traffic.

## Tighter timings

The 1856 MHz row keeps the JEDEC minimums in nanoseconds. Nobody has tried less. Reading gained only 5 % and latency 4 %,
so this could bring more than another 16 MHz. The formula for each field is in `lab/mif/mif_rows.h`. Refresh times
(`tRFC`) are the risky ones, because errors there depend on heat and appear late.

## Sleep, battery, heat

- `miflab sleep 15` with the cable out: does all data survive sleep at 1856 MHz? Repeat it with music and the screen off.
  That deep idle state switches the memory controller off and keeps its registers, so the delays should survive.
- Battery drain and temperature against stock, at the same load.
- A cold phone. Every test so far ran with the hottest sensor between about 50 and 66 °C.

## Other phones

- **More SM-G928F:** does +7/+3 fit them? `miflab tune` shows each phone's own values. Please report the RAM type, the
  highest clean speed and the values.
- **Galaxy S6 and S6 edge (SM-G920F, SM-G925F):** same chip, same driver, same 1552 MHz. A port looks feasible and
  nobody has done it. See [porting.md](porting.md).
- **Galaxy Note 5:** the same, possibly with other RAM dies.
