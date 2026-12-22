#!/usr/bin/env bash
# Swap the headset's EDID override at runtime, without a rebuild or reboot.
# The connector defaults to the one whose EDID names Pico.
#
#   sudo tools/pico-edid-live.sh load <edid.bin> [connector]
#   sudo tools/pico-edid-live.sh reset [connector]      # back to drm.edid_firmware
#
# A debugfs edid_override takes precedence over drm.edid_firmware (the kernel
# checks it first), lasts until reset or reboot, and is followed by a re-probe so
# the compositor sees the new mode list. Stop Monado (pico-vr.sh serve) first:
# the re-probe is a hotplug as far as the lease is concerned.
set -euo pipefail

# Default connector: the connected DisplayPort connector whose EDID names Pico.
pico_connector() {
	local c
	for c in /sys/class/drm/card*-DP-*; do
		[ "$(cat "$c/status" 2>/dev/null)" = connected ] || continue
		grep -qai pico <"$c/edid" 2>/dev/null && { basename "$c" | sed 's/^card[0-9]*-//'; return 0; }
	done
	echo DP-3
}

CMD="${1:-}"
case "$CMD" in
load) FILE="${2:?edid file}"; CONN="${3:-$(pico_connector)}" ;;
reset) CONN="${2:-$(pico_connector)}" ;;
*) sed -n '2,11p' "$0" | sed 's/^# \?//'; exit 1 ;;
esac

[ "$(id -u)" = 0 ] || { echo "run as root (sudo/doas)" >&2; exit 1; }
if pgrep -x monado-service >/dev/null; then
	echo "monado-service is running; stop pico-vr.sh serve first" >&2
	exit 1
fi

SYS=$(ls -d /sys/class/drm/card*-"$CONN" 2>/dev/null | head -1 || true)
[ -n "$SYS" ] || { echo "no connector $CONN" >&2; exit 1; }
CARD=$(basename "$SYS" | sed 's/-.*//; s/card//')
OVR="/sys/kernel/debug/dri/$CARD/$CONN/edid_override"
[ -e "$OVR" ] || mount -t debugfs none /sys/kernel/debug 2>/dev/null || true
[ -w "$OVR" ] || { echo "no $OVR" >&2; exit 1; }

if [ "$CMD" = load ]; then
	size=$(stat -c %s "$FILE")
	[ $((size % 128)) -eq 0 ] || { echo "$FILE is $size bytes, not a whole number of EDID blocks" >&2; exit 1; }
	# One write: the kernel takes the whole EDID from a single write() call.
	dd if="$FILE" of="$OVR" bs="$size" count=1 status=none
	echo "loaded $FILE ($size bytes) as the $CONN override"
else
	printf reset > "$OVR"   # exactly 5 bytes: the kernel compares the whole write
	echo "removed the debugfs override; $CONN falls back to drm.edid_firmware"
fi

# amdgpu only re-reads the EDID on a hotplug: writing "detect" to the status
# file re-uses the cached sink. Its debugfs trigger_hotplug re-runs detection
# (link detect + EDID read, which applies the override) and sends the uevent.
before=$(md5sum < "$SYS/edid")
HP="$(dirname "$OVR")/trigger_hotplug"
if [ -w "$HP" ]; then
	echo 1 > "$HP"
	echo "re-ran detection via $HP"
else
	echo detect > "$SYS/status"
	echo "re-probed via $SYS/status (no amdgpu trigger_hotplug)"
fi
for i in $(seq 1 20); do
	[ "$(md5sum < "$SYS/edid")" != "$before" ] && break
	sleep 0.25
done
[ "$(md5sum < "$SYS/edid")" != "$before" ] && echo "kernel EDID changed" ||
	echo "kernel EDID unchanged -- if that is unexpected, take the headset out of DP mode and back in (a real hotplug)"
echo "$CONN: $(cat "$SYS/status")"
# The sysfs mode list has no refresh rates; decode what the kernel now uses.
# doas/sudo reset PATH; on NixOS python3 is then only found by its full path.
"$(command -v python3 || echo /run/current-system/sw/bin/python3)" - "$SYS/edid" <<'EOF'
import sys
e = open(sys.argv[1], 'rb').read()
print(f"kernel EDID: {len(e)} bytes")
for blk in range(1, len(e) // 128):
    b = e[blk * 128:(blk + 1) * 128]
    if b[0] != 0x70:
        continue
    i = 5
    while i < 5 + b[2] and b[i]:
        if b[i] == 0x03:
            for t in range(i + 3, i + 3 + b[i + 2], 20):
                x = b[t:t + 20]
                pc = ((x[0] | x[1] << 8 | x[2] << 16) + 1) * 10_000
                ha, hb = (x[4] | x[5] << 8) + 1, (x[6] | x[7] << 8) + 1
                va, vb = (x[12] | x[13] << 8) + 1, (x[14] | x[15] << 8) + 1
                print(f"  mode {ha}x{va} @ {pc / ((ha + hb) * (va + vb)):.3f} Hz ({pc / 1e6:.2f} MHz)")
        i += 3 + b[i + 2]
EOF
