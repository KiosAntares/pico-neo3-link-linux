#!/usr/bin/env python3
"""Ask the Pico Neo 3 Link for a DisplayPort refresh rate: 72 or 90 Hz.

This is what Pico Link sends on Windows (Pico Link.exe, decompiled 2026-12-22):
a HID report `AA 64 64 72 72 <rate>` -- ASCII "ddrr" plus the rate as a byte,
'H' (0x48) = 72 or 'Z' (0x5A) = 90 -- on the same hidraw pipe as the pose stream.
The `AA 64 64 72 72 48` ("ddrrH") seen in the Pico Connect USB capture is the
72 Hz form. Pico Connect wrote it three times a second apart; so does this.

Pico's own UI warns that 90 Hz needs a GPU with DSC (Display Stream Compression).
The headset is expected to re-present its EDID with the new mode afterwards; an
EDID override hides that, so read the real one with `sudo tools/pico-dp-probe.sh`.
Untested on Linux: the headset already advertised 90 Hz when this was written.

Usage: pico-refresh.py 72|90 [--listen SECONDS]
Needs write access to the headset's hidraw node (the udev rule in docs/linux-setup.md).
"""
import glob
import os
import sys
import time

VID_PID = "HID_ID=0003:00002D40:00000016"
RATES = {72: 0x48, 90: 0x5A}


def find_hidraw():
    for uevent in sorted(glob.glob("/sys/class/hidraw/hidraw*/device/uevent")):
        with open(uevent) as f:
            if VID_PID in f.read():
                return "/dev/" + uevent.split("/")[4]
    return None


def dp_status():
    out = []
    for c in sorted(glob.glob("/sys/class/drm/card*-DP-*")):
        try:
            with open(c + "/status") as f:
                st = f.read().strip()
            with open(c + "/modes") as f:
                modes = f.read().split()
        except OSError:
            continue
        out.append(f"{os.path.basename(c)}: {st} {' '.join(modes[:3])}")
    return out


def main():
    args = sys.argv[1:]
    if not args or int(args[0]) not in RATES:
        sys.exit(__doc__)
    rate = int(args[0])
    listen = float(args[args.index("--listen") + 1]) if "--listen" in args else 5.0

    dev = find_hidraw()
    if dev is None:
        sys.exit("no Pico HID interface (2d40:0016) -- headset plugged in and on?")

    report = bytes([0xAA, 0x64, 0x64, 0x72, 0x72, RATES[rate]]).ljust(64, b"\0")
    print(f"{dev}: requesting {rate} Hz ({report[:6].hex(' ')})")
    print("DP before:", "; ".join(dp_status()) or "no DP connectors")

    fd = os.open(dev, os.O_RDWR | os.O_NONBLOCK)
    t0 = time.time()
    seen = {}
    try:
        for i in range(3):
            n = os.write(fd, report)
            print(f"  write {i + 1}/3: {n} bytes")
            end = time.time() + 1.0
            while time.time() < end:
                try:
                    b = os.read(fd, 64)
                except BlockingIOError:
                    time.sleep(0.005)
                    continue
                if len(b) >= 3 and b[0] == 0xAA:
                    seen.setdefault((b[1], b[2]), (round(time.time() - t0, 2), b[:12].hex(" ")))
        end = time.time() + listen
        last = None
        while time.time() < end:
            try:
                b = os.read(fd, 64)
            except BlockingIOError:
                st = dp_status()
                if st != last:
                    print(f"  t={time.time() - t0:5.1f}s DP:", "; ".join(st))
                    last = st
                time.sleep(0.2)
                continue
            if len(b) >= 3 and b[0] == 0xAA:
                seen.setdefault((b[1], b[2]), (round(time.time() - t0, 2), b[:12].hex(" ")))
    finally:
        os.close(fd)

    print("report types seen (byte1, byte2) -> first time, first bytes:")
    for k, (t, h) in sorted(seen.items(), key=lambda kv: kv[1][0]):
        print(f"  {k[0]:02x} {k[1]:02x}  t={t:5.2f}s  {h}")
    print("DP after:", "; ".join(dp_status()))


if __name__ == "__main__":
    main()
