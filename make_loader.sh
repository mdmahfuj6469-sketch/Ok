#!/usr/bin/env bash
# make_loader.sh - wrap paradise.ko into a single self-extracting .sh loader
#
#   ./make_loader.sh driver/paradise.ko [output.sh] [banner]
#
# The generated script is POSIX sh (mksh on Android). It:
#   1. refuses to run without root,
#   2. decodes the module to a hidden temp file, loads it, deletes the file,
#   3. prints the configured banner and the random 6 character /dev node.
#
set -euo pipefail

KO="${1:-}"
OUT="${2:-paradise_loader.sh}"
BANNER="${3:-Loaded successfully}"

if [ -z "$KO" ] || [ ! -f "$KO" ]; then
	echo "usage: $0 <module.ko> [output.sh] [banner]" >&2
	exit 1
fi

if [ ! -s "$KO" ]; then
	echo "error: $KO is empty" >&2
	exit 1
fi

if [ "$(head -c 4 "$KO" | od -An -tx1 | tr -d ' \n')" != "7f454c46" ]; then
	echo "error: $KO does not look like an ELF object" >&2
	exit 1
fi

MODNAME="$(basename "$KO" .ko)"
SIZE="$(wc -c < "$KO" | tr -d ' ')"
SHA="$(sha256sum "$KO" | cut -d' ' -f1)"

{
	printf '%s\n' '#!/system/bin/sh'
	printf '%s\n' "# self-extracting loader (payload: ${MODNAME}.ko, ${SIZE} bytes)"
	printf '%s\n' "# sha256: ${SHA}"
	printf '%s\n' ''
	printf 'BANNER=%s\n' "'${BANNER}'"
	printf '%s\n' ''
	printf '%s\n' '[ "$(id -u)" = "0" ] || { echo "error: run this as root" >&2; exit 1; }'
	printf '%s\n' ''
	printf '%s\n' 'MODULE_BASE64="'
	base64 -w 76 "$KO"
	printf '%s\n' '"'
	cat <<'EOS'

TMPDIR=/data/local/tmp
[ -d "$TMPDIR" ] || TMPDIR=/dev

TMP="$TMPDIR/.k$RANDOM$RANDOM.ko"
LIST_B="$TMPDIR/.lb$RANDOM"
LIST_A="$TMPDIR/.la$RANDOM"

rm -f "$TMP"
ls /dev > "$LIST_B" 2>/dev/null

if ! echo "$MODULE_BASE64" | base64 -d > "$TMP" 2>/dev/null; then
	echo "error: could not decode the module payload" >&2
	rm -f "$TMP" "$LIST_B"
	exit 1
fi

if [ ! -s "$TMP" ]; then
	echo "error: decoded module is empty" >&2
	rm -f "$TMP" "$LIST_B"
	exit 1
fi

chmod 600 "$TMP"

ERR="$(insmod "$TMP" 2>&1)"
RC=$?
rm -f "$TMP"

if [ $RC -ne 0 ]; then
	[ -n "$ERR" ] && echo "$ERR" >&2
	echo "error: insmod failed (exit $RC)" >&2
	rm -f "$LIST_B"
	exit 1
fi

# the module hides itself ~300 ms after init, give the node time to appear
sleep 1
ls /dev > "$LIST_A" 2>/dev/null

NODE="$(grep -Fxv -f "$LIST_B" "$LIST_A" 2>/dev/null \
	| awk 'length($0) == 6 && $0 ~ /^[a-z0-9]+$/ { print; exit }')"

rm -f "$LIST_B" "$LIST_A"

echo "$BANNER"
if [ -n "$NODE" ]; then
	NODE_PATH="/dev/$NODE"
	echo "node: $NODE_PATH"
fi

exit 0
EOS
} > "$OUT"

chmod 0755 "$OUT"
echo "wrote $OUT (payload $MODNAME.ko, $SIZE bytes)"
