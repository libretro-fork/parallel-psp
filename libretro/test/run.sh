#!/bin/bash
# Image, codec and boot checks for the core. Run from the repo root after
# "make -C libretro test-tools". Needs what make_vectors.py needs.
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
sh "$here/fetch.sh"
# All that is made goes with it.
TMPDIR=$(mktemp -d)
export TMPDIR
trap 'rm -rf "$TMPDIR"' EXIT
data=${1:-$(mktemp -d)}
python3 "$here/make_vectors.py" "$data" "$root/pspautotests/tests/cpu/cpu_alu/cpu_alu.prx"

"$here/atrac3ptest"
"$here/mediatest"
"$here/gldelayedtest"
"$here/sasreverbtest"
"$here/leaftest"
"$here/d3d9shadertest"
"$here/memarenatest"
"$here/audiotest" "$root/pspautotests/tests/audio"
"$here/metimetest"
"$here/swmathtest"
"$here/simdtest"
"$here/softjitabitest"
"$here/texdecodetest"
"$here/texcachetest"
"$here/drawenginetest"
"$here/gpulisttest"
"$here/keymaptest"
"$here/indexboundstest"
"$here/extlibtest"
"$here/tesscachetest"
ASAN_OPTIONS=detect_leaks=1 "$here/tesscachetest-asan"
"$here/gluploadtest"
"$here/glrendertest"
"$here/videomemtest"
"$here/vkvideotest"
"$here/vkheaptest"
"$here/vkpushtest"
"$here/kerneltest"
"$here/nettest"
"$here/osktest"
"$here/moduletest" "$data/mod"
mkdir -p "$data/cheats"
rm -rf "$data/cheats/Cheats"
"$here/cputest"
"$here/irtest"
"$here/jittest"
[ ! -x "$here/jittest32" ] || "$here/jittest32"
"$here/vertextest"
"$here/drawtest"
"$here/armemittest"
"$here/arm64emittest"
"$here/riscvemittest"
"$here/loongarch64emittest"
mkdir -p "$data/settings"
"$here/settingstest" "$root/assets" "$data/settings"
"$here/updatertest" "$data/updater"
"$here/coretest" "$data/cheats" "$root/assets/flash0/font/ltn0.pgf"
# The Vulkan heap is C89 for MSVC: no C99 in it.
cc -std=c89 -ansi -pedantic -Werror=pedantic -Werror=declaration-after-statement -Wno-long-long \
	-Wall -Wextra -Werror -isystem "$root" -fsyntax-only "$root/Common/GPU/Vulkan/VulkanHeap.c"
"$here/codectest" "$data"
for img in test.iso test.cso test16k.cso test_align.cso test_pad.cso test.chd test_zstd.chd test_zlib.chd test_lzma.chd test_huff.chd test_big.chd stored.zip deflated.zip; do
	"$here/blocktest" "$data/test.iso" "$data/$img"
done
"$here/blocktest" "$data/test.iso" "$data/test.iso" ram
"$here/blocktest" "$data/test.iso" "$data/deflated.zip" ram
"$here/fstest" "$data/fs"
"$here/iotest" "$data/io"
"$here/savetest" "$data/save"
mkdir -p "$data/disc"
"$here/disctest" "$data/disc" "$data/test.cso" "$data/test16k.cso" "$data/test_align.cso" "$data/test.chd" "$data/test_zstd.chd" \
	"$data/test_zlib.chd" "$data/test_lzma.chd" "$data/test_huff.chd" "$data/test_big.chd"
for img in wrap1.iso wrap2.iso udf8.iso udf16.iso plain.cso demo.pbp; do
	"$here/blocktest" "$data/disc/ref.iso" "$data/disc/$img"
done

# Every container boots to the same exit, frames and output as the ISO.
sys=$(mktemp -d)
mkdir -p "$sys/PPSSPP"
cp -r "$root/assets/." "$sys/PPSSPP/"
ref=
for img in test.iso test.cso test.chd test_zstd.chd stored.zip deflated.zip; do
	save=$(mktemp -d)
	line=$(LRTEST_SYSTEM=$sys LRTEST_SAVE=$save "$here/lrtest" "$root/libretro/parallel_psp_libretro.so" "$data/$img" 600 | grep '^@@' | sed -E 's/ dupe=[0-9]+//')
	rm -rf "$save"
	echo "$img $line"
	case "$line" in *exit=1*) ;; *) echo "FAIL: $img did not run to its exit"; exit 1;; esac
	[ -z "$ref" ] && ref=$line
	[ "$line" = "$ref" ] || { echo "FAIL: $img differs from test.iso"; exit 1; }
