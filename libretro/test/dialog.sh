#!/bin/sh
# The text of a utility dialog can be read with the software renderer, whose textures are no
# larger than 512x512: the font's is. Run after "make -C libretro test-tools". Needs clang and
# lld for the PSP program (psp/dialog.c).
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
sh "$here/psp/build.sh" "$work/dialog.elf" 1 dialog
mkdir -p "$work/system/PPSSPP" "$work/save"
cp -r "$root/assets/." "$work/system/PPSSPP/"
LRTEST_VERBOSE=1 LRTEST_SYSTEM=$work/system LRTEST_SAVE=$work/save "$here/lrtest" "${1:-$root/libretro/parallel_psp_libretro.so}" "$work/dialog.elf" 160 > "$work/log" 2>&1
for said in "dialog started" "letters"; do
	grep -q "$said" "$work/log" || { grep "stdout\|dialog" "$work/log"; echo "FAIL: dialog: nobody said \"$said\""; exit 1; }
done
echo "ok: dialog"
