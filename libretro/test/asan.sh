#!/bin/bash
# Every pspautotests program through the software renderer, with a save and a load every 20
# frames, then demos on OpenGL and Vulkan, and consoles on a link bus (link.sh, which takes the
# same argument), the whole core built under ASan and UBSan:
#   make -C libretro SANITIZE="-fsanitize=address,undefined -fno-sanitize=alignment,vptr -g1" parallel_psp_libretro.so test/lrtest test/lrgltest test/vk_negotiate
# Fails on any report, a leak included, or on a test that does not run its frames. On OpenGL and
# Vulkan only a leak of the core's own counts: the drivers are not ours.
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
sh "$here/fetch.sh" || exit 1
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/system" "$work/save"
export ASAN_OPTIONS=use_sigaltstack=0:detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 LRTEST_SYSTEM="$work/system"
run() {
	save=$(mktemp -d -p "$work/save")
	# The core is unloaded at the end, and what only it knew of leaks then. libretro-common's
	# H.264 decoder keeps its picture memory for the next one.
	unset LRTEST_KEEP_CORE
	case $1 in */tests/video/*) export LRTEST_KEEP_CORE=1;; esac
	out=$(cd "$(dirname "$1")" && LRTEST_SAVE=$save timeout -k 5 300 "$here/lrtest" "$root/libretro/parallel_psp_libretro.so" "$1" 60 20 2>&1)
	rm -rf "$save"
	name=${1#$root/pspautotests/tests/}
	if echo "$out" | grep -q "runtime error\|ERROR: AddressSanitizer\|ERROR: LeakSanitizer"; then
		echo "FAIL: $name"; echo "$out" | grep -A12 "runtime error\|ERROR: AddressSanitizer\|ERROR: LeakSanitizer" | head -16
	elif ! echo "$out" | grep -q '^@@ frames='; then
		echo "FAIL: $name did not run"; echo "$out" | tail -5
	else
		echo "ok: $name"
	fi
}
export -f run
export here root work
find "$root/pspautotests/tests" -name '*.prx' | sort | xargs -P"$(nproc)" -I{} bash -c 'run "$@"' _ {} > "$work/results"
# name, then the command and its environment
hw() {
	name=$1; shift
	save=$(mktemp -d -p "$work/save")
	out=$(cd "$root/pspautotests/demos" && LRTEST_KEEP_CORE=1 LRTEST_SAVE=$save VKN_DIR=$save LSAN_OPTIONS=max_leaks=1000 timeout -k 5 900 env "$@" 2>&1)
	rm -rf "$save"
	if echo "$out" | grep -q "runtime error\|ERROR: AddressSanitizer"; then
		echo "FAIL: $name"; echo "$out" | grep -A12 "runtime error\|ERROR: AddressSanitizer" | head -16
	elif echo "$out" | sed -n '/ERROR: LeakSanitizer/,$p' | grep -q 'parallel_psp_libretro\| \.\./[A-Za-z]'; then
		echo "FAIL: $name leaks"; echo "$out" | sed -n '/ERROR: LeakSanitizer/,$p' | grep -B4 -A8 -m3 'parallel_psp_libretro\| \.\./[A-Za-z]' | head -40
	elif ! echo "$out" | grep -q 'frames='; then
		echo "FAIL: $name did not run"; echo "$out" | tail -5
	else
		echo "ok: $name"
	fi
}
core=$root/libretro/parallel_psp_libretro.so
demos=$root/pspautotests/demos
{
	hw "gl palette" "$here/lrgltest" "$core" "$demos/clut.pbp" 240
	hw "gl cube, plain" LRGL_PLAIN=1 "$here/lrgltest" "$core" "$demos/cubevfpu.prx" 120
	# This one ends while it boots: no thread ever runs the presets' init steps.
	hw "gl, over before the first frame" "$here/lrgltest" "$core" "$root/pspautotests/tests/gpu/clut/offset.prx" 60
	hw "gl context reset" LRGL_CONTEXT_ONLY=1 "$here/lrgltest" "$core" "$demos/clut.pbp" 240
	hw "vulkan palette" VKN_FRAMES=300 "$here/vk_negotiate" "$core" "$demos/clut.pbp" ppsspp_backend=vulkan
	hw "vulkan cube" VKN_FRAMES=120 "$here/vk_negotiate" "$core" "$demos/cubevfpu.prx" ppsspp_backend=vulkan
} >> "$work/results"
SANITIZE="-fsanitize=address,undefined" bash "$here/link.sh" "$@" >> "$work/results" || echo "FAIL: link" >> "$work/results"
grep -v '^ok: ' "$work/results"
n=$(grep -c '^ok: ' "$work/results")
echo "asan, ubsan: $n runs clean"
! grep -q '^FAIL' "$work/results"
