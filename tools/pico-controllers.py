#!/usr/bin/env python3
"""Controller input readout: prints a line whenever a controller's input bytes change.

Decodes bytes 49..54 of the controller reports (byte[2] = 0x22 / 0x42) with
the map from docs/hid-protocol.md, and shows whether each controller is
tracking (its pose changes) or asleep (it repeats its last pose).

Safe to run while Monado has the headset (hidraw gives every reader its own
queue); pass --no-wake then. Without Monado the wake reports are needed, or
the controller streams do not appear.

  tools/pico-controllers.py                    # until Ctrl-C
  tools/pico-controllers.py -d 60 -r dump.bin  # 60 s, raw 64-byte records saved
  tools/pico-controllers.py --replay captures/linux-hidraw-20261222-live.bin
"""
import argparse, os, select, struct, sys, time

ap = argparse.ArgumentParser()
ap.add_argument("-D", "--device", default=None, help="default: found by VID/PID")
ap.add_argument("-d", "--duration", type=float, default=0.0, help="0 = until Ctrl-C")
ap.add_argument("-r", "--record", default=None, help="append raw 64-byte reports to FILE")
ap.add_argument("--replay", default=None, help="decode a raw 64-byte dump instead of the device")
ap.add_argument("--no-wake", action="store_true",
                help="skip the wake reports (use when the driver already sent them)")
ap.add_argument("--buzz", action="append", default=[], metavar="left|right",
                help="send a vibration after the wake reports (repeatable, 1.5 s apart)")
ap.add_argument("--amplitude", type=float, default=0.5, help="vibration amplitude (default 0.5)")
ap.add_argument("--buzz-duration", type=float, default=0.3, help="vibration seconds (default 0.3)")
ap.add_argument("--analog-interval", type=float, default=0.1,
                help="minimum seconds between lines caused only by analog changes")
args = ap.parse_args()

NAMES = {0x22: "0x22 (L?)", 0x42: "0x42 (R?)"}
ASLEEP_AFTER = 0.5  # s of byte-identical pose = untracked (docs/hid-protocol.md)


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


WAKE = (rpt(0xAA, 0, 0, 0, 0),  # Pico's driver: request chaperone data? (unverified)
        rpt(0xAA, 0, 1, 0, 0))  # Pico's driver: "... end request sensor" -> pose streams


def vibration(index, amplitude, duration, frequency=1.0):
    """AA 01 'e' 'o' '3' + f32 duration, frequency, amplitude + u8 index (0 = 0x22, 1 = 0x42).

    Bytes 2..4 are leftovers of the model string "neo3" in Pico's driver; kept as sent.
    SteamVR's startup write (formerly "eo3 wake") is this with 0.1 s, 1.0, 0.16, index 1.
    """
    return rpt(0xAA, 0x01, 0x65, 0x6F, 0x33,
               *struct.pack("<fff", duration, frequency, amplitude), index)


def axis(b):
    """Pico's scaling: (b - 128) / 128, values above centre get +1 so 0xFF -> +1.0."""
    return (b - 128 + (1 if b > 0x80 else 0)) / 128.0


def decode(p, dev):
    b49, b50, sy, sx, trig, grip = p[49:55]
    a, b = ("X", "Y") if dev == 0x22 else ("A", "B")
    held = []
    if b49 & 0x01: held.append("grip-click")  # found 2026-12-23, not in Pico's map
    if b49 & 0x20: held.append("menu")
    if b49 & 0x10: held.append("system")
    if b50 & 0x01: held.append(f"{a}-click")
    if b50 & 0x02: held.append(f"{a}-touch")
    if b50 & 0x04: held.append(f"{b}-click")
    if b50 & 0x08: held.append(f"{b}-touch")
    if b50 & 0x10: held.append("stick-click")
    if b50 & 0x40: held.append("trigger>0")  # Pico logs kTriggerTouch; set iff trigger != 0
    unknown = (b49 & ~0x31 & 0xFF, b50 & ~0x5F & 0xFF)
    if any(unknown):
        held.append(f"UNKNOWN-BITS b49={unknown[0]:#04x} b50={unknown[1]:#04x}")
    return (f"stick x{axis(sx):+.2f} y{axis(sy):+.2f}  trig {trig:3d}  grip {grip:3d}  "
            + (" ".join(held) if held else "-"))


