#!/bin/sh
# Builds Tools/d3d12/d3d12host.c and runs the core's Direct3D 12 backend with
# it. The frames the core hands over are written to outdir as PPM; the host
# exits 1 on a breach of the libretro Direct3D 12 interface. Tools/d3d12/env.sh
# says where it runs and what that needs.
#   sh Tools/d3d12/d3d12host.sh core.dll content frames outdir
#   D3D12HOST_VARS="ppsspp_software_rendering=enabled" for core options,
#   D3D12HOST_DUMP_EVERY=N, D3D12HOST_VERSION=1 for the version 1 hand-over,
#   D3D12HOST_RESET_AT=N for a context destroy and reset before frame N,
#   D3D12HOST_SYSTEM_DIR / D3D12HOST_SAVE_DIR (Windows paths) for the core's
#   directories, D3D12HOST_UPSCALER="rw,rh[,...]" for a frontend temporal
#   upscaler asking for frames of that size (D3D12HOST_UPSCALER_AT to change
#   it at a frame, D3D12HOST_UPSCALER_LOG=<file> for a line per frame),
#   D3D12HOST_MIN_LIT=<percent> to fail on a frame dumped last that shows less,
#   VKD3D_DEBUG=warn for vkd3d-proton's reasons.
set -e
CORE="$(realpath "$1")"
CONTENT="$(realpath "$2")"
FRAMES="$3"
mkdir -p "$4"
OUT="$(realpath "$4")"
cd "$(dirname "$0")/../.."
. Tools/d3d12/env.sh
$D3D12_CC -std=c89 -pedantic -Wall -Wno-long-long -O2 -Ilibretro/libretro-common/include \
   Tools/d3d12/d3d12host.c -o "$CACHE/d3d12host.exe" -ld3d12 -ldxguid
cd "$CACHE"
d3d12_run ./d3d12host.exe "$(d3d12_path "$CORE")" "$(d3d12_path "$CONTENT")" "$FRAMES" "$(d3d12_path "$OUT")"