done
save=$(mktemp -d)
(cd "$root/pspautotests/tests/gpu/primitives" && LRTEST_SYSTEM=$sys LRTEST_SAVE=$save timeout -k 5 300 \
	"$here/gpustatstest" "$root/pspautotests/tests/gpu/primitives/triangles.prx")
rm -rf "$save"
# The GL backend runs the emulator on a thread of its own. Drive it through every
# path that pauses or stops that thread; Mesa's llvmpipe is enough.
mkdir -p "$data/gl"
unzip -o -q "$root/frametests/dumps/Depth/15826 hot pixel ULUS10298.zip" -d "$data/gl"
save=$(mktemp -d)
LRTEST_SYSTEM=$sys LRTEST_SAVE=$save timeout -k 5 300 "$here/lrgltest" "$root/libretro/parallel_psp_libretro.so" "$data/gl/15826 hot pixel ULUS10298.ppdmp" 300 \
	|| { echo "FAIL: GL backend run"; exit 1; }
rm -rf "$save"
# The same dump without the stops: it shows one picture, so every lit frame
# must be that one, with no GL errors.
save=$(mktemp -d)
out=$(LRGL_PLAIN=1 LRGL_FRAMES=1 LRTEST_SYSTEM=$sys LRTEST_SAVE=$save timeout -k 5 300 "$here/lrgltest" \
	"$root/libretro/parallel_psp_libretro.so" "$data/gl/15826 hot pixel ULUS10298.ppdmp" 120) || { echo "FAIL: GL plain run"; exit 1; }
rm -rf "$save"
pictures=$(echo "$out" | grep '^@lit ' | sort -u | wc -l)
echo "gl plain: $(echo "$out" | grep '^@@') pictures=$pictures"
case "$out" in *"gl_errors=0"*) ;; *) echo "FAIL: GL errors"; exit 1;; esac
[ "$pictures" -eq 1 ] || { echo "FAIL: GL showed $pictures different pictures of one"; exit 1; }
# Nothing reads debug groups on a plain context, so the core must not push any;
# a debug context gets them, and the same picture.
case "$out" in *" debug_groups=0"*) ;; *) echo "FAIL: debug groups on a plain context"; exit 1;; esac
save=$(mktemp -d)
dbg=$(LRGL_DEBUG_CONTEXT=1 LRGL_PLAIN=1 LRGL_FRAMES=1 LRTEST_SYSTEM=$sys LRTEST_SAVE=$save timeout -k 5 300 "$here/lrgltest" \
	"$root/libretro/parallel_psp_libretro.so" "$data/gl/15826 hot pixel ULUS10298.ppdmp" 120) || { echo "FAIL: GL debug context run"; exit 1; }
rm -rf "$save"
echo "gl debug: $(echo "$dbg" | grep '^@@')"
case "$dbg" in *" debug_groups=0"*) echo "FAIL: no debug groups on a debug context"; exit 1;; esac
[ "$(echo "$dbg" | grep '^@lit ' | sort -u)" = "$(echo "$out" | grep '^@lit ' | sort -u)" ] || { echo "FAIL: debug context picture differs"; exit 1; }
# A context loss recreates every GPU object; the picture after it must not change.
save=$(mktemp -d)
ctx=$(LRGL_CONTEXT_ONLY=1 LRGL_FRAMES=1 LRTEST_SYSTEM=$sys LRTEST_SAVE=$save timeout -k 5 300 "$here/lrgltest" \
	"$root/libretro/parallel_psp_libretro.so" "$data/gl/15826 hot pixel ULUS10298.ppdmp" 160) || { echo "FAIL: GL context loss run"; exit 1; }
rm -rf "$save"
echo "gl context loss: $(echo "$ctx" | grep '^@@')"
[ "$(echo "$ctx" | grep '^@lit ' | sort -u)" = "$(echo "$out" | grep '^@lit ' | sort -u)" ] || { echo "FAIL: picture changed across a context loss"; exit 1; }
# Lost output goes dark rather than wrong. How long the new context takes to show
# anything depends on timing, but well after the loss every frame is lit again.
ctx_dark=$(echo "$ctx" | grep -E '^@(lit|dark)' | tail -n 20 | grep -c '^@dark' || true)
[ "$ctx_dark" -eq 0 ] || { echo "FAIL: $ctx_dark of the last 20 frames dark after a context loss"; exit 1; }
# Savestates every 20 frames: a too-small frontend buffer is refused untouched,
# and every state round trips.
save=$(mktemp -d)
line=$(LRTEST_SYSTEM=$sys LRTEST_SAVE=$save timeout -k 5 300 "$here/lrtest" "$root/libretro/parallel_psp_libretro.so" \
	"$data/gl/15826 hot pixel ULUS10298.ppdmp" 120 20 | grep -E '^(@@|FAIL)')