def reports():
    if args.replay:
        data = open(args.replay, "rb").read()
        t0 = t = None
        for i in range(0, len(data) - 63, 64):
            p = data[i:i + 64]
            if p[2] in (0x01, 0x22, 0x42):  # pose reports carry the device clock (ns)
                clock = int.from_bytes(p[55:63], "big") / 1e9
                t0 = clock if t0 is None else t0
                t = clock - t0
            if t is not None:
                yield t, p
        return
    dev = args.device or find_hidraw()
    if dev is None:
        sys.exit("No Pico headset found (looked for USB 2d40:0016). Is it plugged in?")
    fd = os.open(dev, os.O_RDWR | os.O_NONBLOCK)
    if not args.no_wake:
        for c in WAKE:
            os.write(fd, c)
            time.sleep(0.3)
    buzzes = [(1.0 + 1.5 * i, {"left": 0, "right": 1}[side]) for i, side in enumerate(args.buzz)]
    print(f"reading {dev}: press controls one at a time; Ctrl-C to stop\n", flush=True)
    t0 = time.monotonic()
    try:
        while True:
            t = time.monotonic() - t0
            if args.duration and t >= args.duration:
                return
            while buzzes and t >= buzzes[0][0]:
                idx = buzzes.pop(0)[1]
                os.write(fd, vibration(idx, args.amplitude, args.buzz_duration))
                print(f"{t:8.3f}  vibration sent to index {idx} ({NAMES[(0x22, 0x42)[idx]]})",
                      flush=True)
            if not select.select([fd], [], [], 0.1)[0]:
                yield t, None
                continue
            yield t, os.read(fd, 64)
    finally:
        os.close(fd)


rec = open(args.record, "ab") if args.record else None
state = {}  # dev -> dict
try:
    for t, p in reports():
        now = t
        if p is not None and len(p) == 64 and p[0] == 0xAA:
            if rec:
                rec.write(p)
            dev = p[2]
            if dev in NAMES:
                s = state.setdefault(dev, {"inp": None, "pose": None, "pose_t": now,
                                           "asleep": None, "line_t": -1.0, "low": None,
                                           "bat": None, "n": 0})
                s["n"] += 1
                pose = bytes(p[3:31])
                if pose != s["pose"]:
                    s["pose"], s["pose_t"] = pose, now
                asleep = now - s["pose_t"] > ASLEEP_AFTER
                inp = bytes(p[49:55])
                bits_changed = s["inp"] is None or inp[:2] != s["inp"][:2]
                analog_changed = s["inp"] is not None and inp[2:] != s["inp"][2:]
                at_rest = (inp[2:] == b"\x80\x80\x00\x00"
                           or s["inp"] is not None and s["inp"][2:] == b"\x80\x80\x00\x00")
                bits_changed = bits_changed or (analog_changed and at_rest)
                meta_changed = (asleep != s["asleep"] or p[1] != s["bat"]
                                or p[2] & 0x1F != s["low"])
                if (bits_changed or meta_changed
                        or (analog_changed and now - s["line_t"] >= args.analog_interval)):
                    print(f"{now:8.3f}  {NAMES[dev]}  {inp.hex(' ')}  {decode(p, dev)}"
                          f"  [{'ASLEEP' if asleep else 'tracking'} b1={p[1]}"
                          f" low5={p[2] & 0x1F}]", flush=True)
                    s["inp"], s["line_t"] = inp, now
                s["asleep"], s["bat"], s["low"] = asleep, p[1], p[2] & 0x1F
        # a controller whose stream stops is reported once
        for dev, s in state.items():
            if s.get("gone") is None and now - s.get("last", now) > 1.0:
                print(f"{now:8.3f}  {NAMES[dev]}  stream stopped", flush=True)
                s["gone"] = True
            if p is not None and len(p) == 64 and p[2] == dev:
                s["last"], s["gone"] = now, None
except KeyboardInterrupt:
    pass
finally:
    if rec:
        rec.close()
    for dev, s in sorted(state.items()):
        print(f"{NAMES[dev]}: {s['n']} reports")
