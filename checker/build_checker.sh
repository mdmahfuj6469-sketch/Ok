#!/usr/bin/env bash
# build_checker.sh - cross build paradise_check for Android arm64 with the NDK
#
#   ANDROID_NDK=/path/to/ndk ./build_checker.sh [output]
#
# Produces a static aarch64-linux-android binary that runs from
# /data/local/tmp on any arm64 phone.
set -euo pipefail

NDK="${ANDROID_NDK:-${ANDROID_NDK_ROOT:-}}"
OUT="${1:-paradise_check}"
API="${API:-24}"

if [ -z "$NDK" ] || [ ! -d "$NDK" ]; then
	echo "error: set ANDROID_NDK to an installed NDK" >&2
	exit 1
fi

HOST_TAG="linux-x86_64"
case "$(uname -s)" in
Darwin) HOST_TAG="darwin-x86_64" ;;
esac

CC="$NDK/toolchains/llvm/prebuilt/$HOST_TAG/bin/aarch64-linux-android${API}-clang"
[ -x "$CC" ] || { echo "error: no compiler at $CC" >&2; exit 1; }

"$CC" -O2 -Wall -Wextra -std=c11 -static \
	-I"$(dirname "$0")/../driver" \
	-o "$OUT" "$(dirname "$0")/paradise_check.c"

file "$OUT" 2>/dev/null || true
echo "wrote $OUT"
