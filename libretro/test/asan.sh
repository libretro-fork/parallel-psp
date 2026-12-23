#!/bin/bash
# Every pspautotests program through the software renderer, with a save and a load every 20
# frames, the whole core built under ASan and UBSan:
#   make -C libretro SANITIZE="-fsanitize=address,undefined -fno-sanitize=alignment,vptr -g1" parallel_psp_libretro.so test/lrtest
# Fails on any report, or on a test that does not run its frames.
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
sh "$here/fetch.sh" || exit 1
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/system" "$work/save"
export ASAN_OPTIONS=use_sigaltstack=0:detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1 LRTEST_SYSTEM="$work/system"
run() {
	save=$(mktemp -d -p "$work/save")
	out=$(cd "$(dirname "$1")" && LRTEST_SAVE=$save timeout -k 5 300 "$here/lrtest" "$root/libretro/parallel_psp_libretro.so" "$1" 60 20 2>&1)
	rm -rf "$save"
	name=${1#$root/pspautotests/tests/}
	if echo "$out" | grep -q "runtime error\|ERROR: AddressSanitizer"; then
		echo "FAIL: $name"; echo "$out" | grep -A12 "runtime error\|ERROR: AddressSanitizer" | head -16
	elif ! echo "$out" | grep -q '^@@ frames='; then
		echo "FAIL: $name did not run"; echo "$out" | tail -5
	else
		echo "ok: $name"
	fi
}
export -f run
export here root work
find "$root/pspautotests/tests" -name '*.prx' | sort | xargs -P"$(nproc)" -I{} bash -c 'run "$@"' _ {} > "$work/results"
grep -v '^ok: ' "$work/results"
n=$(grep -c '^ok: ' "$work/results")
echo "asan, ubsan: $n tests clean"
! grep -q '^FAIL' "$work/results"