rm -rf "$save"
echo "states $line"
case "$line" in *FAIL*) echo "FAIL: savestates"; exit 1;; *frames=120*) ;; *) echo "FAIL: savestate run stopped early"; exit 1;; esac
# Run-ahead and rewind load a state saved a moment before, so a save and load must
# change nothing: each test runs to its end without states and with a round trip
# every frame, and must show, play and print the same. These cover the kernel's
# waits and callbacks, the display set up at boot, GE transfers into VRAM, the
# ATRAC and MP3 decoders' history, and the H.264 decoder's pictures with the stream
# not yet decoded.
for t in threads/callbacks/intrnotify threads/callbacks/waittypes threads/scheduling/syscallkinds \
		gpu/transfer/mirrors gpu/transfer/overlap gpu/ge/edramswizzle cpu/cpu_alu/cpu_alu \
		audio/atrac/replay audio/mp3/mp3test audio/mp3/stream \
		video/mpeg/basic video/pmf/pmf video/pmf_simple/pmf_simple audio/atrac/sas; do
	dir="$root/pspautotests/tests/$(dirname "$t")"
	prx="$root/pspautotests/tests/$t.prx"
	for every in 0 1; do
		save=$(mktemp -d)
		res=$(cd "$dir" && LRTEST_LOG="$save/log" LRTEST_SYSTEM=$sys LRTEST_SAVE=$save timeout -k 5 300 \
			"$here/lrtest" "$root/libretro/parallel_psp_libretro.so" "$prx" 900 $every | grep -E '^(@@ frames|FAIL)' | sed -E 's/ dupe=[0-9]+//')
		printed=$(grep -E '^\[(x|r| |n|-)\]|^\[sceIo\]' "$save/log" | md5sum)
		rm -rf "$save"
		if [ $every = 0 ]; then res0=$res; printed0=$printed; else res1=$res; printed1=$printed; fi
	done
	echo "round trip $t: $res1"
	case "$res1" in *exit=1*) ;; *) echo "FAIL: $t did not run to its end with savestates"; exit 1;; esac
	[ "$res0" = "$res1" ] && [ "$printed0" = "$printed1" ] || { echo "FAIL: $t changes across savestate round trips ($res0)"; exit 1; }
done
# A load changes nothing the run goes on to save: a run that loads another's state at a frame
# saves the states that run saved after it, byte for byte. What isn't in the state but decides
# what happens next - the time the running thread was switched in, where video frames are (the
# GE time of drawing them), the SAS mixer's buffer, a context's unset fields - shows here.
for tf in audio/atrac/sas:188 video/pmf/pmf:100 video/mpeg/basic:40 audio/timing/meshare:6; do
	t=${tf%:*}; at=${tf#*:}
	dir="$root/pspautotests/tests/$(dirname "$t")"
	prx="$root/pspautotests/tests/$t.prx"
	ref=$(mktemp -d); save=$(mktemp -d)
	(cd "$dir" && LRTEST_STATE_FROM=$at LRTEST_STATE_DIR=$ref LRTEST_SAVE_ONLY=1 LRTEST_SYSTEM=$sys LRTEST_SAVE=$save \
		timeout -k 5 300 "$here/lrtest" "$root/libretro/parallel_psp_libretro.so" "$prx" $((at + 5)) 1 >/dev/null)
	line=$(cd "$dir" && LRTEST_LOAD="$at:$ref/state$(printf %05d "$at").bin" LRTEST_STATE_FROM=$((at + 1)) LRTEST_COMPARE=$ref \
		LRTEST_SAVE_ONLY=1 LRTEST_SYSTEM=$sys LRTEST_SAVE=$save timeout -k 5 300 \
		"$here/lrtest" "$root/libretro/parallel_psp_libretro.so" "$prx" $((at + 5)) 1 | grep -E '^(@@ loaded|FAIL)' | tr '\n' ' ')
	rm -rf "$ref" "$save"
	echo "state convergence $t@$at: $line"
	case "$line" in *FAIL*) echo "FAIL: $t: a load at frame $at changes what is saved after it"; exit 1;; "@@ loaded"*) ;; *) echo "FAIL: $t: no load"; exit 1;; esac
