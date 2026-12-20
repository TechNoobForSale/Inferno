"""Decode one GPU772 mif_pll_raw line. The PLL reference is assumed to be 24 MHz."""
import re
import sys


def decode(line):
    if not re.fullmatch(r"[0-9a-fA-F]{8}( [0-9a-fA-F]{8}){2}", line.strip()):
        raise ValueError("Expected CON0 SEL5 STAT5 as three 8-digit hex words")
    con, sel, stat = (int(field, 16) for field in line.split())
    p = (con >> 8) & 63
    m = (con >> 16) & 1023
    s = con & 7
    if not p or not m:
        raise ValueError("Invalid PLL factors")
    if not con & (1 << 31) or not con & (1 << 29):
        raise ValueError("MIF PLL disabled or unlocked")
    if (stat >> 24) & 15:
        raise ValueError("MIF mux changing")
    if not sel & (1 << 16) or (stat >> 20) & 7 != 1:
        raise ValueError("PLL bypass or unsettled output mux")
    if not sel & (1 << 20):
        raise ValueError("Intermediate BUS0 parent selected")
    return 24_000_000 * m // (p << s)


if __name__ == "__main__":
    try:
        rate = decode(sys.stdin.read())
    except ValueError as exc:
        sys.exit(str(exc))
    print(f"Locked TOPC source {rate / 1e6:g} MHz, PLL/2 estimate {rate / 2e6:g} MHz")
