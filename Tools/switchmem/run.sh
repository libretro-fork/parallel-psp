#!/bin/sh
# Common/SwitchMemory.c, the consoles' memory for code and for the guest, on
# Linux with a system of its own (system.c). Then, if there is a core for 64-bit
# ARM built with it, what its recompiler does:
#
#    make -C libretro clean
#    make -C libretro TARGET_ARCH=arm64 CC=aarch64-linux-gnu-gcc CXX=aarch64-linux-gnu-g++ \
#       GL_LIB=-Wl,--unresolved-symbols=ignore-all SWITCH_MEMORY_TEST=1
#    sh Tools/switchmem/run.sh [part of the names of the pspautotests programs]
#
# On another machine that takes qemu-aarch64-static.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
${HOSTCC:-cc} -std=c89 -pedantic -Wall -Wextra -Werror -O1 -g -DSWITCH_MEMORY_TEST -isystem "$here/sdk" \
   -I"$root" -c -o "$work/memory.o" "$root/Common/SwitchMemory.c"
${HOSTCC:-cc} -Wall -Wextra -O1 -g -DSWITCH_MEMORY_TEST -I"$here/sdk" -I"$root" -o "$work/test" \
   "$work/memory.o" "$here/system.c" "$here/switchmem_test.c"
for way in object loader one nocode none; do
   SWITCHMEM_WAY=$way "$work/test" $way
done

core="$root/libretro/parallel_psp_libretro.so"
if ! [ -f "$core" ] || ! file "$core" | grep -q aarch64 || ! grep -q SWITCHMEM_WAY "$core"; then
   echo "no core for 64-bit ARM with SWITCH_MEMORY_TEST=1: its recompiler was not run"
   exit 0
fi
sh "$root/libretro/test/fetch.sh"
# OpenGL is not there to be linked with, nor used: the software renderer draws
aarch64-linux-gnu-nm -D --undefined-only "$core" \
   | sed -n 's/.* U \(gl[A-Z][A-Za-z0-9]*\)$/void \1(void) { }/p' > "$work/gl.c"
aarch64-linux-gnu-gcc -O2 -w -I"$root/libretro/libretro-common/include" -rdynamic \
   -o "$work/lrtest" "$root/libretro/test/lrtest.c" "$work/gl.c" -ldl
run=
[ "$(uname -m)" = aarch64 ] || run="qemu-aarch64-static -L /usr/aarch64-linux-gnu"
export here root work run
cat > "$work/one" <<'EOF'
test="$root/pspautotests/tests/$1"
[ -f "$test.prx" ] || exit 0
dir=$(mktemp -d -p "$work")
mkdir "$dir/system"
cd "$(dirname "$test")"
LRTEST_OPT="ppsspp_cpu_core=JIT;ppsspp_fast_memory=enabled" LRTEST_LOG=$dir/log \
   LRTEST_SYSTEM=$dir/system LRTEST_SAVE=$dir timeout -k 5 300 \
   $run "$work/lrtest" "$root/libretro/parallel_psp_libretro.so" "$test.prx" 1200 > "$dir/out" 2>&1 || true
awk '/^\[Printf\] test: / { on = 1; print substr($0, 16); next } /^\[[A-Za-z0-9]+\] / { on = 0 } on' \
   "$dir/log" | tr -d '[:space:]' > "$dir/got"
tr -d '[:space:]' < "$test.expected" > "$dir/want"
if grep -q '^switchmem:' "$dir/out" || ! cmp -s "$dir/got" "$dir/want"; then echo "FAIL $1"; else echo "right $1"; fi
rm -rf "$dir"
EOF
for way in ${WAYS:-object loader one nocode}; do
   grep -- "${1:-^cpu/}" "$root/libretro/test/expected.txt" \
      | SWITCHMEM_WAY=$way xargs -P"$(nproc)" -I{} sh "$work/one" {} > "$work/results"
   grep FAIL "$work/results" | sed "s/^/$way: /" || true
   echo "$way: $(grep -c right "$work/results" || true) of $(wc -l < "$work/results") programs print what a PSP prints"
done