done
# Saving straight after a load gives back the state loaded, with video decoding.
save=$(mktemp -d)
line=$(cd "$root/pspautotests/tests/video/pmf" && LRTEST_IDEMPOTENT=1 LRTEST_SYSTEM=$sys LRTEST_SAVE=$save timeout -k 5 300 \
	"$here/lrtest" "$root/libretro/parallel_psp_libretro.so" "$root/pspautotests/tests/video/pmf/pmf.prx" 120 1 | grep -E '^(@@ frames|FAIL)')
rm -rf "$save"
echo "state idempotence: $line"
case "$line" in *FAIL*) echo "FAIL: a state saved after loading differs"; exit 1;; *frames=120*) ;; *) echo "FAIL: idempotence run stopped early"; exit 1;; esac
# A load keeps the JIT's blocks whose code it leaves unchanged. Whatever the JIT then runs
# has to match the IR interpreter, which starts over at every load: going back over the
# same code (rewind), and loading a state from another program, whose code sits at the
# same addresses and must replace every block compiled before.
jit_vs_ir() {
	local out=
	for cpu in JIT "IR JIT"; do
		save=$(mktemp -d)
		res=$(cd "$1" && LRTEST_LOG="$save/log" LRTEST_OPT="ppsspp_cpu_core=$cpu" LRTEST_SYSTEM=$sys LRTEST_SAVE=$save \
			timeout -k 5 300 "$here/lrtest" "$root/libretro/parallel_psp_libretro.so" "$2" "$3" | grep -E '^(@@|FAIL)' \
			| sed -E 's/ dupe=[0-9]+//; s/ video_digest=[0-9a-f]+//' | tr '\n' ' ')
		res="$res printed=$(grep -E '^\[(x|r| |n|-)\]|^\[sceIo\]' "$save/log" | md5sum | cut -c1-12)"
		rm -rf "$save"
		[ -z "$out" ] && out=$res
		[ "$res" = "$out" ] || { echo "FAIL: $4: JIT and IR interpreter differ ($out / $res)"; exit 1; }
	done
	echo "$4: $out"
	case "$out" in *FAIL*) echo "FAIL: $4 savestates"; exit 1;; esac
}
LRTEST_REWIND=16 jit_vs_ir "$root/pspautotests/tests/video/pmf" "$root/pspautotests/tests/video/pmf/pmf.prx" 300 "jit rewind"
other=$(mktemp -d)
(cd "$root/pspautotests/tests/gpu/ge" && LRTEST_STATE_DIR=$other LRTEST_OPT="ppsspp_cpu_core=JIT" LRTEST_SYSTEM=$sys LRTEST_SAVE=$other \
	timeout -k 5 300 "$here/lrtest" "$root/libretro/parallel_psp_libretro.so" "$root/pspautotests/tests/gpu/ge/edramswizzle.prx" 12 10 >/dev/null)
[ -f "$other/state00010.bin" ] || { echo "FAIL: no state from edramswizzle"; exit 1; }
LRTEST_LOAD="3:$other/state00010.bin" jit_vs_ir "$root/pspautotests/tests/threads/callbacks" \
	"$root/pspautotests/tests/threads/callbacks/intrnotify.prx" 200 "jit other program's state"
rm -rf "$other"
# Software output converts the display once, into the frontend's own buffer
# when it lends one (with padded rows) and otherwise into the core's: the
# pictures must match, cropped or not.
for crop in disabled enabled; do
	ref=
	for swfb in "" 1; do
		save=$(mktemp -d)
		out=$(LRTEST_SWFB=$swfb LRTEST_OPT="ppsspp_cropto16x9=$crop" LRTEST_SYSTEM=$sys LRTEST_SAVE=$save timeout -k 5 300 "$here/lrtest" \
			"$root/libretro/parallel_psp_libretro.so" "$data/gl/15826 hot pixel ULUS10298.ppdmp" 120 | grep '^@@')
		rm -rf "$save"
		line=$(echo "$out" | head -1 | sed -E 's/ dupe=[0-9]+//')
		echo "software crop=$crop swfb=${swfb:-0} $line"
		case "$line" in *frames=120*) ;; *) echo "FAIL: software output run"; exit 1;; esac
		[ -n "$swfb" ] && { echo "$out" | grep -q '^@@ swfb=120$' || { echo "FAIL: frontend buffer not used"; exit 1; }; }
		[ -z "$ref" ] && ref=$line
		[ "$line" = "$ref" ] || { echo "FAIL: software output differs with the frontend buffer"; exit 1; }
	done
done

