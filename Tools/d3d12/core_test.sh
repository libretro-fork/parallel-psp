#!/bin/sh
# Builds Tools/d3d12/core_test.c and runs it: the Direct3D 12 device core
# (Common/GPU/D3D12/psp_d3d12.c) by itself. Tools/d3d12/env.sh says where it
# runs and what that needs.
#   sh Tools/d3d12/core_test.sh
set -e
cd "$(dirname "$0")/../.."
. Tools/d3d12/env.sh
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
$D3D12_CC -std=c89 -pedantic -Wall -Werror=declaration-after-statement -Wno-long-long -O2 \
   -I. -Ilibretro/libretro-common/include Tools/d3d12/core_test.c Common/GPU/D3D12/psp_d3d12.c \
   -o "$T/core_test.exe" -ld3d12 -ldxguid
(cd "$T" && d3d12_run ./core_test.exe)
