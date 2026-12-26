#!/usr/bin/env python3
"""Shows a function of an arm64 kernel image with names for calls and addresses for data.

This is how the places that kernel/mif/bake.py changes were found. For another kernel, compare its output with Samsung's source.

usage: kdis.py [--base ADDRESS] Image kallsyms.txt FUNCTION [FUNCTION ...]
       +FUNCTION shows every instruction, not only calls and data
needs: pip install capstone
"""
import argparse, bisect

from capstone import CS_ARCH_ARM64, CS_MODE_ARM, Cs
from capstone.arm64 import ARM64_OP_IMM, ARM64_OP_MEM

U64 = 0xffffffffffffffff
KEPT = {'x%d' % n for n in range(19, 30)}
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--base', type=lambda x: int(x, 16), default=0xffffffc000205000, help='address of the first byte of the Image (GPU772 is the default)')
ap.add_argument('image')
ap.add_argument('kallsyms')
ap.add_argument('functions', nargs='+')
arg = ap.parse_args()

image = open(arg.image, 'rb').read()
symbols = sorted((int(f[0], 16), f[2]) for f in map(str.split, open(arg.kallsyms)))
starts = [a for a, _ in symbols]
address = {name: a for a, name in symbols}
md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
md.detail = True


def name_of(a):
    start, name = symbols[bisect.bisect_right(starts, a) - 1]
    return name + ('+%#x' % (a - start) if a != start else '')


for function in arg.functions:
    every = function.startswith('+')
    start = address[function.lstrip('+')]
    end = starts[bisect.bisect_right(starts, start)]
    print('== %s, %d bytes' % (function.lstrip('+'), end - start))
    page = {}                                   # registers that hold an address. Only good on a straight path
    for i in md.disasm(image[start - arg.base:end - arg.base], start):
        ops, note = i.operands, ''
        if i.mnemonic == 'bl':                  # a call may change these
            page = {r: v for r, v in page.items() if md.reg_name(r) in KEPT}
        if i.mnemonic == 'adrp':
            page[ops[0].reg] = ops[1].imm & U64
        elif i.mnemonic == 'add' and len(ops) == 3 and ops[2].type == ARM64_OP_IMM and ops[1].reg in page:
            page[ops[0].reg] = page[ops[1].reg] + (ops[2].imm << ops[2].shift.value) & U64
            note = '= %x, image offset %x' % (page[ops[0].reg], page[ops[0].reg] - arg.base)
        elif i.mnemonic in ('b', 'bl'):
            note = name_of(ops[0].imm & U64)
        elif i.mnemonic.startswith(('ld', 'st')) and ops[-1].type == ARM64_OP_MEM and ops[-1].mem.base in page:
            note = '[%x]' % (page[ops[-1].mem.base] + ops[-1].mem.disp & U64)
        if every or note:
            print('%x  %-6s %s%s' % (i.address, i.mnemonic, i.op_str, '  ; ' + note if note else ''))
