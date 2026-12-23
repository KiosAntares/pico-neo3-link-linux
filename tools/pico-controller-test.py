#!/usr/bin/env python3
"""Guided controller test: prints each step with a countdown, buzzes the controller
at the start of every step, and records the raw HID stream plus step markers.

  tools/pico-controller-test.py motion  OUT.bin   # right controller: still, roll, pitch, yaw, rest
  tools/pico-controller-test.py buttons OUT.bin   # every control on both controllers
  tools/pico-controller-test.py haptics OUT.bin   # numbered vibration pulses on the right controller

Writes OUT.bin (raw 64-byte reports) and OUT.bin.steps (one JSON line per step:
name, index of its first report in OUT.bin). Run it while Monado is NOT running
(it sends the wake reports itself), or pass --no-wake.
"""
import argparse, json, os, select, struct, sys, time

TESTS = {
    "motion": [
        # (step name, controller to buzz, seconds, instruction)
        ("aim", "right", 5, "RIGHT controller: aim it like a laser pointer at the horizon, straight ahead. Keep it STILL."),
        ("roll", "right", 5, "Twist your wrist back and forth quickly (like turning a doorknob)."),
        ("pitch", "right", 5, "Flick it UP and DOWN quickly."),
        ("yaw", "right", 5, "Sweep it LEFT and RIGHT quickly."),
        ("rest", "right", 30, "Put it FLAT on the table, buttons up. Do not touch it until the end."),
    ],
    "buttons": [
        ("L-trigger", "left", 4, "LEFT: squeeze the trigger slowly all the way, then release."),
        ("L-grip", "left", 4, "LEFT: squeeze the grip, then release."),
        ("L-X", "left", 3, "LEFT: press X."),
        ("L-Y", "left", 3, "LEFT: press Y."),
        ("L-stick", "left", 6, "LEFT: stick forward, right, back, left, then click it."),
        ("L-menu", "left", 3, "LEFT: press the menu button."),
        ("R-trigger", "right", 4, "RIGHT: squeeze the trigger slowly all the way, then release."),
        ("R-grip", "right", 4, "RIGHT: squeeze the grip, then release."),
        ("R-A", "right", 3, "RIGHT: press A."),
        ("R-B", "right", 3, "RIGHT: press B."),
        ("R-stick", "right", 6, "RIGHT: stick forward, right, back, left, then click it."),
        ("R-home", "right", 3, "RIGHT: short-press the home button."),
    ],
}
LEAD = 3  # seconds of countdown before each step

# Haptics test: (description, bytes 2..4, duration s, frequency, amplitude, stop after s or None)
EO3 = (0x65, 0x6F, 0x33)  # leftovers of "neo3" in Pico's driver
PULSES = [
    ("reference: 0.3 s, amplitude 0.6", EO3, 0.3, 1.0, 0.6, None),
    ("same, but bytes 2..4 zeroed", (0, 0, 0), 0.3, 1.0, 0.6, None),
    ("short: 0.03 s, amplitude 0.6", EO3, 0.03, 1.0, 0.6, None),
    ("long 1.5 s, but a stop (amplitude 0) sent after 0.3 s", EO3, 1.5, 1.0, 0.6, 0.3),
    ("weak: 0.3 s, amplitude 0.2", EO3, 0.3, 1.0, 0.2, None),
    ("strong: 0.3 s, amplitude 1.0", EO3, 0.3, 1.0, 1.0, None),
    ("frequency 320: 0.3 s, amplitude 0.6", EO3, 0.3, 320.0, 0.6, None),
    ("frequency 50: 0.3 s, amplitude 0.6", EO3, 0.3, 50.0, 0.6, None),
]
PULSE_GAP = 3.0

ap = argparse.ArgumentParser()
ap.add_argument("test", choices=sorted(TESTS) + ["haptics"])
ap.add_argument("out")
ap.add_argument("-D", "--device", default=None, help="default: found by VID/PID")
ap.add_argument("--no-wake", action="store_true")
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


def rpt(*p):
    b = bytearray(64)
    b[: len(p)] = bytes(p)
    return bytes(b)


def vibration(index, amplitude, duration, frequency=1.0, opcode=(0x65, 0x6F, 0x33)):
    """AA 01 + 3 bytes + f32 duration s, frequency, amplitude + u8 index (0 left, 1 right)."""
    return rpt(0xAA, 0x01, *opcode, *struct.pack("<fff", duration, frequency, amplitude), index)


dev = args.device or find_hidraw()
if dev is None:
    sys.exit("No Pico headset found (looked for USB 2d40:0016). Is it plugged in?")
fd = os.open(dev, os.O_RDWR | os.O_NONBLOCK)
if not args.no_wake:
    for c in (rpt(0xAA, 0, 0, 0, 0), rpt(0xAA, 0, 1, 0, 0)):
        os.write(fd, c)
        time.sleep(0.3)

out = open(args.out, "wb")
steps = open(args.out + ".steps", "w")
count = 0


def pump(seconds, status=None):
    """Record for `seconds`, optionally showing a countdown line."""
    global count
    end = time.monotonic() + seconds
    while True:
        left = end - time.monotonic()
        if left <= 0:
            break
        if status:
            sys.stdout.write(f"\r   {status} {left:4.1f} s ")
            sys.stdout.flush()
        if select.select([fd], [], [], min(left, 0.05))[0]:
            p = os.read(fd, 64)
            if len(p) == 64:
                out.write(p)
                count += 1
    if status:
        sys.stdout.write("\r" + " " * 60 + "\r")


if args.test == "haptics":
    print(f"\nhaptics test: {len(PULSES)} numbered pulses on the RIGHT controller, "
          f"{PULSE_GAP:.0f} s apart. Hold it and note what you feel for each number.\n")
    pump(2, "starting in")
    for i, (text, op, dur, freq, amp, stop) in enumerate(PULSES, 1):
        print(f"[{i}/{len(PULSES)}] {text}", flush=True)
        os.write(fd, vibration(1, amp, dur, freq, op))
        if stop is not None:
            pump(stop)
            os.write(fd, vibration(1, 0.0, 0.1, 1.0, op))
            pump(PULSE_GAP - stop)
        else:
            pump(PULSE_GAP)
    print("\nDone.")
    out.close(); steps.close(); os.close(fd)
    sys.exit(0)

plan = TESTS[args.test]
print(f"\n{args.test} test: {len(plan)} steps, about "
      f"{sum(s[2] + LEAD for s in plan)} s. The controller buzzes when each step starts.\n")
try:
    for i, (name, side, secs, text) in enumerate(plan, 1):
        print(f"[{i}/{len(plan)}] NEXT: {text}")
        pump(LEAD, "starting in")
        os.write(fd, vibration({"left": 0, "right": 1}[side], 0.6, 0.15))
        steps.write(json.dumps({"step": name, "first_report": count}) + "\n")
        print(f"        GO  ({secs} s)")
        pump(secs, "time left")
    steps.write(json.dumps({"step": "end", "first_report": count}) + "\n")
    print(f"\nDone: {count} reports in {args.out}")
except KeyboardInterrupt:
    print(f"\nStopped: {count} reports in {args.out}")
finally:
    out.close()
    steps.close()
    os.close(fd)