# The Vulkan device, negotiated as RetroArch does (v2: made through the
# frontend's vkCreateDevice wrapper, which adds what the frontend needs, e.g.
# for Driver Pacing) and as a frontend without v2 does (v1), under the
# validation layer. Mesa's lavapipe is enough.
for offer in 2 1; do
	expect=0
	[ "$offer" -ge 2 ] && expect=1
	save=$(mktemp -d)
	VKN_OFFER=$offer VKN_EXPECT_WRAPPER=$expect VKN_DIR=$save timeout -k 5 300 "$here/vk_negotiate" \
		"$root/libretro/parallel_psp_libretro.so" "$data/test.iso" ppsspp_backend=vulkan \
		|| { echo "FAIL: Vulkan negotiation v$offer"; exit 1; }
	rm -rf "$save"
done
# Frames on Vulkan, as a frontend runs them, under the validation layer:
# every frame shows a picture, at native and at an upscaled resolution, and
# recording on the render thread or without it gives the same pictures.
ref=
for run in "480x272 Up to 1" "480x272 No buffer" "1440x816 Up to 1"; do
	res=${run%% *}
	inflight=${run#* }
	out=$(VKN_FRAMES=120 VKN_DIR="$sys" timeout -k 5 600 "$here/vk_negotiate" \
		"$root/libretro/parallel_psp_libretro.so" "$data/gl/15826 hot pixel ULUS10298.ppdmp" \
		ppsspp_backend=vulkan ppsspp_internal_resolution=$res "ppsspp_inflight_frames=$inflight") \
		|| { echo "FAIL: Vulkan frames, $run"; exit 1; }
	line=$(echo "$out" | grep 'frames=')
	echo "vulkan $run: $line"
	case "$line" in *"frames=120 shown=120 "*) ;; *) echo "FAIL: Vulkan frames, $run"; exit 1;; esac
	if [ "$res" = 480x272 ]; then
		[ -z "$ref" ] && ref=$line
		[ "$line" = "$ref" ] || { echo "FAIL: Vulkan pictures differ without the render thread"; exit 1; }
	fi
done
# A frontend that offers no internal resolution option (or a value the core doesn't know)
# leaves the standalone default, auto, which used to size the output images 0x0 and crash.
out=$(VKN_FRAMES=60 VKN_DIR="$sys" timeout -k 5 600 "$here/vk_negotiate" \
	"$root/libretro/parallel_psp_libretro.so" "$data/gl/15826 hot pixel ULUS10298.ppdmp" ppsspp_backend=vulkan) \
	|| { echo "FAIL: Vulkan frames without a resolution option"; exit 1; }
echo "vulkan no resolution option: $(echo "$out" | grep 'frames=')"
case "$out" in *"frames=60 shown=60 "*) ;; *) echo "FAIL: Vulkan frames without a resolution option"; exit 1;; esac
# A texture whose palette changes every frame is built anew every frame. Vulkan and OpenGL upload
# it into the image of one the cache dropped (GPU/Common/TextureRecycler.h) instead of making an
# image on the draw path: most of them on Vulkan, and on OpenGL, where the count of frames the
# emulator thread gets through varies, at least some.
out=$(VKN_VERBOSE=1 VKN_FRAMES=600 VKN_DIR="$sys" timeout -k 5 600 "$here/vk_negotiate" \
	"$root/libretro/parallel_psp_libretro.so" "$root/pspautotests/demos/clut.pbp" ppsspp_backend=vulkan 2>&1) \
	|| { echo "FAIL: Vulkan palette demo"; exit 1; }
line=$(echo "$out" | grep 'textures built' | tail -n 1)
echo "vulkan palette demo: $line"
built=$(echo "$line" | sed -n 's/.* \([0-9][0-9]*\) textures built, \([0-9][0-9]*\) of them.*/\1/p')
kept=$(echo "$line" | sed -n 's/.* \([0-9][0-9]*\) textures built, \([0-9][0-9]*\) of them.*/\2/p')
[ -n "$built" ] && [ "$built" -ge 300 ] && [ $((kept * 2)) -ge "$built" ] \
	|| { echo "FAIL: Vulkan made an image for most of the palette demo's textures"; exit 1; }
save=$(mktemp -d)
out=$(LRTEST_VERBOSE=1 LRTEST_SYSTEM=$sys LRTEST_SAVE=$save timeout -k 5 300 "$here/lrgltest" \
	"$root/libretro/parallel_psp_libretro.so" "$root/pspautotests/demos/clut.pbp" 900 2>&1) \
	|| { echo "FAIL: GL palette demo"; exit 1; }
rm -rf "$save"
line=$(echo "$out" | grep 'textures built' | tail -n 1)
echo "gl palette demo: $line"
kept=$(echo "$line" | sed -n 's/.* textures built, \([0-9][0-9]*\) of them.*/\1/p')
[ -n "$kept" ] && [ "$kept" -ge 1 ] || { echo "FAIL: GL made a texture for each of the palette demo's textures"; exit 1; }

