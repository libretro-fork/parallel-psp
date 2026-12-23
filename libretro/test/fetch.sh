#!/bin/sh
# The checks' test programs and frame dumps: pspautotests and frametests, at the commits the
# checks were recorded against, fetched beside the sources on first use. Building the core
# needs neither.
set -e
root=$(cd "$(dirname "$0")/../.." && pwd)

get() {
	dir=$root/$1
	if [ "$(git -C "$dir" rev-parse HEAD 2>/dev/null)" = "$3" ] && [ "$(git -C "$dir" rev-parse --show-toplevel 2>/dev/null)" = "$dir" ]; then
		return 0
	fi
	echo "fetching $1 ($3)" >&2
	mkdir -p "$dir"
	[ -e "$dir/.git" ] || git -C "$dir" init -q
	git -C "$dir" fetch -q --depth 1 "$2" "$3"
	git -C "$dir" -c advice.detachedHead=false checkout -q -f FETCH_HEAD
}

get pspautotests https://github.com/hrydgard/pspautotests.git 587d52f2f8afc2d66a427723a3f36c189f6e14bc
get frametests https://github.com/hrydgard/ppsspp-frametest-ci.git a21764de0cce505241fb1f2a2277b844e4829115
