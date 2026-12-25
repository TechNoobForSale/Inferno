#!/bin/bash
# Puts a baked Image into the AnyKernel3 zip of the lab kernel (device tree, tools and installer stay).
# usage: pack.sh Inferno-MIFLAB-G928F-GPU772.zip Image "kernel name" out.zip
set -euo pipefail
ZIP=$(readlink -f "$1"); IMG=$(readlink -f "$2"); NAME=$3; OUT=$(readlink -m "$4")
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
unzip -q "$ZIP" -d "$T"
cp "$IMG" "$T/Image"; chmod 644 "$T/Image"
[ "$(grep -c '^kernel.string=' "$T/anykernel.sh")" = 1 ]
sed -i "s|^kernel.string=.*|kernel.string=$NAME|" "$T/anykernel.sh"
find "$T" -exec touch -h -d '2026-12-25 21:00:00 UTC' {} +
rm -f "$OUT"; cd "$T"
zip -r6 -X -q "$OUT" META-INF tools anykernel.sh init.zero.rc Image dt LICENSE ramdisk patch modules
sha256sum "$OUT"