# Multisampling takes an extension that is a part of newer Vulkan than the frontend's instance:
# its function was missing then, and the first pass with more than one sample crashed.
out=$(VKN_FRAMES=20 VKN_DIR="$sys" timeout -k 5 600 "$here/vk_negotiate" \
	"$root/libretro/parallel_psp_libretro.so" "$data/gl/15826 hot pixel ULUS10298.ppdmp" ppsspp_backend=vulkan ppsspp_mulitsample_level=x4) \
	|| { echo "FAIL: Vulkan with 4 samples"; exit 1; }
echo "vulkan 4 samples: $(echo "$out" | grep 'frames=')"
case "$out" in *"frames=20 shown=20 "*) ;; *) echo "FAIL: Vulkan with 4 samples"; exit 1;; esac

# With a frontend that has a temporal upscaler: motion vectors and depth come with the pictures. This
# scene leaves a depth image on its way to another layout when the pass for them begins.
unzip -o -q "$root/frametests/dumps/Depth/19960 GTA clipping issue from issue ULET00417_0001.zip" -d "$data/gl"
out=$(VKN_UPSCALER=960,544 VKN_FRAMES=25 VKN_DIR="$sys" timeout -k 5 600 "$here/vk_negotiate" \
	"$root/libretro/parallel_psp_libretro.so" "$data/gl/19960 GTA clipping issue from issue ULET00417_0001.ppdmp" ppsspp_backend=vulkan) \
	|| { echo "FAIL: Vulkan with a temporal upscaler"; exit 1; }
line=$(echo "$out" | grep 'motion vectors')
echo "vulkan temporal upscaler: $line"
case "$line" in *" "[1-9]*" frames came with motion vectors"*) ;; *) echo "FAIL: no motion vectors from Vulkan"; exit 1;; esac

# Without buffer effects the game draws into the frontend's picture itself: it was cleared after
# that, and all was black.
for backend in opengl vulkan; do
	save=$(mktemp -d)
	if [ $backend = vulkan ]; then
		for scene in shading renderstate; do
			# (one of its blends reads what is there)
			VKN_PIXELS=$(sed 's/;427,48,963264//' "$data/$scene.pixels") VKN_FRAMES=20 VKN_DIR="$save" timeout -k 5 600 "$here/vk_negotiate" \
				"$root/libretro/parallel_psp_libretro.so" "$data/$scene.ppdmp" ppsspp_backend=vulkan ppsspp_cropto16x9=disabled \
				ppsspp_skip_buffer_effects=enabled > "$save/log" 2>&1 && ! grep -q "validation:\|Failed to make shader" "$save/log" ||
				{ grep -v "mac address" "$save/log" | tail -20; echo "FAIL: $scene without buffer effects on Vulkan"; exit 1; }
		done
	else
		out=$(LRTEST_OPT=ppsspp_skip_buffer_effects=enabled LRGL_FRAMES=1 LRGL_PLAIN=1 LRTEST_SYSTEM=$sys LRTEST_SAVE=$save timeout -k 5 300 "$here/lrgltest" \
			"$root/libretro/parallel_psp_libretro.so" "$data/gl/15826 hot pixel ULUS10298.ppdmp" 300 | grep '^@@ frames') || { echo "FAIL: GL without buffer effects"; exit 1; }
		# (the first frames are black, as many as there are while it boots)
		case "$out" in *" lit=0 "*) echo "$out"; echo "FAIL: nothing without buffer effects on OpenGL"; exit 1;; esac
	fi
	rm -rf "$save"
	echo "$backend without buffer effects: ok"
done

# The pipelines a first run met are made at load on the next: no bind waits for it to be made
# then. The first run's count is what a first sight still costs the draw path.
vks=$(mktemp -d)
mkdir -p "$vks/PPSSPP"
ln -s "$root/assets" "$vks/PPSSPP/assets"
for pass in first second; do
	out=$(VKN_VERBOSE=1 VKN_FRAMES=20 VKN_DIR="$vks" timeout -k 5 600 "$here/vk_negotiate" \
		"$root/libretro/parallel_psp_libretro.so" "$data/gl/15826 hot pixel ULUS10298.ppdmp" ppsspp_backend=vulkan 2>&1) \
		|| { echo "$out" | tail -n 3; echo "FAIL: Vulkan pipeline binds, $pass run"; exit 1; }
	line=$(echo "$out" | grep 'pipeline binds waited' | tail -n 1 | sed 's/^.*Vulkan: //')
	echo "vulkan $pass run: $line"
	[ -n "$line" ] || { printf '%s\n' "$out" | tail -n 20; echo "FAIL: no Vulkan pipeline bind counts"; exit 1; }
	if [ "$pass" = second ]; then
		case "$line" in "0 pipeline binds waited"*) ;; *) echo "FAIL: Vulkan pipeline binds waited on a second run"; exit 1;; esac
	fi
