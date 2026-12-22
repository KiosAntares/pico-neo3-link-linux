#!/usr/bin/env bash
# Read what the Pico headset really advertises on DisplayPort, bypassing the
# drm.edid_firmware override: the raw EDID over I2C-over-AUX and the DPCD link /
# DSC capabilities over native AUX. Read-only (an EDID read only sets the I2C
# offset pointer, as every EDID read does).
#
#   sudo tools/pico-dp-probe.sh [connector] [label]   (default: the headset's connector, "now")
#
# Writes captures/dp-probe-<label>-<time>.{txt,edid.bin} in this repo, owned by the
# invoking user. Run it once at 72 Hz and once after `pico-refresh.py 90`, then
# compare. The headset must be in DP mode (connector "connected").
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
CONN="${1:-$(pico_connector)}"
LABEL="${2:-now}"
USER_NAME="${DOAS_USER:-${SUDO_USER:-$(id -un)}}"
OUT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)/captures"
STAMP="$(date +%Y%m%d-%H%M%S)"
TXT="$OUT_DIR/dp-probe-$LABEL-$STAMP.txt"
BIN="$OUT_DIR/dp-probe-$LABEL-$STAMP.edid.bin"
# doas/sudo reset PATH; on NixOS python3 is then only found by its full path.
PY=$(command -v python3 || echo /run/current-system/sw/bin/python3)

[ "$(id -u)" = 0 ] || { echo "run as root (sudo/doas): AUX and I2C nodes are root-only" >&2; exit 1; }

SYS=$(ls -d /sys/class/drm/card*-"$CONN" 2>/dev/null | head -1 || true)
[ -n "$SYS" ] || { echo "no connector $CONN" >&2; exit 1; }
CARD=$(basename "$SYS" | sed 's/-.*//; s/card//')
AUX=$(ls -d "$SYS"/drm_dp_aux* 2>/dev/null | head -1 | xargs -r basename || true)
I2C=$(ls -d "$SYS"/i2c-* 2>/dev/null | head -1 | xargs -r basename || true)

modprobe i2c-dev

exec > >(tee "$TXT") 2>&1
echo "== $CONN ($SYS) at $(date -Is)"
echo "status: $(cat "$SYS/status")   modes (as the kernel sees them, override applied): $(tr '\n' ' ' < "$SYS/modes")"
echo "aux: ${AUX:-none}   i2c: ${I2C:-none}"
grep -o 'drm.edid_firmware=[^ ]*' /proc/cmdline || echo "no drm.edid_firmware override"

