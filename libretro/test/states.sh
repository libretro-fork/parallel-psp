#!/bin/bash
# A state holds what the console is, and nothing of the process it was saved in: every
# pspautotests program run twice, with memory from the heap filled with other bytes each time,
# has to give the same states to the byte, and so does one that starts from the first of them. A linked session, a replay and a frontend that hashes
# states stand on it. Run after "make -C libretro test-tools"; an argument is a part of the names
# of the programs to run.
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
sh "$here/fetch.sh" || exit 1
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/system"
one() {
	name=${1#$root/pspautotests/tests/}
	dir=$(mktemp -d -p "$work")
	for fill in 85 170; do
		mkdir -p "$dir/save" "$dir/$fill"
		# (the log gpu/complex writes beside itself: a run that finds one is not equal to the
		# first, which made it)
		rm -f "$(dirname "$1")/xlog.txt"
		(cd "$(dirname "$1")" && MALLOC_PERTURB_=$fill LRTEST_SAVE_ONLY=1 LRTEST_STATE_DIR=$dir/$fill LRTEST_SYSTEM=$work/system \
			LRTEST_SAVE=$dir/save timeout -k 5 120 "$here/lrtest" "$root/libretro/parallel_psp_libretro.so" "$1" 16 5 > /dev/null 2>&1)
		rm -rf "$dir/save"
	done
	if [ "$(ls "$dir/85")" != "$(ls "$dir/170")" ]; then
		echo "FAIL: $name: other states at all"
	else
		bad=
		for state in "$dir"/85/*; do
			[ -e "$state" ] || continue
			at=$(cmp "$state" "$dir/170/$(basename "$state")") || { bad="$(basename "$state"): ${at#*differ: }"; [ -n "$KEEP" ] && cp -r "$dir" "$KEEP/$(echo "$name" | tr / _)"; break; }
		done
		# and a process that starts from the first of them
		first=$(ls "$dir/85" | head -1)
		# (not audio/atrac/sas: the gain points past a band's count, which nothing reads, stay
		# in the ATRAC3 decoder as the frames before left them)
		if [ -z "$bad" ] && [ "$name" != audio/atrac/sas.prx ] && [ "$(ls "$dir/85" | wc -l)" -gt 1 ]; then
			at=${first#state}; at=$((10#${at%.bin}))
			mkdir "$dir/save"
			line=$(cd "$(dirname "$1")" && LRTEST_LOAD="$at:$dir/85/$first" LRTEST_STATE_FROM=$((at + 1)) LRTEST_COMPARE=$dir/85 LRTEST_SAVE_ONLY=1 \
				LRTEST_SYSTEM=$work/system LRTEST_SAVE=$dir/save timeout -k 5 120 "$here/lrtest" "$root/libretro/parallel_psp_libretro.so" "$1" 16 5 2>&1 | grep '^FAIL' | head -1)
			[ -n "$line" ] && bad="from ${first%.bin}: $line"
			[ -n "$bad" ] && [ -n "$KEEP" ] && cp -r "$dir" "$KEEP/$(echo "$name" | tr / _)"
		fi
		[ -z "$bad" ] && echo "ok: $name" || echo "FAIL: $name: $bad"
	fi
	rm -rf "$dir"
}
export -f one
export here root work
find "$root/pspautotests/tests" -name '*.prx' | grep -- "$1" | sort | xargs -P"$(nproc)" -I{} bash -c 'one "$@"' _ {} > "$work/results"
grep -v '^ok: ' "$work/results"
echo "states: $(grep -c '^ok: ' "$work/results") programs give the same ones"
! grep -q '^FAIL' "$work/results"