done
# One that is cut off, or whose counts are nonsense, is no reason not to run.
cache=$(find "$vks" -name '*.vkshadercache' | head -n 1)
[ -n "$cache" ] || { echo "FAIL: no Vulkan shader cache"; exit 1; }
cp "$cache" "$vks/whole"
for damage in "cut 60" "cut 200" "counts"; do
	if [ "$damage" = counts ]; then
		cp "$vks/whole" "$cache"
		printf '\377\377\377\377' | dd of="$cache" bs=1 seek=16 conv=notrunc 2>/dev/null
	else
		head -c "${damage#cut }" "$vks/whole" > "$cache"
	fi
	out=$(VKN_FRAMES=5 VKN_DIR="$vks" timeout -k 5 600 "$here/vk_negotiate" \
		"$root/libretro/parallel_psp_libretro.so" "$data/gl/15826 hot pixel ULUS10298.ppdmp" ppsspp_backend=vulkan) \
		|| { echo "FAIL: Vulkan with a damaged shader cache ($damage)"; exit 1; }
	case "$out" in *"frames=5 shown=5 "*) ;; *) echo "FAIL: Vulkan with a damaged shader cache ($damage)"; exit 1;; esac
done
echo "vulkan damaged shader cache: ok"
rm -rf "$vks"
# What a frontend does between two runs, while the core has a frame open for a pipeline that is
# being made (a first run, so a fresh directory each): the frame is ended first, and the same
# pictures come. A context reset alone is what a video reinit that keeps the context sends; it
# must also work between plain frames.
ref=
for act in context-any context destroy state reset; do
	vks=$(mktemp -d)
	mkdir -p "$vks/PPSSPP"
	ln -s "$root/assets" "$vks/PPSSPP/assets"
	out=$(VKN_ON_HELD=$act VKN_FRAMES=20 VKN_DIR="$vks" timeout -k 5 600 "$here/vk_negotiate" \
		"$root/libretro/parallel_psp_libretro.so" "$data/gl/15826 hot pixel ULUS10298.ppdmp" ppsspp_backend=vulkan 2>&1) \
		|| { echo "$out" | tail -n 3; echo "FAIL: Vulkan, $act between runs"; exit 1; }
	rm -rf "$vks"
	line=$(echo "$out" | grep 'frames=')
	echo "vulkan $act: $line"
	echo "$out" | grep -q "with a frame open" || { echo "FAIL: Vulkan, $act was not done"; exit 1; }
	case "$line" in *"frames=20 shown=20 "*) ;; *) echo "FAIL: Vulkan, $act between runs"; exit 1;; esac
	# (a reset starts the content over: other pictures)
	if [ "$act" != reset ]; then
		[ -z "$ref" ] && ref=$line
		[ "$line" = "$ref" ] || { echo "FAIL: Vulkan pictures differ after $act"; exit 1; }
	fi
done
# The same on OpenGL: the programs a first run linked for its draws are linked at load on the
# next, none for a draw inside a frame.
save=$(mktemp -d)
for pass in first second; do
	out=$(LRTEST_VERBOSE=1 LRGL_PLAIN=1 LRTEST_SYSTEM=$sys LRTEST_SAVE=$save timeout -k 5 300 "$here/lrgltest" \
		"$root/libretro/parallel_psp_libretro.so" "$data/gl/15826 hot pixel ULUS10298.ppdmp" 40 2>&1) \
		|| { echo "$out" | tail -n 3; echo "FAIL: OpenGL program links, $pass run"; exit 1; }
	line=$(echo "$out" | grep 'programs linked' | tail -n 1 | sed 's/^.*OpenGL: //')
	echo "gl $pass run: $line"
	[ -n "$line" ] || { printf '%s\n' "$out" | tail -n 20; echo "FAIL: no OpenGL program link counts"; exit 1; }
	if [ "$pass" = second ]; then
		case "$line" in *", 0 of them for a draw inside a frame"*) ;; *) echo "FAIL: OpenGL programs linked for a draw on a second run"; exit 1;; esac
	fi
