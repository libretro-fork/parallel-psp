#!/bin/sh
# The Direct3D 12 renderer's checks, in one run: the shader bank as pipeline
# states, the device core by itself, then a frame dump through the core with a
# Direct3D 12 frontend - the software renderer's frames, the hardware
# renderer's with a context loss, its pipeline states made at load the second
# time, both versions of the hand-over, and a temporal upscaler's inputs.
# Tools/d3d12/env.sh says where it runs and what that needs; unzip and git besides.
#   sh Tools/d3d12/check.sh [core.dll]
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
sh "$root/libretro/test/fetch.sh"
core=${1:-$root/libretro/parallel_psp_libretro.dll}

sh "$here/bank_test.sh"
sh "$here/core_test.sh"

. "$here/env.sh"
data=$(mktemp -d)
trap 'rm -rf "$data"' EXIT
unzip -o -q "$root/frametests/dumps/Depth/11216 Pursuit Force UCUS98703.ppdmp.zip" -d "$data"
dump=$(ls "$data"/*.ppdmp | head -n 1)
mkdir -p "$data/save"
save=$(d3d12_path "$data/save")
hardware="ppsspp_software_rendering=disabled"

# run <name> <variables>: 20 frames, the last of them dumped and lit.
run() {
   name=$1
   shift
   if ! env D3D12HOST_DUMP_EVERY=20 D3D12HOST_MIN_LIT=50 D3D12HOST_SAVE_DIR="$save" "$@" \
         sh "$here/d3d12host.sh" "$core" "$dump" 20 "$data/$name" > "$data/$name.log" 2>&1; then
      tail -n 40 "$data/$name.log"
      echo "FAIL: $name"
      exit 1
   fi
   echo "$name:"
   grep -E 'D3D12: [0-9]+ (frames|states made by)|d3d12host\] (frames|interface|upscaler|last)' "$data/$name.log"
}

run software D3D12HOST_VARS="ppsspp_software_rendering=enabled"
run hardware D3D12HOST_VARS="$hardware" D3D12HOST_RESET_AT=8
# No pipeline state is made on the draw path: a key met for the first time
# goes to the workers and its draws are held.
if grep -E 'D3D12: [0-9]+ frames.* [1-9][0-9]* of them inside a frame' "$data/hardware.log"; then
   echo "FAIL: pipeline states made inside a frame"
   exit 1
fi
grep -q 'states made by the workers' "$data/hardware.log" || { echo "FAIL: the first run made no state on a worker"; exit 1; }
# The pipeline states the first run met are made at load, before a frame draws.
run hardware-again D3D12HOST_VARS="$hardware" D3D12HOST_RESET_AT=8
if grep -E 'D3D12: [0-9]+ frames.* [1-9][0-9]* of them inside a frame|states made by the workers' "$data/hardware-again.log"; then
   echo "FAIL: pipeline states made inside a frame or by the workers on the second run"
   exit 1
fi
run version-1 D3D12HOST_VARS="$hardware" D3D12HOST_VERSION=1
run upscaler D3D12HOST_VARS="$hardware" D3D12HOST_UPSCALER="960,544,480,272,4800,2720,1920,1088"
grep -q 'frame 20: 960x544 texture' "$data/upscaler.log" || { echo "FAIL: the upscaler's frame size"; exit 1; }
inputs=$(sed -n 's/.*frames with inputs \([0-9]*\);.*/\1/p' "$data/upscaler.log")
[ "${inputs:-0}" -ge 15 ] || { echo "FAIL: upscaler inputs on $inputs of 20 frames"; exit 1; }
# Pictures whose pixels are known (Tools/MakeTestDumps.py): flat shading, render state,
# textures, lights and fog as the software renderer shows them, a stencil out of memory, and
# a framebuffer wider than the picture.
for scene in flatshade renderstate shading stencilload widestate; do
   dump="$root/libretro/test/data/$scene.ppdmp"
   run $scene D3D12HOST_VARS="$hardware;ppsspp_cropto16x9=disabled" D3D12HOST_MIN_LIT=30 \
      D3D12HOST_PIXELS="$(cat "$root/libretro/test/data/$scene.pixels")"
done
# A texture whose palette changes every frame is built anew every frame: uploaded into the
# resource of one the cache released, for most of them, instead of a resource being made.
mkdir -p "$data/palette"
if ! env D3D12HOST_DUMP_EVERY=600 D3D12HOST_SAVE_DIR="$save" D3D12HOST_VARS="$hardware" \
      sh "$here/d3d12host.sh" "$core" "$root/pspautotests/demos/clut.pbp" 600 "$data/palette" > "$data/palette.log" 2>&1; then
   tail -n 40 "$data/palette.log"
   echo "FAIL: palette demo"
   exit 1
fi
line=$(grep -E 'D3D12: [0-9]+ textures made' "$data/palette.log" | tail -n 1)
echo "palette: $line"
made=$(echo "$line" | sed -n 's/.*D3D12: \([0-9][0-9]*\) textures made, \([0-9][0-9]*\) more.*/\1/p')
reused=$(echo "$line" | sed -n 's/.*D3D12: \([0-9][0-9]*\) textures made, \([0-9][0-9]*\) more.*/\2/p')
[ -n "$made" ] && [ "$reused" -ge 100 ] && [ "$reused" -ge "$made" ] \
   || { echo "FAIL: a resource made for most of the palette demo's textures"; exit 1; }
# The host runs the core faster than the queue runs its frames. A run that would begin a frame
# only to wait for the queue returns instead (libretro's EmuFrame), so the device seldom waits
# for an allocator: it did on most frames.
frames=$(sed -n 's/.*D3D12: \([0-9][0-9]*\) frames,.*/\1/p' "$data/palette.log" | tail -n 1)
queue=$(sed -n 's/.*of the waits, \([0-9][0-9]*\) were for an allocator.*/\1/p' "$data/palette.log" | tail -n 1)
echo "palette: $frames frames, ${queue:-0} waits for an allocator; $(grep -o '[0-9]* runs began no frame' "$data/palette.log" | tail -n 1)"
[ -n "$frames" ] && [ $((${queue:-0} * 10)) -le "$frames" ] || { echo "FAIL: the device waited for the queue"; exit 1; }
echo "All Direct3D 12 checks passed."
