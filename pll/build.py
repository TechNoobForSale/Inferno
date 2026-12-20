"""Build an opt-in PLL diagnostic from the exact GPU772 boot image."""
import argparse
import hashlib
import struct
from pathlib import Path

from keystone import Ks, KS_ARCH_ARM64, KS_MODE_LITTLE_ENDIAN


ORIGINAL = "958e9060584b583f468a1db85a363489af9b4ed73df502e8a54570e5833ed26c"
PAGE = 0x800
BASE = 0xffffffc000205000
GROUP_PTR = 0x133e948
OLD_LIST = 0x133e950
SHOW = 0x2d00
NAME = 0x2e80
ATTRIBUTE = 0x2ea0
NEW_LIST = 0x2ec0
FORMAT = b"%08x %08x %08x\n\0"


def assemble():
    lines = Path(__file__).with_name("show.S").read_text(encoding="utf-8").splitlines()
    source = "\n".join(line.partition("//")[0] for line in lines)
    assembler = Ks(KS_ARCH_ARM64, KS_MODE_LITTLE_ENDIAN)
    code, _ = assembler.asm(source, addr=SHOW, as_bytes=True)
    if not code.endswith(bytes.fromhex("1f2003d5")):
        raise ValueError("Missing format placeholder")
    return code[:-4] + FORMAT


def build(original):
    if hashlib.sha256(original).hexdigest() != ORIGINAL:
        raise ValueError("Expected the unmodified GPU772 release image")
    image = bytearray(original)
    kernel = memoryview(image)[PAGE:]
    old = struct.unpack_from("<9Q", kernel, OLD_LIST)
    expected = tuple(BASE + 0x133ea78 - i * 32 for i in range(8)) + (0,)
    if old != expected or struct.unpack_from("<Q", kernel, GROUP_PTR)[0] != BASE + OLD_LIST:
        raise ValueError("Unexpected MIF debug attribute group")
    if any(kernel[SHOW:0x3000]):
        raise ValueError("GPU772 text alignment padding occupied")
    code = assemble()
    if SHOW + len(code) > NAME:
        raise ValueError("Callback exceeds reserved space")
    kernel[SHOW:SHOW + len(code)] = code
    name = b"mif_pll_raw\0"
    kernel[NAME:NAME + len(name)] = name
    # GPU772 device_attribute layout: name, mode with padding, show, store.
    struct.pack_into("<4Q", kernel, ATTRIBUTE, BASE + NAME, 0o400, BASE + SHOW, 0)
    struct.pack_into("<10Q", kernel, NEW_LIST, *old[:-1], BASE + ATTRIBUTE, 0)
    struct.pack_into("<Q", kernel, GROUP_PTR, BASE + NEW_LIST)
    return bytes(image)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("original", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    result = build(args.original.read_bytes())
    with args.output.open("xb") as stream:
        stream.write(result)
    print(hashlib.sha256(result).hexdigest(), args.output)
