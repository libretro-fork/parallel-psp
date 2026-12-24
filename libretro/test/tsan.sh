#!/bin/bash
# The core under ThreadSanitizer, built with
#   make -C libretro SANITIZE="-fsanitize=thread -g1" parallel_psp_libretro.so test/lrtest test/lrgltest test/vk_negotiate
# Demos and tests on the software renderer, OpenGL and Vulkan, through save states, option
# changes, context resets, core resets and unload, and consoles on a link bus (link.sh, which
# takes the same argument). Fails on a report tsan.supp does not name,
# or on a run that does not finish its frames.
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
sh "$here/fetch.sh" || exit 1
core=$root/libretro/parallel_psp_libretro.so
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/system"
export TSAN_OPTIONS="halt_on_error=0 history_size=4 suppressions=$here/tsan.supp"
export LRTEST_SYSTEM="$work/system"
fail=0

# name, directory, then the command and its environment
check() {
	name=$1; dir=$2; shift 2
	save=$(mktemp -d -p "$work")
	out=$(cd "$dir" && LRTEST_SAVE=$save VKN_DIR=$save timeout -k 5 900 env "$@" 2>&1)
	if echo "$out" | grep -q "WARNING: ThreadSanitizer"; then
		echo "FAIL: $name"; echo "$out" | grep -A30 "WARNING: ThreadSanitizer" | head -70; fail=1
	elif ! echo "$out" | grep -q 'frames='; then
		echo "FAIL: $name did not run"; echo "$out" | tail -5; fail=1
	else
		echo "ok: $name"
	fi
}

demos=$root/pspautotests/demos
# The software renderer's worker threads, with a save and a load every 20 frames.
check "software cube" "$demos" "$here/lrtest" "$core" "$demos/cubevfpu.prx" 120 20
check "software curves" "$demos" "$here/lrtest" "$core" "$demos/splinesurface.pbp" 40
check "software video" "$root/pspautotests/tests/video/pmf" "$here/lrtest" "$core" "$root/pspautotests/tests/video/pmf/pmf.prx" 120 30
# Draws that add to a state the workers are drawing with, and mixing on the SAS thread.
tests=$root/pspautotests/tests
check "software curves, states" "$tests/gpu/primitives" "$here/lrtest" "$core" "$tests/gpu/primitives/bezier.prx" 60 20
check "software lines" "$tests/gpu/exact" "$here/lrtest" "$core" "$tests/gpu/exact/lines.prx" 60 20
check "software sas" "$tests/audio/sascore" "$here/lrtest" "$core" "$tests/audio/sascore/keyon.prx" 60 20
check "software sas pcm" "$tests/audio/sascore" "$here/lrtest" "$core" "$tests/audio/sascore/pcm.prx" 60 20
# OpenGL runs the game on a thread of its own: states, options, context and core resets, unload.
check "gl cube" "$demos" "$here/lrgltest" "$core" "$demos/cubevfpu.prx" 240
check "gl palette" "$demos" "$here/lrgltest" "$core" "$demos/clut.pbp" 240
# A PSP thread whose name the frontend's thread last logged with is deleted on the emu thread.
check "gl umd wait" "$tests/umd/wait" "$here/lrgltest" "$core" "$tests/umd/wait/wait.prx" 30
check "gl context reset" "$demos" LRGL_CONTEXT_ONLY=1 "$here/lrgltest" "$core" "$demos/clut.pbp" 240
# Vulkan compiles pipelines on the worker threads.
check "vulkan palette" "$demos" VKN_FRAMES=300 "$here/vk_negotiate" "$core" "$demos/clut.pbp" ppsspp_backend=vulkan
check "vulkan cube" "$demos" VKN_FRAMES=300 "$here/vk_negotiate" "$core" "$demos/cubevfpu.prx" ppsspp_backend=vulkan
# Consoles on a link bus: what goes between retro_run's thread and the game's
SANITIZE="-fsanitize=thread" bash "$here/link.sh" "$@" || fail=1
[ $fail = 0 ] && echo "tsan: clean"
exit $fail
