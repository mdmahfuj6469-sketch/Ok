#!/system/bin/sh
# stealth_check.sh - verify that paradise is really invisible on the device.
#
#   ./stealth_check.sh [module_name] [device_node]
#
# Run as root on the phone, after the loader printed its banner.
# Exit code 0 = all checks passed, 1 = at least one check failed.

MODNAME="${1:-paradise}"
NODE="${2:-}"
FAIL=0

ok()   { echo "[PASS] $*"; }
bad()  { echo "[FAIL] $*"; FAIL=$((FAIL + 1)); }
info() { echo "[INFO] $*"; }

echo "=== paradise stealth check (module: $MODNAME) ==="

# ------------------------------------------------------------------ #
# 1. module lists
# ------------------------------------------------------------------ #
if grep -qw "$MODNAME" /proc/modules 2>/dev/null; then
	bad "/proc/modules still lists $MODNAME"
else
	ok "/proc/modules clean"
fi

if command -v lsmod >/dev/null 2>&1; then
	if lsmod 2>/dev/null | grep -qw "$MODNAME"; then
		bad "lsmod still lists $MODNAME"
	else
		ok "lsmod clean"
	fi
fi

# ------------------------------------------------------------------ #
# 2. /sys/module
# ------------------------------------------------------------------ #
if [ -d "/sys/module/$MODNAME" ]; then
	bad "/sys/module/$MODNAME exists"
else
	ok "/sys/module/$MODNAME absent"
fi

# ------------------------------------------------------------------ #
# 3. /proc/kallsyms
# ------------------------------------------------------------------ #
if grep -qw "$MODNAME" /proc/kallsyms 2>/dev/null; then
	bad "/proc/kallsyms still exposes $MODNAME symbols"
else
	ok "/proc/kallsyms clean"
fi

# ------------------------------------------------------------------ #
# 4. dmesg / kernel log (the module prints nothing at all)
# ------------------------------------------------------------------ #
if command -v dmesg >/dev/null 2>&1; then
	HITS="$(dmesg 2>/dev/null | grep -i -e "$MODNAME" -e "Loaded successfully" | tail -n 5)"
	if [ -n "$HITS" ]; then
		bad "kernel log mentions the driver:"
		echo "$HITS"
	else
		ok "dmesg clean"
	fi
else
	info "dmesg not available, skipped"
fi

# ------------------------------------------------------------------ #
# 5. device node: random 6 chars, char device, 0600, root:root
# ------------------------------------------------------------------ #
if [ -z "$NODE" ]; then
	NODE="$(ls -ln /dev 2>/dev/null \
		| awk '$1 ~ /^crw-------/ && length($NF) == 6 && $NF ~ /^[a-z0-9]+$/ { print $NF; exit }')"
	[ -n "$NODE" ] && NODE="/dev/$NODE"
fi

if [ -n "$NODE" ] && [ -c "$NODE" ]; then
	PERM="$(ls -ln "$NODE" 2>/dev/null)"
	case "$PERM" in
	crw-------*) ok "node $NODE exists, mode 0600 ($PERM)" ;;
	*)           bad "node $NODE has unexpected permissions ($PERM)" ;;
	esac
else
	bad "no 6 character [a-z0-9] char device found in /dev"
fi

# ------------------------------------------------------------------ #
# 6. no stock name in use
# ------------------------------------------------------------------ #
if ls /dev/samlog >/dev/null 2>&1; then
	bad "/dev/samlog exists (stock node name must not be used)"
else
	ok "no stock device name"
fi

# ------------------------------------------------------------------ #
# 7. leftovers on disk
# ------------------------------------------------------------------ #
LEFT=""
for d in /data/local/tmp /data /dev; do
	HIT="$(ls -a "$d" 2>/dev/null | grep -E '^\.k[0-9]+\.ko$' | head -n 1)"
	[ -n "$HIT" ] && LEFT="$LEFT $d/$HIT"
done
if [ -n "$LEFT" ]; then
	bad "leftover module file(s):$LEFT"
else
	ok "no leftover .ko in /data/local/tmp, /data, /dev"
fi

# ------------------------------------------------------------------ #
# 8. informational: what a crude scanner may still notice
# ------------------------------------------------------------------ #
info "chardev names in /proc/devices:"
awk 'NR > 2 && NF >= 2 { print "         " $0 }' /proc/devices 2>/dev/null | tail -n 20
info "classes in /sys/class (a random 6 character entry is the devtmpfs class):"
ls /sys/class 2>/dev/null | awk 'length($0) == 6 && $0 ~ /^[a-z0-9]+$/ { print "         " $0 }'

echo "=== result: $FAIL failure(s) ==="
[ $FAIL -eq 0 ] || exit 1
exit 0