done
rm -rf "$save"
# Pictures whose pixels are known (Tools/MakeTestDumps.py): flat shaded triangles in the colour
# of their last vertex, a cell for each piece of render state, and textures, lights and fog as
# the software renderer shows them.
python3 "$root/Tools/MakeTestDumps.py" --check || { echo "FAIL: the test dumps are stale"; exit 1; }

# Once a game is running the core takes nothing from the heap: a rotating cube (interrupts and
# display lists every frame), a spline surface (the tessellator) and a demo that logs an unknown
# syscall every frame, each counted over its second half.
for spec in "cubevfpu.prx 600 300" "splinesurface.pbp 40 20" "minifire.pbp 80 40"; do
	set -- $spec
	save=$(mktemp -d)
	count=$(LRTEST_ALLOCS=$3 LRTEST_SYSTEM=$sys LRTEST_SAVE=$save "$here/lrtest" "$root/libretro/parallel_psp_libretro.so" \
		"$root/pspautotests/demos/$1" $2 | sed -n 's/^@@ allocs from=[0-9]* count=//p')
	rm -rf "$save"
	echo "allocations while running $1: $count"
	[ "$count" = 0 ] || { echo "FAIL: $1 took $count allocations from frame $3 on"; exit 1; }
done

# Nor do the states that run-ahead and rewind save and load as it runs, whatever there is to be made
# again: threads, open files and directories, music, a video's parts (but what libretro-common's H.264
# decoder takes for its pictures, a few for each load).
for spec in "demos/cubevfpu.prx 200 0" "demos/fileiotest.pbp 200 0" "tests/audio/atrac/decode.prx 200 0" \
		"tests/audio/mp3/getsumdecoded.prx 200 0" "tests/audio/timing/meshare.prx 200 0" "tests/video/mpeg/basic.prx 90 6"; do
	set -- $spec
	save=$(mktemp -d)
	line=$(LRTEST_REWIND=4 LRTEST_ALLOCS=20 LRTEST_SYSTEM=$sys LRTEST_SAVE=$save "$here/lrtest" "$root/libretro/parallel_psp_libretro.so" \
		"$root/pspautotests/$1" $2 | sed -n 's/^@@ rewinds=//p')
	rm -rf "$save"
	loads=${line%% *}
	count=${line##*=}
	echo "allocations by the states of $1: $count in $loads"
	[ "${loads:-0}" -gt 0 ] && [ "$count" -le $((loads * $3)) ] || { echo "FAIL: the states of $1 took $count allocations"; exit 1; }
done

# The core reports through the log and carries on: no prints, traps, dialogs or exits in it.
(cd "$root" && python3 Tools/CheckNoTraps.py) || exit 1
# Each of the renderers' fixed shaders is in the bank, whose sources are what the core writes now.
(cd "$root" && python3 Tools/BuildVulkanShaderBank.py --check) || exit 1
# New code is C89, and nothing reads the host's clock.
(cd "$root" && python3 Tools/CheckSource.py) || exit 1
# The bundled libraries are held to it by what the built core imports.
if command -v nm >/dev/null 2>&1; then
	bad=$(nm -D --undefined-only "$root/libretro/parallel_psp_libretro.so" 2>/dev/null | awk '{print $NF}' | sed 's/@.*//' |
		grep -xE 'abort|exit|_exit|_Exit|quick_exit|printf|puts|putchar|perror|__assert_fail' | sort -u | tr '\n' ' ')
	[ -z "$bad" ] || { echo "FAIL: the core imports $bad"; exit 1; }
fi
for scene in flatshade renderstate shading stencilload widestate; do
	pixels=$(cat "$here/data/$scene.pixels")
	save=$(mktemp -d)
	out=$(LRGL_PIXELS=$pixels LRGL_PLAIN=1 LRTEST_SYSTEM=$sys LRTEST_SAVE=$save timeout -k 5 300 "$here/lrgltest" \
		"$root/libretro/parallel_psp_libretro.so" "$here/data/$scene.ppdmp" 120) || { echo "$out" | tail -n 3; echo "FAIL: $scene on OpenGL"; exit 1; }
	rm -rf "$save"
	echo "gl $scene: $(echo "$out" | grep '^@@')"
	out=$(VKN_PIXELS=$pixels VKN_FRAMES=60 VKN_DIR="$sys" timeout -k 5 600 "$here/vk_negotiate" \
		"$root/libretro/parallel_psp_libretro.so" "$here/data/$scene.ppdmp" ppsspp_backend=vulkan ppsspp_cropto16x9=disabled) \
		|| { echo "$out" | tail -n 3; echo "FAIL: $scene on Vulkan"; exit 1; }
	echo "vulkan $scene: $(echo "$out" | grep 'frames=')"
done

echo "All image and codec checks passed."
