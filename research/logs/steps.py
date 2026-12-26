#!/usr/bin/env python3
"""Turns the output of miflab into one line per held speed.

usage: steps.py 2026-12-25-lab.txt > steps.csv
"""
import csv, re, sys

COLUMNS = ('sent', 'command', 'mhz', 'mv', 'delays', 'gb_checked', 'wrong', 'result', 'read_gbs', 'write_gbs', 'copy_gbs',
           'copy_gain_pct', 'latency_ns', 'hottest_c', 'ram_heat_level', 'round_trips')


def main():
    out = csv.writer(sys.stdout, lineterminator='\n')
    out.writerow(COLUMNS)
    sent = command = delays = kind = ''
    typed = []                                      # two commands can be pasted before the first one prints anything
    row = None

    def flush():
        if row and row.get('gb_checked'):
            wrong = float(row['wrong'])
            result = row.get('result') or ('stock, wrong data' if wrong and kind == 'stock' else 'wrong data' if wrong else
                                           'stock' if kind == 'stock' else 'clean')
            out.writerow([dict(row, result=result).get(c, '') for c in COLUMNS])

    def new(k):
        flush()
        return dict(sent=sent, command=command, delays='stock' if k == 'stock' else delays), k

    for line in open(sys.argv[1], encoding='utf-8'):
        line = line.rstrip()
        if m := re.match(r'### (\S+)', line):
            flush(); row = None
            sent, command, typed = m[1], '', []
        elif m := re.match(r'== miflab (\w+)', line):
            flush(); row = None
            command = next((t for t in typed if t.split()[0] == m[1]), command or m[1])
            typed = [t for t in typed if t != command]
        elif m := re.match(r'(?:\$ |\[)miflab (.*?)(?: \(|, right|\]|$)', line):
            command = m[1]
            typed.append(command)
        elif re.match(r'Stock 1552 MHz|1552 MHz$|Switching at stock', line):
            row, kind = new('stock')
        elif m := re.match(r'\d+ MHz(?: at [\d.]+ mV)?(?:, (tuned|shared) delays)?$', line):
            delays = m[1] or ('shared' if command.startswith('kernel') else 'stock')
            row, kind = new('step')
            if command.startswith('kernel'):        # the kernel's own step: 1000 mV by mistake, see findings, section 9
                row['mv'] = '1000'
        elif re.match(r'\d+ MHz, switching to', line):
            flush(); row = None
        elif row is None:
            continue
        elif m := re.search(r'PLL (\d+) MHz.*VDD_MIF ([\d.]+) mV', line):
            row.update(mhz=m[1], mv=m[2])
        elif m := re.search(r'the kernel says (\d+) MHz', line):
            row.update(mhz=m[1])
            row.setdefault('mv', '837.50')
        elif m := re.match(r'  read ([\d.]+).*?write ([\d.]+).*?copy (-?[\d.]+) GB/s(?: \(([-+\d.]+)%\))?.*?latency ([\d.]+)', line):
            row.update(read_gbs=m[1], write_gbs=m[2], copy_gbs=m[3], copy_gain_pct=m[4] or '', latency_ns=m[5])
        elif m := re.match(r'  (\d+) wrong in (\d+) GB, hottest sensor (\d+) C(?:.*heat level (\d))?', line):
            row.update(wrong=m[1], gb_checked=m[2], hottest_c=m[3], ram_heat_level=m[4] or '')
        elif m := re.match(r'  (\d+) round trips down', line):
            row['round_trips'] = m[1]
        elif re.search(r"doesn't count|did not finish", line):
            row['result'] = 'not counted'
    flush()


main()
