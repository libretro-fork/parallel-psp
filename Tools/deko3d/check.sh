#!/bin/sh
# The deko3d renderer's checks (docs/deko3d.md), on Linux and with no console:
# the shader banks against Vulkan's, then the core under a deko3d frontend whose
# library (dk_mock.h) draws with the shaders' own machine code.
#   make -C libretro HAVE_DEKO3D=1 DEKO3D_INCLUDE="$PWD/Tools/deko3d/include"
#   sh Tools/deko3d/check.sh [core.so]
# Needs unzip, git, python3 and zstd.
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
sh "$root/libretro/test/fetch.sh"
core=${1:-$root/libretro/parallel_psp_libretro.so}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/dir"

(cd "$root" && python3 Tools/BuildDeko3DShaderBank.py --check)

cd "$here"
flags="-std=gnu99 -O2 -Wall -Wextra -Wno-unused-function -isystem include -I$root/libretro/libretro-common/include"
${CC:-cc} $flags -rdynamic -o "$work/host" dk_host.c dk_mock_api.c dk_mock_draw.c gm20b.c -ldl -lm
${CC:-cc} $flags -DDKH_NO_LIBRARY -o "$work/none" dk_host.c -ldl

# run <name> <content> <frames> [variables and options]
run() {
   name=$1 content=$2 frames=$3
   shift 3
   vars= opts=
   for i in "$@"; do
      case $i in DKH_*) vars="$vars $i";; *) opts="$opts $i";; esac
   done
   if ! env DKH_DIR="$work/dir" DKH_OUT="$work/$name.ppm" DKH_PIXELS="$pixels" $vars "$work/host" "$core" "$content" "$frames" \
         ppsspp_backend=deko3d $opts > "$work/log" 2>&1; then
      tail -n 20 "$work/log"
      echo "FAIL: $name"
      exit 1
   fi
   echo "$name: $(tail -n 1 "$work/log")"
}
same() {
   cmp -s "$work/$1.ppm" "$work/$2.ppm" || { echo "FAIL: $1 and $2 are not the same picture"; exit 1; }
}

# Pictures whose pixels are known (Tools/MakeTestDumps.py).
whole=ppsspp_cropto16x9=disabled
for scene in flatshade renderstate shading; do
   pixels=$(cat "$root/libretro/test/data/$scene.pixels")
   run $scene "$root/libretro/test/data/$scene.ppdmp" 6 $whole
done
pixels=
unzip -o -q "$root/frametests/dumps/Depth/11216 Pursuit Force UCUS98703.ppdmp.zip" -d "$work"
dump=$work/game.ppdmp
mv "$(ls "$work"/*.ppdmp | head -n 1)" "$dump"
run plain "$dump" 8 $whole
# The context lost, every other picture not shown, one sync index and two: the same picture.
run reset "$dump" 8 $whole DKH_RESET_AT=4
run skip "$dump" 8 $whole DKH_SKIP=2
run index1 "$dump" 8 $whole DKH_INDEXES=1
run index2 "$dump" 8 $whole DKH_INDEXES=2
for i in reset skip index1 index2; do same $i plain; done
# A change of size while it plays ends in the picture of a start at that size.
run crop "$dump" 8 DKH_OPTS_AT=4:$whole
same crop plain
double=ppsspp_internal_resolution=960x544
run size "$dump" 8 $whole DKH_OPTS_AT=4:$double
run size-start "$dump" 8 $whole $double
same size size-start
run software "$dump" 8 $whole ppsspp_software_rendering=enabled
# A new texture every frame: nothing is allocated for it.
run palette "$root/pspautotests/demos/clut.pbp" 900 DKH_DRAW_FROM=898 DKH_ALLOCS=600
# A frontend built without the library is not asked for deko3d.
DKH_DIR="$work/dir" "$work/none" --none "$core" "$dump" 2> /dev/null || { echo "FAIL: no library"; exit 1; }
echo "All deko3d checks passed."
