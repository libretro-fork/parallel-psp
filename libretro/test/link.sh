#!/bin/bash
# Consoles in one room: copies of the core on RetroArch's own link bus and
# scheduler (libretro-common/link), which are fetched, or taken from a RetroArch
# source folder given as the first argument. Run after "make -C libretro".
# Needs clang and lld for the PSP program.
#   The consoles have the same options and user name, and tell themselves apart
#   by their folders. They hear each other, the same whichever runs first, and
#   the bus has no call to put right; one that leaves, or switches its wireless LAN
#   off, is gone for the others. A PSP program (psp/adhoc.c) uses all of the
#   ad hoc libraries, and the session is saved and loaded in each part of it.
#   On OpenGL, where the game runs on a thread of its own, it is all the same.
#   Over an ad hoc server and a relay (relay.py), it goes the same way, and no frame
#   waits for the relay. Needs python3.
# With SANITIZE as the core was built with (tsan.sh, asan.sh): the few sessions
# that go through everything, and any report fails.
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
sh "$here/fetch.sh"
work=$(mktemp -d)
relay=
trap '[ -z "$relay" ] || kill $relay; rm -rf "$work"' EXIT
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
case "$SANITIZE" in *thread*) wrap=-Wl,--wrap=co_switch ;; *) wrap= ;; esac
cc -O2 -Wall $SANITIZE $wrap -I"$common/include" -I"$root/libretro/libretro-common/include" "$here/linktest.c" \
	"$common/link/link_bus.c" "$common/link/link_sched.c" "$common/libco/libco.c" "$common/memmap/memmap.c" \
	-o "$work/linktest" -ldl -lpthread -lEGL

core=$root/libretro/parallel_psp_libretro.so
demo=$root/pspautotests/demos/cubevfpu.prx
fail() { echo "FAIL: $1"; exit 1; }
# room <name> <consoles> <frames>: runs them, the output in $work/<name>.log.
# $demo is what they run.
room() {
	mkdir -p "$work/$1"
	set -- "$1" "$2" "$3" 0 ""
	while [ "$4" -lt "$2" ]; do set -- "$1" "$2" "$3" $(($4 + 1)) "$5 $demo"; done
	"$work/linktest" "$core" "$work/$1" "$3" $5 > "$work/$1.log" 2>&1 || { tail -8 "$work/$1.log"; fail "$1"; }
}
# The same program with no bus, over an ad hoc server and a relay that greets streams after two seconds (relay.py).
over_relay() {
	python3 "$here/relay.py" --slow 2 > "$work/relay.out" 2>&1 &
	relay=$!
	until grep -q ready "$work/relay.out"; do
		kill -0 $relay 2> /dev/null || { cat "$work/relay.out"; relay=; fail "no relay"; }
		sleep 0.1
	done
	LINK_RELAY=1 room "$1" 3 "$2"
	kill $relay
	relay=
}
nick() { [ "$1" = 0 ] && echo Console || echo "Console $(($1 + 1))"; }
said() { grep -q "$2" "$work/$1.log" || { cat "$work/$1.log"; fail "$1: nobody said \"$2\""; }; }
not_said() { ! grep -q "$2" "$work/$1.log" || { cat "$work/$1.log"; fail "$1: \"$2\""; }; }

if [ -n "$SANITIZE" ]; then
	export TSAN_OPTIONS="halt_on_error=0 history_size=4 suppressions=$here/tsan.supp"
	# the scheduler has a stack for each console
	export ASAN_OPTIONS=use_sigaltstack=0:detect_leaks=1:detect_stack_use_after_return=0
	clean() { not_said "$1" "WARNING: ThreadSanitizer\|runtime error\|ERROR: AddressSanitizer\|ERROR: LeakSanitizer"; echo "ok: link $1"; }
	cube=$demo
	sh "$here/psp/build.sh" "$work/adhoc.elf" 3
	demo=$work/adhoc.elf
	LINK_STATE=411:480 room software 3 900; clean software
	LINK_FRESH=1 LINK_STATE=680:760 room fresh 3 900; clean fresh
	LINK_GONE=1:368 room gone 3 600; clean gone
	# what the OpenGL driver leaks is not ours
	export ASAN_OPTIONS=$ASAN_OPTIONS:detect_leaks=0 LINK_GL=1
	LINK_STATE=366:380 room gl 3 900; clean gl
	unset LINK_GL
	over_relay relay 5000; clean relay
	for c in 0 1 2; do said relay "console $c says done"; done
	export LINK_GL=1
	demo=$cube
	LINK_STATE=40:60 room gl_cube 3 80; clean gl_cube
	exit 0
fi

room three 3 120
for c in 0 1 2; do
	said three "console $c frame [0-9]*: 2 other consoles in the air"
	for o in 0 1 2; do
		[ $c = $o ] || said three "console $c frame [0-9]*: heard 0a:00:00:..:..:0$((o + 1)) \"$(nick $o)\""
	done
done
# a console says who it is when it sees the others, which they hear a frame later
said three "console 0 frame 2: heard 0a:00:00:..:..:02"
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

