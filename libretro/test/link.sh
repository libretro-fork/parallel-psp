#!/bin/bash
# Consoles in one room: copies of the core on RetroArch's own link bus and
# scheduler (libretro-common/link), which are fetched, or taken from a RetroArch
# source folder given as the first argument. Run after "make -C libretro".
#   The consoles hear each other, the same whichever runs first, and the bus
#   has no call to put right; one that leaves, or switches its wireless LAN
#   off, is gone for the others.
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
sh "$here/fetch.sh"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
rev=95fb93e6542fa29def75c1b1879ffec0621409f8
if [ -n "$1" ]; then
	common=$1/libretro-common
else
	# the bus, the scheduler and what they stand on: a few seconds, where all of
	# libretro-common takes minutes
	common=$work/retroarch/libretro-common
	git init -q "$work/retroarch"
	git -C "$work/retroarch" fetch -q --depth 1 --filter=blob:none https://github.com/libretro/RetroArch.git $rev
	git -C "$work/retroarch" -c gc.auto=0 checkout -q FETCH_HEAD -- libretro-common/link libretro-common/libco \
		libretro-common/memmap libretro-common/include/link libretro-common/include/libco.h libretro-common/include/memmap.h
fi
# every other header is the core's own copy
cc -O2 -Wall -I"$common/include" -I"$root/libretro/libretro-common/include" "$here/linktest.c" \
	"$common/link/link_bus.c" "$common/link/link_sched.c" "$common/libco/libco.c" "$common/memmap/memmap.c" \
	-o "$work/linktest" -ldl -lpthread

core=$root/libretro/parallel_psp_libretro.so
demo=$root/pspautotests/demos/cubevfpu.prx
fail() { echo "FAIL: $1"; exit 1; }
# room <name> <consoles> <frames>: runs them, the output in $work/<name>.log
room() {
	mkdir -p "$work/$1"
	set -- "$1" "$2" "$3" 0 ""
	while [ "$4" -lt "$2" ]; do set -- "$1" "$2" "$3" $(($4 + 1)) "$5 $demo"; done
	"$work/linktest" "$core" "$work/$1" "$3" $5 > "$work/$1.log" 2>&1 || { tail -8 "$work/$1.log"; fail "$1"; }
}
said() { grep -q "$2" "$work/$1.log" || { cat "$work/$1.log"; fail "$1: nobody said \"$2\""; }; }
not_said() { ! grep -q "$2" "$work/$1.log" || { cat "$work/$1.log"; fail "$1: \"$2\""; }; }

room three 3 120
for c in 0 1 2; do
	said three "console $c frame [0-9]*: 2 other consoles in the air"
	for o in 0 1 2; do
		[ $c = $o ] || said three "console $c frame [0-9]*: heard 0a:00:00:00:00:0$((o + 1)) \"Console $o\""
	done
done
# a console says who it is when it sees the others, which they hear a frame later
said three "console 0 frame 2: heard 0a:00:00:00:00:02"
echo "three consoles hear each other"

# whichever console the frontend runs first
LINK_PICK=1 room reversed 3 120
sort "$work/three.log" > "$work/a"; sort "$work/reversed.log" > "$work/b"
cmp -s "$work/a" "$work/b" || { diff "$work/a" "$work/b" | head; fail "the order the consoles run in shows"; }
echo "the same in the other order"

LINK_GONE=1:60 room gone 3 120
said gone "console 0 frame 6[0-9]: 1 other consoles in the air"
said gone "console 2 frame 6[0-9]: 1 other consoles in the air"
LINK_OFF=2:60 room off 3 120
said off "console 0 frame 6[0-9]: 1 other consoles in the air"
said off "console 1 frame 6[0-9]: 1 other consoles in the air"
echo "a console that leaves, or switches off, is gone"

LINK_ALONE=1 room alone 2 60
not_said alone "in the air"
room one 1 60
not_said one "heard"
echo "nothing without a bus, or alone on one"
echo "All link checks passed."
