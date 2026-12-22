# Sourced by the Direct3D 12 checks: where their Windows programs are built
# and run. In MSYS2 they run as they are, on the machine's own Direct3D 12
# (WARP where there is no GPU). Elsewhere they are built with MinGW and run
# under wine on vkd3d-proton over whatever Vulkan driver is there (lavapipe
# works); that needs x86_64-w64-mingw32-gcc, wine (64-bit), xvfb-run, curl,
# tar, zstd and a Vulkan driver.
#   $D3D12_CC            the compiler
#   d3d12_run exe args   runs a program, from the directory it is in
#   d3d12_path path      the path as a Windows program takes it
#   $CACHE               kept between runs (D3D12_TEST_CACHE=<dir> names it)
# Variables named D3D12HOST_*, VK_ICD_FILENAMES and VKD3D_DEBUG reach the
# program.
CACHE="${D3D12_TEST_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/parallel-psp-d3d12}"
mkdir -p "$CACHE"
case "$(uname -s)" in
MINGW*|MSYS*)
   D3D12_CC="${D3D12_CC:-gcc}"
   d3d12_run() { "$@"; }
   d3d12_path() { cygpath -w "$1"; }
   ;;
*)
   D3D12_CC="${D3D12_CC:-x86_64-w64-mingw32-gcc}"
   VKD3D=2.14.1
   if [ ! -f "$CACHE/vkd3d-proton-$VKD3D/x64/d3d12.dll" ]; then
      curl -sSLf "https://github.com/HansKristian-Work/vkd3d-proton/releases/download/v$VKD3D/vkd3d-proton-$VKD3D.tar.zst" |
         tar --zstd -x -C "$CACHE"
   fi
   D3D12_WINE="$(command -v wine64 || command -v wine)"
   # A clean environment: wine 9.0 aborts on some inherited variables.
   cat > "$CACHE/wine.sh" <<WEOF
#!/bin/sh
set -- "$D3D12_WINE" "\$@"
for v in \$(env | sed -n 's/^\\(D3D12HOST_[A-Z0-9_]*\\)=.*/\\1/p') VK_ICD_FILENAMES VKD3D_DEBUG; do
   eval "val=\\\${\$v-}"
   if [ -n "\$val" ]; then set -- "\$v=\$val" "\$@"; fi
done
exec env -i HOME="$HOME" PATH=/usr/bin:/bin DISPLAY="\$DISPLAY" \\
   XAUTHORITY="\$XAUTHORITY" WINEPREFIX="$CACHE/prefix" WINEDEBUG=-all \\
   WINEDLLOVERRIDES="d3d12,d3d12core=n;mscoree,mshtml=" "\$@"
WEOF
   chmod +x "$CACHE/wine.sh"
   if [ ! -d "$CACHE/prefix/drive_c/windows/system32" ]; then
      xvfb-run -a "$CACHE/wine.sh" wineboot -i >/dev/null 2>&1 || true
   fi
   cp "$CACHE/vkd3d-proton-$VKD3D/x64/d3d12.dll" "$CACHE/vkd3d-proton-$VKD3D/x64/d3d12core.dll" \
      "$CACHE/prefix/drive_c/windows/system32/"
   # (the runtime libraries of a core that was not linked statically)
   for lib in libwinpthread-1.dll libstdc++-6.dll libgcc_s_seh-1.dll; do
      found="$(x86_64-w64-mingw32-g++-posix -print-file-name=$lib 2>/dev/null || true)"
      if [ -f "$found" ]; then cp "$found" "$CACHE/"; fi
   done
   d3d12_run() { xvfb-run -a "$CACHE/wine.sh" "$@"; }
   d3d12_path() { echo "Z:$1"; }
   ;;
esac
