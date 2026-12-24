#!/bin/sh
# build.sh <out.elf> <consoles>: adhoc.c for the PSP, by clang and lld, as a plain
# executable in the user memory (no PSP toolchain).
set -e
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
flags="--target=mipsel-none-elf -march=mips2 -mabi=32 -mno-abicalls -fno-pic -G0 -ffreestanding -nostdlib"
clang $flags -O1 -Wall -fno-builtin -DCONSOLES="$2" -c "$here/adhoc.c" -o "$work/adhoc.o"
clang $flags -c "$here/imports.S" -o "$work/imports.o"
ld.lld -m elf32ltsmip -T "$here/link.ld" "$work/adhoc.o" "$work/imports.o" -o "$1"