# Ad hoc: a PSP program of our own, built here (psp/adhoc.c)
sh "$here/psp/build.sh" "$work/adhoc.elf" 3
demo=$work/adhoc.elf
room adhoc 3 2000
for c in 0 1 2; do
	for o in 0 1 2; do
		[ $c = $o ] && continue
		said adhoc "console $c says peer $(nick $o) at $((o + 1))"
		said adhoc "console $c says datagram from $((o + 1)) port 256 right 40"
		said adhoc "console $c says datagram from $((o + 1)) port 256 right 6000"
	done
	said adhoc "console $c says nothing there 1"
	# a call that has timed out doesn't leave the socket busy
	[ "$(grep -c "console $c says nobody listens 1" "$work/adhoc.log")" = 2 ] || fail "adhoc: console $c connects to nobody"
	said adhoc "console $c says done"
done
for c in 1 2; do
	said adhoc "console $c says found ROOM"
	said adhoc "console 0 says stream from $((c + 1)) right 100000"
	said adhoc "console $c says answer 100000"
	said adhoc "console 0 says matching event 2 from $((c + 1)) request 8"
	said adhoc "console 0 says matching event 12 from $((c + 1)) 0"
	said adhoc "console 0 says matching event 10 from $((c + 1)) 0"
	said adhoc "console $c says matching event 1 from 1 welcome 8"
	said adhoc "console $c says matching event 6 from 1 0"
	said adhoc "console $c says matching event 11 from 1 right 200"
	# itself, the host and the other: each once
	said adhoc "console $c says members 3"
done
for c in 0 1 2; do
	said adhoc "console $c says matching starts 0"
	said adhoc "console $c says state 3"
	for o in 0 1 2; do
		# in GameMode, most frames of the others' are seen, at most two behind
		[ $c = $o ] || said adhoc "console $c says area of $((o + 1)) right, seen 1[0-9][0-9] late [0-2]\$"
	done
done
not_said adhoc "wrong"
echo "three consoles meet, get each other's datagrams and streams whole, match up, and share memory in GameMode"

# What they say over a relay is the same but for their names and how late GameMode is, and no
# console stands still for it.
over_relay relay 5000
for log in adhoc relay; do
	grep says "$work/$log.log" | grep -v "seen" | sed 's/Console [0-9] at/Console at/' | sort > "$work/$log.says"
done
cmp -s "$work/adhoc.says" "$work/relay.says" || { diff "$work/adhoc.says" "$work/relay.says" | head; fail "over a relay the game goes another way"; }
[ "$(sed -n 's/the longest frame took \([0-9]*\) ms/\1/p' "$work/relay.log")" -lt 1000 ] || fail "a console waited for the relay"
echo "the same over a relay, and nobody waits for it"

# The same to the byte and the pixel, whichever runs first
LINK_PICK=1 room adhoc_reversed 3 2000
sort "$work/adhoc.log" > "$work/a"; sort "$work/adhoc_reversed.log" > "$work/b"
cmp -s "$work/a" "$work/b" || { diff "$work/a" "$work/b" | head; fail "ad hoc: the order the consoles run in shows"; }
echo "the same in the other order"

# One goes while its stream runs (frame 368): the others are told, and come to their end
LINK_GONE=1:368 room adhoc_gone 3 4000
said adhoc_gone "console 0 says done"
said adhoc_gone "console 2 says done"
not_said adhoc_gone "stream from 2 right 100000"
said adhoc_gone "console 0 says stream from 3 right 100000"
# and in matching, on the way into GameMode, and in it
for gone in 0:413 1:560 1:700; do
	LINK_GONE=$gone room adhoc_gone_$gone 3 4000
	for c in 0 1 2; do
		[ $c = ${gone%:*} ] || said adhoc_gone_$gone "console $c says done"
	done
done
echo "one that goes in the middle of it does not hold the others"

# Save states, of the consoles and what is between them: from the first of the
# frames to the second, loaded, and there again, in the same room and in one
# just started. Nothing may show in what they say, nor in a picture or sound.
again() {
	LINK_STATE=$2 room "$1" 3 1000
	sort -u "$work/plain.log" > "$work/a"; sort -u "$work/$1.log" > "$work/b"
	cmp -s "$work/a" "$work/b" || { diff "$work/a" "$work/b" | head; fail "$1: a load shows"; }
}
room plain 3 1000
# looking for each other, streams, matching, on the way into GameMode, in it
for frames in 20:130 366:380 368:371 411:480 507:560 680:900; do
	again state_$frames $frames
	LINK_FRESH=1 again fresh_$frames $frames
done
# where there is no bus the state still loads
LINK_FRESH=alone LINK_STATE=366:380 room state_alone 3 600
LINK_FRESH=alone LINK_STATE=680:700 room state_alone_later 3 900
echo "a session goes on from its save states"

# OpenGL: the program says the same, and a picture is there in every console,
# the same after a load but for the first
LINK_GL=1 room gl 3 1000
grep says "$work/plain.log" | sort > "$work/a"; grep says "$work/gl.log" | sort > "$work/b"
cmp -s "$work/a" "$work/b" || { diff "$work/a" "$work/b" | head; fail "OpenGL: the game went another way"; }
for frames in 366:380 680:760; do LINK_GL=1 LINK_STATE=$frames room gl_$frames 3 850; done
LINK_GL=1 LINK_GONE=1:700 room gl_gone 3 1000
said gl_gone "console 0 says done"
said gl_gone "console 2 says done"
demo=$root/pspautotests/demos/cubevfpu.prx
LINK_GL=1 LINK_STATE=40:80 room gl_cube 3 120
LINK_GL=1 LINK_FRESH=1 LINK_STATE=40:80 room gl_cube_fresh 3 120
for c in 0 1 2; do said gl_cube "console $c: 120 frames, 11[0-9] not black"; done
echo "the same on OpenGL"
echo "All link checks passed."
