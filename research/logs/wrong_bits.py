#!/usr/bin/env python3
"""Shows where each wrong bit in the output of miflab sat: byte of the 64-byte line, data line, direction.

usage: wrong_bits.py 2026-12-25-lab.txt
"""
import re, sys

GPU = re.compile(r'WRONG DATA \(GPU\) block (\w+) wanted (.*?) got (.*?) \(')    # blocks of 16 bytes, 4 words
CPU = re.compile(r'WRONG DATA core \d offset (\w+) wanted (\w+) got (\w+)')      # one word of 8 bytes

sent = ''
print('sent   by   byte of line  page offset  data line  wanted -> got')
for line in open(sys.argv[1], encoding='utf-8'):
    if m := re.match(r'### (\S+)', line):
        sent = m[1]
    if m := GPU.search(line):
        by, start, words = 'GPU', int(m[1], 16) * 16, [(4 * i, w, g) for i, (w, g) in enumerate(zip(m[2].split(), m[3].split()))]
    elif m := CPU.search(line):
        by, start, words = 'CPU', int(m[1], 16), [(0, m[2], m[3])]
    else:
        continue
    for offset, want, got in words:
        want, got = int(want, 16), int(got, 16)
        for bit in range(64):
            if (want ^ got) >> bit & 1:
                byte = start + offset + bit // 8
                print('%s  %s  %12d  %#11x  %9d  %d -> %d' % (sent, by, byte % 64, byte % 4096, byte % 2 * 8 + bit % 8, want >> bit & 1, got >> bit & 1))
