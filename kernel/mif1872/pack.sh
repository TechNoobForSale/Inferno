#!/bin/bash
# Puts a baked Image into the AnyKernel3 zip of the lab kernel (device tree, tools and installer stay).
# --autostart adds the start script that allows 1872 MHz 30 seconds after the boot: for a --capped Image, the
# release. Without it a --capped Image stays at 1552 MHz until somebody raises the limit by hand, for tests.
# usage: pack.sh [--autostart] Inferno-MIFLAB-G928F-GPU772.zip Image "kernel name" out.zip
set -euo pipefail
HERE=$(dirname "$(readlink -f "$0")")
AUTO=; if [ "$1" = --autostart ]; then AUTO=init.inferno.rc; shift; fi
ZIP=$(readlink -f "$1"); IMG=$(readlink -f "$2"); NAME=$3; OUT=$(readlink -m "$4")
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
unzip -q "$ZIP" -d "$T"
cp "$IMG" "$T/Image"; chmod 644 "$T/Image"
[ "$(grep -c '^kernel.string=' "$T/anykernel.sh")" = 1 ]
sed -i "s|^kernel.string=.*|kernel.string=$NAME|" "$T/anykernel.sh"
if [ "$AUTO" ]; then
  cp "$HERE/$AUTO" "$T/"; chmod 644 "$T/$AUTO"
  # goes in while the installer is still in the unpacked boot image, just before it leaves
  [ "$(grep -c '^cd \$home;$' "$T/anykernel.sh")" = 1 ]
  sed -i -e "/^cd \$home;\$/{
    r $HERE/ramdisk.sh
    N
  }" "$T/anykernel.sh"
fi
find "$T" -exec touch -h -d '2026-12-25 21:00:00 UTC' {} +
rm -f "$OUT"; cd "$T"
zip -r6 -X -q "$OUT" META-INF tools anykernel.sh init.zero.rc $AUTO Image dt LICENSE ramdisk patch modules
sha256sum "$OUT"
