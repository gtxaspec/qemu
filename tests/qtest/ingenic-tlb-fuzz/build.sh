#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the two programs and ../ingenic-tlb-fuzz-data.inc from them.
# CROSS names the compiler, mipsel-linux-gnu- by default.
set -e
cd "$(dirname "$0")"
: "${CROSS:=mipsel-linux-gnu-}"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
{
    echo "/* SPDX-License-Identifier: GPL-2.0-or-later */"
    echo "/* Made by ingenic-tlb-fuzz/build.sh from the sources there */"
    for p in "tlb start.S" "smp smp-start.S"; do
        set -- $p
        "${CROSS}gcc" -EL -march=mips32r2 -mabi=32 -Os -ffreestanding \
            -fno-pic -mno-abicalls -G0 -msoft-float -fno-builtin \
            -fno-tree-loop-distribute-patterns -nostdlib -static \
            -Wl,-T,link.ld -Wl,--build-id=none "$2" "$1.c" -o "$tmp/$1.elf"
        "${CROSS}objcopy" -O binary "$tmp/$1.elf" "$tmp/$1.raw"
        echo
        echo "static const uint32_t $1_prog[] = {"
        od -An -v -tx4 -w24 "$tmp/$1.raw" | sed 's/ \([0-9a-f]*\)/ 0x\1,/g; s/^/   /'
        echo "};"
    done
} > ../ingenic-tlb-fuzz-data.inc
