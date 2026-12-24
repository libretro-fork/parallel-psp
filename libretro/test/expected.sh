#!/bin/bash
# What the pspautotests programs print, against what a PSP printed (their .expected files), white
# space aside. expected.txt has the programs whose output is right: each must stay right. Run
# after "make -C libretro test-tools"; an argument is a part of the names of the programs to run,
# --update adds the programs that came right.
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
sh "$here/fetch.sh" || exit 1
update=; [ "$1" = --update ] && { update=1; shift; }
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/system"
one() {
	name=${1#$root/pspautotests/tests/}; name=${name%.expected}
	dir=$(mktemp -d -p "$work")
	(cd "$(dirname "$1")" && LRTEST_LOG=$dir/log LRTEST_SYSTEM=$work/system LRTEST_SAVE=$dir \
		timeout -k 5 60 "$here/lrtest" "$root/libretro/parallel_psp_libretro.so" "${1%.expected}.prx" 1200 > /dev/null 2>&1)
	awk '/^\[Printf\] test: / { on = 1; print substr($0, 16); next } /^\[[A-Za-z0-9]+\] / { on = 0 } on' "$dir/log" | tr -d '[:space:]' > "$dir/got"
	tr -d '[:space:]' < "$1" > "$dir/want"
	cmp -s "$dir/got" "$dir/want" && echo "$name"
	rm -rf "$dir"
}
export -f one
export here root work
if [ -n "$update" ]; then
	find "$root/pspautotests/tests" -name '*.expected' | sed "s|^$root/pspautotests/tests/||; s|\.expected$||" > "$work/names"
else
	cp "$here/expected.txt" "$work/names"
fi
grep -- "$1" "$work/names" | sort > "$work/run"
while read -r name; do
	[ -f "$root/pspautotests/tests/$name.prx" ] && printf '%s\0' "$root/pspautotests/tests/$name.expected"
done < "$work/run" | xargs -0 -P"$(nproc)" -I{} bash -c 'one "$@"' _ {} | sort > "$work/right"
if [ -n "$update" ]; then
	sort -u -o "$here/expected.txt" "$work/right" "$here/expected.txt"
	echo "expected: $(wc -l < "$here/expected.txt") programs print what a PSP prints"
	exit 0
fi
comm -23 "$work/run" "$work/right" | sed 's/^/FAIL: does not print what a PSP prints: /'
echo "expected: $(wc -l < "$work/right") of $(wc -l < "$work/run") programs print what a PSP prints"
[ "$(wc -l < "$work/right")" = "$(wc -l < "$work/run")" ]
