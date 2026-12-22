#!/bin/sh
# Builds Tools/d3d12/core_test.c with MinGW and runs it under wine on
# vkd3d-proton over whatever Vulkan driver is there (lavapipe works): the
# Direct3D 12 device core (Common/GPU/D3D12/psp_d3d12.c) by itself.
#   sh Tools/d3d12/core_test.sh
# Needs x86_64-w64-mingw32-gcc, wine (64-bit), xvfb-run, curl, tar, zstd and a
# Vulkan driver. D3D12_TEST_CACHE=<dir> keeps the download and the prefix.
set -e
cd "$(dirname "$0")/../.."
CACHE="${D3D12_TEST_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/parallel-psp-d3d12}"
VKD3D=2.14.1
mkdir -p "$CACHE"
if [ ! -f "$CACHE/vkd3d-proton-$VKD3D/x64/d3d12.dll" ]; then
   curl -sSLf "https://github.com/HansKristian-Work/vkd3d-proton/releases/download/v$VKD3D/vkd3d-proton-$VKD3D.tar.zst" |
      tar --zstd -x -C "$CACHE"
fi
WINE="$(command -v wine64 || command -v wine)"
# A clean environment: wine 9.0 aborts on some inherited variables.
cat > "$CACHE/wine.sh" <<WEOF
#!/bin/sh
exec env -i HOME="$HOME" PATH=/usr/bin:/bin DISPLAY="\$DISPLAY" \\
   XAUTHORITY="\$XAUTHORITY" WINEPREFIX="$CACHE/prefix" WINEDEBUG=-all \\
   WINEDLLOVERRIDES="d3d12,d3d12core=n;mscoree,mshtml=" \\
   \${VK_ICD_FILENAMES:+VK_ICD_FILENAMES="\$VK_ICD_FILENAMES"} \\
   "$WINE" "\$@"
WEOF
chmod +x "$CACHE/wine.sh"
if [ ! -d "$CACHE/prefix/drive_c/windows/system32" ]; then
   xvfb-run -a "$CACHE/wine.sh" wineboot -i >/dev/null 2>&1 || true
fi
cp "$CACHE/vkd3d-proton-$VKD3D/x64/d3d12.dll" "$CACHE/vkd3d-proton-$VKD3D/x64/d3d12core.dll" \
   "$CACHE/prefix/drive_c/windows/system32/"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
x86_64-w64-mingw32-gcc -std=c89 -pedantic -Wall -Werror=declaration-after-statement -Wno-long-long -O2 \
   -I. -Ilibretro/libretro-common/include Tools/d3d12/core_test.c Common/GPU/D3D12/psp_d3d12.c \
   -o "$T/core_test.exe" -ld3d12 -ldxguid
(cd "$T" && xvfb-run -a "$CACHE/wine.sh" ./core_test.exe)
