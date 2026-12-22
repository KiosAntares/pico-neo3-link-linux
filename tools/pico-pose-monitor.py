#!/usr/bin/env python3
"""Live HMD pose readout, safe to run while Monado has the headset.

hidraw gives every reader its own queue, so this can run alongside the
driver. Prints one updating line: if the numbers move when you move your
head, tracking is live.
"""
import argparse, os, select, struct, sys, time

ap = argparse.ArgumentParser()
ap.add_argument("-D", "--device", default=None, help="default: found by VID/PID")
ap.add_argument("-d", "--duration", type=float, default=0.0, help="0 = until Ctrl-C")
ap.add_argument("--no-wake", action="store_true",
                help="skip the wake reports (use when the driver already sent them)")
args = ap.parse_args()


def find_hidraw():
    base = "/sys/class/hidraw"
    want = "HID_ID=0003:00002D40:00000016"
    for name in sorted(os.listdir(base)):
        try:
            with open(f"{base}/{name}/device/uevent") as f:
                if any(line.startswith(want) for line in f):
                    return f"/dev/{name}"
        except OSError:
            continue
    return None


dev = args.device or find_hidraw()
if dev is None:
    sys.exit("No Pico headset found (looked for USB 2d40:0016). Is it plugged in?")


def rpt(*p):
    b = bytearray(64)
    b[: len(p)] = bytes(p)
    return bytes(b)


fd = os.open(dev, os.O_RDWR | os.O_NONBLOCK)
if not args.no_wake:
    for c in (rpt(0xAA, 0, 0, 0, 0), rpt(0xAA, 0, 1, 0, 0),
              rpt(0xAA, 0x01, 0x65, 0x6F, 0x33, 0xCD, 0xCC, 0xCC, 0x3D,
                  0x00, 0x00, 0x80, 0x3F, 0x0A, 0xD7, 0x23, 0x3E, 0x01, 0, 0, 0)):
        os.write(fd, c)
        time.sleep(0.3)

print(f"reading {dev} — move your head; the numbers below must change\n")
print(f"  {'pos x':>8} {'pos y':>8} {'pos z':>8}   {'quat w':>7}   "
      f"{'rate':>7}  {'moved':>7}   state")

t0 = time.monotonic()
last_print = 0.0
n = 0
prev = None
last_change = 0.0
peak = 0.0
try:
    while True:
        now = time.monotonic()
        if args.duration and now - t0 >= args.duration:
            break
        if not select.select([fd], [], [], 0.1)[0]:
            continue
        d = os.read(fd, 512)
        if len(d) < 31 or d[0] != 0xAA or d[2] != 0x01:
            continue
        n += 1
        q = struct.unpack_from("<4f", d, 3)
        p = struct.unpack_from("<3f", d, 19)
        if prev is not None:
            moved = max(abs(p[i] - prev[i]) for i in range(3))
            if moved > 0.0005:
                last_change = now
                peak = max(peak, moved)
        prev = p

        if now - last_print >= 0.2:
            last_print = now
            el = max(now - t0, 0.5)   # avoid a nonsense rate on the first line
            live = (now - last_change) < 1.0
            state = "TRACKING (moving)" if live else "still / not moving"
            sys.stdout.write(
                f"\r  {p[0]:+8.3f} {p[1]:+8.3f} {p[2]:+8.3f}   {q[3]:+7.3f}   "
                f"{n/el:6.0f}/s  {peak*1000:6.1f}mm   {state:<20}")
            sys.stdout.flush()
except KeyboardInterrupt:
    pass
finally:
    os.close(fd)
    el = time.monotonic() - t0
    print(f"\n\n{n} HMD reports in {el:.1f}s ({n/el:.0f}/s), "
          f"largest single-sample movement {peak*1000:.1f}mm")
    print("tracking was LIVE" if peak > 0.002 else
          "no movement seen — headset asleep, or it never moved")
