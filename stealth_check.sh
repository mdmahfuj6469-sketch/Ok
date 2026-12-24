#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0
#
# stealth_check.sh - verify the TwT module is hidden and its node is clean.
#
# Usage (on the phone, as root):
#   sh stealth_check.sh [dev_node_name]
#   adb push stealth_check.sh /data/local/tmp/ && adb shell su -c 'sh /data/local/tmp/stealth_check.sh'
#
# If the node name is omitted, the script auto-detects a 6-char [a-z0-9]
# character device owned by root:root with mode 0600.
#
PASS=0
FAIL=0

ok()   { PASS=$((PASS + 1)); printf '  [PASS] %s\n' "$1"; }
bad()  { FAIL=$((FAIL + 1)); printf '  [FAIL] %s\n' "$1"; }
note() { printf '  [INFO] %s\n' "$1"; }

if [ "$(id -u)" != "0" ]; then
  echo "run as root: su -c 'sh $0'" >&2
  exit 1
fi

echo "== TwT stealth check =="
echo "[*] kernel: $(uname -r)"

# ------------------------------------------------------------ auto-detect
NODE="$1"
if [ -z "$NODE" ]; then
  for f in /dev/*; do
    [ -c "$f" ] || continue
    n="${f#/dev/}"
    case "$n" in
      ashmem|binder|socket|urandom|random|mqueue|ashmem*|tty*|pts*|loop*|dm-*|ram*)
        continue ;;
    esac
    case "$n" in
      ??????) ;;   # exactly 6 characters
      *) continue ;;
    esac
    echo "$n" | grep -Eq '^[a-z0-9]{6}$' || continue
    [ "$(stat -c '%a' "$f" 2>/dev/null)" = "600" ] || continue
    [ "$(stat -c '%u' "$f" 2>/dev/null)" = "0" ] || continue
    [ "$(stat -c '%g' "$f" 2>/dev/null)" = "0" ] || continue
    NODE="$n"
    break
  done
fi
[ -n "$NODE" ] && note "checking /dev/$NODE" || note "no 6-char root:root 0600 node found"

# --------------------------------------------------------------- hiding
# 1
if grep -qi 'twt' /proc/modules 2>/dev/null; then
  bad "/proc/modules still lists the module"
else
  ok "/proc/modules has no twt entry"
fi

# 2
if ls /sys/module 2>/dev/null | grep -qi 'twt'; then
  bad "/sys/module still has a twt directory"
else
  ok "/sys/module has no twt directory"
fi

# 3
if grep -qE ' [a-zA-Z] twt_' /proc/kallsyms 2>/dev/null; then
  bad "/proc/kallsyms still exposes twt_ symbols"
else
  ok "/proc/kallsyms has no twt_ symbols"
fi

# 4
if grep -qi 'twt_driver' /proc/kallsyms 2>/dev/null; then
  bad "/proc/kallsyms still exposes twt_driver"
else
  ok "/proc/kallsyms has no twt_driver symbol"
fi

# 5 / 6
DMESG=""
if dmesg >/dev/null 2>&1; then
  DMESG="$(dmesg 2>/dev/null)"
fi
if [ -z "$DMESG" ]; then
  ok "dmesg not readable (nothing can leak)"
  ok "dmesg banner not visible"
else
  if printf '%s\n' "$DMESG" | grep -qi 'twt'; then
    bad "dmesg contains twt messages"
  else
    ok "dmesg has no twt messages"
  fi
  if printf '%s\n' "$DMESG" | grep -q 'Driver loaded successfully'; then
    bad "dmesg contains the loader banner"
  else
    ok "dmesg has no loader banner"
  fi
fi

# ------------------------------------------------------------- /dev node
# 7
if [ -n "$NODE" ] && [ -e "/dev/$NODE" ]; then
  ok "/dev/$NODE exists"
else
  bad "no matching 6-char device node in /dev"
fi

D="/dev/${NODE:-nonexistent}"

# 8
if [ -c "$D" ]; then ok "/dev/$NODE is a character device"; else bad "/dev/$NODE is not a character device"; fi

# 9
MODE="$(stat -c '%a' "$D" 2>/dev/null)"
if [ "$MODE" = "600" ]; then ok "node mode is 0600"; else bad "node mode is ${MODE:-?} (expected 600)"; fi

# 10
UID_="$(stat -c '%u' "$D" 2>/dev/null)"
if [ "$UID_" = "0" ]; then ok "node uid is 0"; else bad "node uid is ${UID_:-?} (expected 0)"; fi

# 11
GID_="$(stat -c '%g' "$D" 2>/dev/null)"
if [ "$GID_" = "0" ]; then ok "node gid is 0"; else bad "node gid is ${GID_:-?} (expected 0)"; fi

# 12
SIZE_="$(stat -c '%s' "$D" 2>/dev/null)"
if [ "$SIZE_" = "0" ]; then ok "node size is 0"; else bad "node size is ${SIZE_:-?} (expected 0)"; fi

# 13
STOCK=""
for s in samlog twt twt_driver; do
  [ -e "/dev/$s" ] && STOCK="$STOCK /dev/$s"
done
if [ -z "$STOCK" ]; then ok "no fixed-name nodes (/dev/samlog, /dev/twt, /dev/twt_driver)"; else bad "stock-ish nodes present:$STOCK"; fi

# 14
if grep -qi 'twt' /proc/devices 2>/dev/null; then
  bad "/proc/devices shows a twt device name"
else
  ok "/proc/devices has no twt device name"
fi

# 15
if [ -c "$D" ]; then
  MAJ=$(( 0x$(stat -c '%t' "$D" 2>/dev/null || echo 0) ))
  MIN=$(( 0x$(stat -c '%T' "$D" 2>/dev/null || echo 0) ))
  UE="/sys/dev/char/${MAJ}:${MIN}/uevent"
  if [ -r "$UE" ] && grep -qi 'twt' "$UE"; then
    bad "sysfs uevent exposes a twt DEVNAME"
  else
    ok "sysfs uevent DEVNAME is clean"
  fi
else
  bad "cannot resolve sysfs uevent (node missing)"
fi

# 16
if [ -n "$DMESG" ] && printf '%s\n' "$DMESG" | grep -qE 'BUG:|Oops|WARNING:.*twt|Call trace'; then
  bad "dmesg shows oops/warning traces"
else
  ok "no oops/warning traces in dmesg"
fi

echo
echo "== result: ${PASS} passed, ${FAIL} failed =="
if [ "$FAIL" -eq 0 ]; then
  echo "STEALTH_OK  (${PASS}/${PASS})"
  exit 0
fi
echo "STEALTH_FAIL (${PASS}/$((PASS + FAIL)))"
exit 1
