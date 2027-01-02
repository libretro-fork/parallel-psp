#!/bin/sh
# A PSP program on a disc reads a file in all ways there are, while the emulation goes on next to the disc
# (Core/FileSystems/DiscReads.c): what it finds is right, in images that are compressed and not, and with states that
# are loaded all along. Run after "make -C libretro test-tools". Needs clang and lld for the program (psp/disc.c).
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
sh "$here/psp/build.sh" "$work/disc.elf" 1 disc
python3 "$here/psp/make_disc.py" "$work/disc.elf" "$work/disc.iso" "$work/disc.cso"
for image in disc.iso disc.cso; do
	for rewind in 0 3; do
		rm -rf "$work/save"
		mkdir -p "$work/save" "$work/system"
		LRTEST_REWIND=$rewind LRTEST_VERBOSE=1 LRTEST_SYSTEM=$work/system LRTEST_SAVE=$work/save timeout -k 5 300 "$here/lrtest" \
			"${1:-$root/libretro/parallel_psp_libretro.so}" "$work/$image" 900 > "$work/log" 2>&1 || { tail -n 5 "$work/log"; echo "FAIL: disc: $image ended"; exit 1; }
		if ! grep -q "disc is good" "$work/log" || grep -q "disc is bad" "$work/log"; then
			grep "stdout" "$work/log"
			echo "FAIL: disc: $image, a state each $rewind frames"
			exit 1
		fi
	done
done
echo "ok: disc"