dpcd() { # addr(hex) len label
	local off=$((16#$1))
	printf '%-34s %06x: ' "$3" "$off"
	dd if="/dev/$AUX" bs=1 skip="$off" count="$2" iflag=skip_bytes,count_bytes status=none | od -An -tx1 -v | tr -s ' \n' ' '
	echo
}
if [ -n "$AUX" ]; then
	echo "== DPCD (native AUX)"
	DPCD_TXT=$(mktemp)
	{
	dpcd 0000 16 "receiver caps"
	dpcd 2200 16 "extended receiver caps (DP1.4)"
	dpcd 0060 16 "DSC caps (0x60 bit0 = DSC)"
	dpcd 0070 16 "DSC caps cont."
	dpcd 0090 2  "FEC caps"
	dpcd 0100 2  "link: LINK_BW_SET LANE_COUNT_SET"
	dpcd 0160 1  "DSC_ENABLE"
	dpcd 0400 12 "sink IEEE OUI / device id"
	} > "$DPCD_TXT"
	cat "$DPCD_TXT"
	"$PY" - "$DPCD_TXT" <<'EOF'
import re, sys
t = open(sys.argv[1]).read()
def row(label):
    m = re.search(re.escape(label) + r'\s+[0-9a-f]{6}: ([0-9a-f ]+)', t)
    return [int(x, 16) for x in m.group(1).split()] if m else []
rates = {0x06: 'RBR 1.62', 0x0a: 'HBR 2.7', 0x14: 'HBR2 5.4', 0x1e: 'HBR3 8.1'}
for lab in ('receiver caps', 'extended receiver caps (DP1.4)'):
    r = row(lab)
    if len(r) > 2:
        lanes = r[2] & 0x1f
        gbps = {0x06: 1.62, 0x0a: 2.7, 0x14: 5.4, 0x1e: 8.1}.get(r[1], 0) * lanes * 0.8
        print(f"-> {lab}: DPCD rev {r[0] >> 4}.{r[0] & 15}, max {rates.get(r[1], hex(r[1]))} Gbps x {lanes} lanes = {gbps:.2f} Gbps payload")
d = row('DSC caps (0x60 bit0 = DSC)')
if d:
    print(f"-> DSC supported: {'yes' if d[0] & 1 else 'no'} (DSC {d[1] & 15}.{d[1] >> 4})")
l = row('link: LINK_BW_SET LANE_COUNT_SET')
if len(l) == 2:
    print(f"-> current link: {rates.get(l[0], hex(l[0]))} Gbps x {l[1] & 0x1f} lanes")
EOF
	rm -f "$DPCD_TXT"
fi

if [ -n "$I2C" ]; then
	echo "== raw EDID over /dev/$I2C (E-DDC, address 0x50, segment pointer 0x30)"
	"$PY" - "/dev/$I2C" "$BIN" <<'EOF'
import fcntl, struct, sys, ctypes
I2C_RDWR, I2C_M_RD = 0x0707, 0x0001
class msg(ctypes.Structure):
    _fields_ = [('addr', ctypes.c_uint16), ('flags', ctypes.c_uint16), ('len', ctypes.c_uint16), ('buf', ctypes.c_void_p)]
class rdwr(ctypes.Structure):
    _fields_ = [('msgs', ctypes.POINTER(msg)), ('nmsgs', ctypes.c_uint32)]
fd = open(sys.argv[1], 'r+b', buffering=0)
def block(n):
    seg = (ctypes.c_uint8 * 1)(n // 2)
    off = (ctypes.c_uint8 * 1)((n % 2) * 128)
    data = (ctypes.c_uint8 * 128)()
    ms = []
    if n >= 2:
        ms.append(msg(0x30, 0, 1, ctypes.addressof(seg)))
    ms += [msg(0x50, 0, 1, ctypes.addressof(off)), msg(0x50, I2C_M_RD, 128, ctypes.addressof(data))]
    arr = (msg * len(ms))(*ms)
    fcntl.ioctl(fd, I2C_RDWR, rdwr(arr, len(ms)))
    return bytes(data)
edid = block(0)
for i in range(1, edid[126] + 1):
    edid += block(i)
open(sys.argv[2], 'wb').write(edid)
print(f"{len(edid)} bytes, {edid[126]} extension block(s), header ok: {edid[:8] == bytes([0,255,255,255,255,255,255,0])}")
def dtd(b):
    pc = struct.unpack_from('<H', b, 0)[0] * 10_000
    if pc == 0:
        return None
    ha = b[2] | (b[4] >> 4) << 8; hb = b[3] | (b[4] & 15) << 8
    va = b[5] | (b[7] >> 4) << 8; vb = b[6] | (b[7] & 15) << 8
    return f"{ha}x{va} @ {pc / ((ha + hb) * (va + vb)):.3f} Hz, pixel clock {pc / 1e6:.2f} MHz, htotal {ha + hb}, vtotal {va + vb}"
for o in range(54, 126, 18):
    d = dtd(edid[o:o + 18])
    if d:
        print("base DTD:", d)
for blk in range(1, len(edid) // 128):
    b = edid[blk * 128:(blk + 1) * 128]
    print(f"block {blk}: tag {b[0]:#04x}" + (" (DisplayID)" if b[0] == 0x70 else " (CTA-861)" if b[0] == 0x02 else ""))
    if b[0] == 0x70:
        # DisplayID 1.x data blocks: type I timings (tag 0x03), 20 bytes each
        i = 5
        while i < 5 + b[2] and i < 127:
            tag, ln = b[i], b[i + 2]
            if tag == 0x03:
                for t in range(i + 3, i + 3 + ln, 20):
                    x = b[t:t + 20]
                    pc = (x[0] | x[1] << 8 | x[2] << 16) * 10_000 + 10_000
                    ha = (x[4] | x[5] << 8) + 1; hb = (x[6] | x[7] << 8) + 1
                    va = (x[12] | x[13] << 8) + 1; vb = (x[14] | x[15] << 8) + 1
                    print(f"  DisplayID type I: {ha}x{va} @ {pc / ((ha + hb) * (va + vb)):.3f} Hz, pixel clock {pc / 1e6:.2f} MHz")
            elif tag:
                print(f"  DisplayID block tag {tag:#04x}, {ln} bytes")
            i += 3 + ln
EOF
	chown "$USER_NAME" "$BIN" 2>/dev/null || true
	echo "saved $BIN (decode fully: nix run nixpkgs#edid-decode -- $BIN)"
fi

AMD="/sys/kernel/debug/dri/$CARD/$CONN"
if [ -d "$AMD" ]; then
	echo "== amdgpu debugfs $AMD"
	for f in link_settings dsc_clock_en dsc_slice_width dsc_slice_height dsc_bits_per_pixel dsc_pic_width dsc_pic_height dsc_chunk_size dsc_slice_bpg; do
		[ -r "$AMD/$f" ] && printf '%-20s %s\n' "$f" "$(tr -d '\0' < "$AMD/$f" 2>/dev/null | tr '\n' ' ')"
	done
fi
chown "$USER_NAME" "$TXT" 2>/dev/null || true
echo "saved $TXT"
