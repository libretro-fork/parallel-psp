#!/bin/sh
# Builds Tools/d3d12/d3d12host.c with MinGW and runs the core's Direct3D 12
# backend with it under wine, on vkd3d-proton over whatever Vulkan driver is
# there (lavapipe works). The frames the core hands over are written to outdir
# as PPM; the host exits 1 on a breach of the libretro Direct3D 12 interface.
#   sh Tools/d3d12/d3d12host.sh core.dll content frames outdir
#   D3D12HOST_VARS="ppsspp_software_rendering=enabled" for core options,
#   D3D12HOST_DUMP_EVERY=N, D3D12HOST_VERSION=1 for the version 1 hand-over,
#   D3D12HOST_RESET_AT=N for a context destroy and reset before frame N,
#   D3D12HOST_SYSTEM_DIR / D3D12HOST_SAVE_DIR (Windows paths) for the core's
#   directories, D3D12HOST_UPSCALER="rw,rh[,...]" for a frontend temporal
#   upscaler asking for frames of that size (D3D12HOST_UPSCALER_AT to change
#   it at a frame, D3D12HOST_UPSCALER_LOG=<file> for a line per frame),
#   VKD3D_DEBUG=warn for vkd3d-proton's reasons.
# Needs x86_64-w64-mingw32-gcc, wine (64-bit), xvfb-run, curl, tar, zstd and a
# Vulkan driver. D3D12_TEST_CACHE=<dir> keeps the download and the prefix.
set -e
CORE="$(realpath "$1")"
CONTENT="$(realpath "$2")"
FRAMES="$3"
mkdir -p "$4"
OUT="$(realpath "$4")"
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
cat > "$CACHE/hostwine.sh" <<WEOF
#!/bin/sh
exec env -i HOME="$HOME" PATH=/usr/bin:/bin DISPLAY="\$DISPLAY" \\
   XAUTHORITY="\$XAUTHORITY" WINEPREFIX="$CACHE/prefix" WINEDEBUG=-all \\
   WINEDLLOVERRIDES="d3d12,d3d12core=n;mscoree,mshtml=" \\
   \${VK_ICD_FILENAMES:+VK_ICD_FILENAMES="\$VK_ICD_FILENAMES"} \\
   \${D3D12HOST_VARS:+D3D12HOST_VARS="\$D3D12HOST_VARS"} \\
   \${D3D12HOST_DUMP_EVERY:+D3D12HOST_DUMP_EVERY="\$D3D12HOST_DUMP_EVERY"} \\
   \${D3D12HOST_VERSION:+D3D12HOST_VERSION="\$D3D12HOST_VERSION"} \\
   \${D3D12HOST_RESET_AT:+D3D12HOST_RESET_AT="\$D3D12HOST_RESET_AT"} \\
   \${D3D12HOST_SYSTEM_DIR:+D3D12HOST_SYSTEM_DIR="\$D3D12HOST_SYSTEM_DIR"} \\
   \${D3D12HOST_SAVE_DIR:+D3D12HOST_SAVE_DIR="\$D3D12HOST_SAVE_DIR"} \\
   \${D3D12HOST_UPSCALER:+D3D12HOST_UPSCALER="\$D3D12HOST_UPSCALER"} \\
   \${D3D12HOST_UPSCALER_AT:+D3D12HOST_UPSCALER_AT="\$D3D12HOST_UPSCALER_AT"} \\
   \${D3D12HOST_UPSCALER_LOG:+D3D12HOST_UPSCALER_LOG="\$D3D12HOST_UPSCALER_LOG"} \\
   \${VKD3D_DEBUG:+VKD3D_DEBUG="\$VKD3D_DEBUG"} \\
   "$WINE" "\$@"
WEOF
chmod +x "$CACHE/hostwine.sh"
if [ ! -d "$CACHE/prefix/drive_c/windows/system32" ]; then
   xvfb-run -a "$CACHE/hostwine.sh" wineboot -i >/dev/null 2>&1 || true
fi
cp "$CACHE/vkd3d-proton-$VKD3D/x64/d3d12.dll" "$CACHE/vkd3d-proton-$VKD3D/x64/d3d12core.dll" \
   "$CACHE/prefix/drive_c/windows/system32/"
x86_64-w64-mingw32-gcc -std=c89 -pedantic -Wall -Wno-long-long -O2 -Ilibretro/libretro-common/include \
   Tools/d3d12/d3d12host.c -o "$CACHE/d3d12host.exe" -ld3d12 -ldxguid
# (the core's runtime libraries, for a core that was not linked statically)
for lib in libwinpthread-1.dll libstdc++-6.dll libgcc_s_seh-1.dll; do
   found="$(x86_64-w64-mingw32-g++-posix -print-file-name=$lib 2>/dev/null || true)"
   if [ -f "$found" ]; then cp "$found" "$CACHE/"; fi
done
cd "$CACHE"
xvfb-run -a "$CACHE/hostwine.sh" ./d3d12host.exe "Z:$CORE" "Z:$CONTENT" "$FRAMES" "Z:$OUT"
