#!/bin/sh
# The core's Direct3D 9 backend through lrd3d9test, on a device of shader model 3 and on one made out
# to be of model 2 (d3d9sm2.c, which counts what such a device has not): pictures whose pixels are
# known (Tools/MakeTestDumps.py), a game's frame that needs its depth rounded for every pixel, a saved
# state, a change of size and a device reset. The frontend has no shader compiler to offer. A device
# below model 2 is to be refused. Run from the repo root after building parallel_psp_libretro.dll:
# natively in MSYS2, elsewhere built with mingw-w64 and run under Wine (wined3d: no GPU is needed).
#   sh libretro/test/lrd3d9test.sh [core.dll]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
sh "$here/fetch.sh"
core=${1:-$root/libretro/parallel_psp_libretro.dll}
native=
case "$(uname -s)" in MINGW*|MSYS*) native=1 ;; esac
CC=${CC:-$([ -n "$native" ] && echo gcc || echo x86_64-w64-mingw32-gcc)}
CXX=${CXX:-$([ -n "$native" ] && echo g++ || echo x86_64-w64-mingw32-g++)}

work=$(mktemp -d)
xpid=
trap '[ -z "$xpid" ] || kill $xpid 2>/dev/null || true; rm -rf "$work"' EXIT
"$CC" -std=c89 -pedantic -O1 -Wall -Wno-long-long -c "$here/d3d9sm2.c" -o "$work/d3d9sm2.o"
"$CXX" -std=c++17 -O1 -Wall -I "$root/libretro/libretro-common/include" \
	-o "$work/lrd3d9test.exe" "$here/lrd3d9test.cpp" "$work/d3d9sm2.o" -static -ld3d9

mkdir -p "$work/sys/PPSSPP"
cp -r "$root/assets/." "$work/sys/PPSSPP/"
unzip -o -q "$root/frametests/dumps/Depth/15826 hot pixel ULUS10298.zip" -d "$work"
cp "$here"/data/*.ppdmp "$work/"
mv "$work"/15826*.ppdmp "$work/depth.ppdmp"

if [ -n "$native" ]; then
	run() { "$work/lrd3d9test.exe" "$@"; }
	native_path() { cygpath -w "$1"; }
else
	WINE=${WINE:-$(command -v wine64 || command -v wine)}
	if [ -z "${DISPLAY:-}" ]; then
		Xvfb :82 -screen 0 1024x768x24 >/dev/null 2>&1 &
		xpid=$!
		DISPLAY=:82
		export DISPLAY
		sleep 2
	fi
	export WINEDEBUG=${WINEDEBUG:--all}
	# The mingw runtime the core may link against.
	WINEPATH=$(dirname "$("$CC" -print-file-name=libwinpthread-1.dll)")
	export WINEPATH
	run() { timeout -k 5 300 "$WINE" "$work/lrd3d9test.exe" "$@"; }
	native_path() { echo "Z:$1"; }
fi

# check <name> <dump> <frames> <variables>
check() {
	name=$1 dump=$2 frames=$3
	shift 3
	rm -rf "$work/save"
	mkdir "$work/save"
	code=0
	(
		for v in "$@"; do export "$v"; done
		LRTEST_SYSTEM=$(native_path "$work/sys")
		LRTEST_SAVE=$(native_path "$work/save")
		export LRTEST_SYSTEM LRTEST_SAVE
		run "$(native_path "$core")" "$(native_path "$work/$dump.ppdmp")" "$frames"
	) > "$work/log" 2>&1 || code=$?
	tr -d '\r' < "$work/log" > "$work/lines"
	if [ $code = 77 ]; then
		cat "$work/lines"
		exit 0
	fi
	echo "$name: $(grep '^@@' "$work/lines" || true)"
	if [ $code != 0 ]; then
		grep -v 'mac address' "$work/lines" | tail -n 40
		echo "FAIL: $name"
		exit 1
	fi
}

# (what the Direct3D 9 renderer has no way to do: a logic operation on the target's bits, and a mask
# that lets some bits of a channel through)
pixels() { sed 's/197,216,[0-9a-f]*;\{0,1\}//; s/274,216,[0-9a-f]*;\{0,1\}//' "$here/data/$1.pixels"; }

for model in 3 2; do
	device=LRTEST_MODEL=3
	[ $model = 3 ] || device=LRTEST_SM2=1
	for scene in flatshade renderstate shading stencilload; do
		# (wined3d shades a ps_3_0's colors smooth whatever the state)
		[ "$scene$model$native" != flatshade3 ] || continue
		check "$scene, model $model" $scene 12 $device LRTEST_PLAIN=1 LRTEST_OPTIONS=ppsspp_cropto16x9=disabled LRTEST_PIXELS="$(pixels $scene)"
	done
	check "shading without buffer effects, model $model" shading 12 $device LRTEST_PLAIN=1 \
		LRTEST_OPTIONS="ppsspp_cropto16x9=disabled;ppsspp_skip_buffer_effects=enabled" LRTEST_PIXELS="$(pixels shading)"
	check "depth for every pixel, model $model" depth 12 $device LRTEST_PLAIN=1 LRTEST_PIXELS="240,80,c50505;236,130,ff0505;200,50,bce5f9"
	check "state, size and reset, model $model" shading 36 $device
done
# (a device whose textures end at 2048: the picture asked for is 2400 wide, and it gets the 1920 of 4x)
for scene in renderstate stencilload widestate; do
	check "$scene, too large for the device" $scene 12 LRTEST_SM2=1 LRTEST_PLAIN=1 \
		LRTEST_OPTIONS="ppsspp_cropto16x9=disabled;ppsspp_internal_resolution=2400x1360" \
		LRTEST_PIXELS="$(pixels $scene | tr ';' '\n' | awk -F, 'NF == 3 { printf "%d,%d,%s;", $1 * 4 + 1, $2 * 4 + 1, $3 }')"
done
check "a device below model 2" shading 12 LRTEST_SM1=1
echo "Direct3D 9: shader models 3 and 2 agree with what is known."
