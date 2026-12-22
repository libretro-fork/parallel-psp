#!/bin/sh
# Builds Tools/d3d12/bank_test.c and runs it: every container of the Direct3D
# 12 shader bank must become a pipeline state. Tools/d3d12/env.sh says where
# it runs and what that needs.
#   sh Tools/d3d12/bank_test.sh
set -e
cd "$(dirname "$0")/../.."
. Tools/d3d12/env.sh
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
LC=libretro/libretro-common
$D3D12_CC -std=c89 -pedantic -Wall -Wno-long-long -O2 -I. -I$LC/include \
   Tools/d3d12/bank_test.c Common/GPU/D3D12/D3D12ShaderBank.c \
   $LC/encodings/encoding_rzstd.c $LC/encodings/encoding_xxh64.c \
   -o "$T/bank_test.exe" -ld3d12 -ldxguid
(cd "$T" && d3d12_run ./bank_test.exe)
