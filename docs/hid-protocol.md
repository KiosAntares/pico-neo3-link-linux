# Pico Neo 3 Link: USB HID protocol (DisplayPort mode)

State of knowledge on 2026-12-23. Sources, in order of weight:

1. **Live measurement on Linux** (hidraw), many sessions 2026-08-14 to 2026-12-23.
2. **USB captures on Windows** (USBPcap): `captures/pass-a-nolink.pcap`, `pass-b-link.pcap`,
   `pass-b-connect.pcap` (Pico Connect only) and `pass-c-steamvr.pcap` (SteamVR + Pico's driver);
   the headset's serial number is overwritten with `X`s in the published copies.
3. **Pico's Windows SteamVR driver** `driver_pico.dll` and `Pico Link.exe`, decompiled with Ghidra
   (decompiled code is not published, only the facts are recorded here; method in
   `re/tools/README.md`).

Every field is marked **verified** (measured on the device), **from Pico's driver** (read in the
decompiled code, not yet measured), or **hypothesis**.

---

## USB identity

The headset has two USB-C ports. The Link (DisplayPort) cable carries both the DP signal and the
`2d40:0016` USB device below; a normal USB-C cable in the other port gives adb.

| port | VID:PID | what it exposes |
|------|---------|-----------------|
| DP / "Link" cable | `2d40:0016` (bcdDevice `0x0419`, product string "MTP") | 3 audio-class interfaces + **1 HID interface** (EP `0x82` IN, EP `0x02` OUT). No adb. |
| other port | `2d40:00b7` ("Pico Neo3 Link") | **adb** (`adb devices` shows the headset serial) |

- The PID does **not** change when Pico Link / Pico Connect "connects": no re-enumeration, no
  network adapter appears. Everything rides on the HID interface. (verified, Windows captures)
- HID report descriptor (verified):
  ```
  05 01 09 00 A1 01 85 AA 15 00 25 FF 19 01 29 08 95 3F 75 08 81 02 19 01 29 08 91 02 C0
  ```
  i.e. a single opaque vendor pipe: **report ID `0xAA`, 63-byte IN and OUT reports**, no usages.
  On the wire every report is 64 bytes including the ID byte. No feature reports are used.
- Linux: plain `/dev/hidrawN`, `open(O_RDWR)` + `read()`/`write()` of 64-byte buffers. hidapi is not
  needed (on Linux it is a hidraw wrapper for this device anyway). **Every reader gets its own
  copy of every IN report**, so a monitor tool can read alongside the Monado driver.
- Finding the node: match `HID_ID=0003:00002D40:00000016` in `/sys/class/hidraw/*/device/uevent`.
  The number changes between boots/plugs (seen as hidraw2 and hidraw8).
- Permissions: the user running Monado needs read/write access to the node, e.g. with
  ```
  SUBSYSTEM=="hidraw", ATTRS{idVendor}=="2d40", ATTRS{idProduct}=="0016", TAG+="uaccess"
  ```
  (its natural upstream home is the `xr-hardware` udev rules package).

## Host → headset (EP 0x02)

### Start the tracking stream (verified)

SteamVR + `driver_pico.dll` write three reports at session start (`pass-c-steamvr.pcap`, nothing
else ever). Only the first two are needed (verified 2026-12-23: the pose streams start without the
third):

```
AA 00 00 00 00 ...                                       (rest zero, 64 bytes total)
AA 00 01 00 00 ...
```

Both are built by one function in Pico's driver, `AA 00 <n>`; the `n = 1` call is logged as
"get chaperone data end request sensor", so `AA 00 01` reads as **request the sensor (pose)
streams** and `AA 00 00` as the request that precedes it (hypothesis: request chaperone data).
After them the pipe switches from its idle content (type-4 stream only) to the three pose streams
plus the heartbeat. A 90 s run needed no re-arming.

The third write in the capture is **not** a configuration command but a **vibration pulse** (next
section): 0.1 s, frequency 1.0, amplitude 0.16, right controller. The "eo3" that used to be read
as an opcode is the tail of the headset model string "neo3".

### Vibration (verified 2026-12-23)

```
AA 01 65 6F 33 | duration f32 | frequency f32 | amplitude f32 | index u8 | 00 ...
```

| bytes | content |
|-------|---------|
| 1 | `0x01` |
| 2..4 | `65 6F 33`: in Pico's driver, leftovers of the model string "neo3" in a reused buffer (byte 1 overwrites the "n"). Send them as is: a pulse with these bytes zeroed also vibrated but felt different (one test, not understood). |
| 5..8 | duration, float32 LE, seconds |
| 9..12 | frequency, float32 LE |
| 13..16 | amplitude, float32 LE, 0..1 |
| 17 | controller: **0 = left (`0x22`), 1 = right (`0x42`)** |

Tested on both controllers (`tools/pico-controller-test.py haptics`): a 0.03 s pulse is shorter
than a 0.3 s one (Pico's driver clamps to ≥ 0.1 s, the headset does not need it); amplitude 0.2
vs 1.0 is clearly weaker vs stronger; frequency 1, 50 and 320 feel the same (one motor
frequency; Pico's driver sends at least 1.0); a new command replaces the running one, so a pulse
with amplitude 0 stops a long vibration (with a short taper). In streaming (Wi-Fi) mode Pico's
driver sends the same request over UDP instead.

### Refresh-rate command (from Pico Link, untested on Linux)

`Pico Link.exe` (Qt app) has a HID thread that writes

```
AA 64 64 72 72 <rate>        "ddrr" + 'H' (0x48) = 72 Hz, 'Z' (0x5A) = 90 Hz
```

driven by `dprefreshrate` in `PicoLink\assistant.ini`. Pico Connect was captured sending
`AA 64 64 72 72 48` ("ddrrH") three times (t = 0.389 / 1.583 / 2.592 s in `pass-b-connect.pcap`).
Pico's UI says *"A graphics card supporting DSC is required to display 90Hz"*. The setting appears
to **persist in the headset**: on 2026-12-22 its EDID advertised only 90 Hz although nothing had
sent the command since August (see `docs/display.md`). `tools/pico-refresh.py 72|90` sends it; it
has never been needed or verified on Linux.

## Headset → host (EP 0x82)

### Dispatch (from Pico's driver, consistent with every capture)

Pico's report handler dispatches on **`byte[2] >> 5`**:

| `byte[2]` seen | type | meaning |
|----------------|------|---------|
| `0x01` | 0 | **HMD pose** |
| `0x22` | 1 | **controller, index 0** (X/Y buttons → left) |
| `0x42` | 2 | **controller, index 1** (A/B buttons → right) |
| `0x61` idle / `0x62` awake | 3 | **heartbeat with per-eye lens calibration** |
| `0x80` | 4 | **chaperone / guardian boundary data** (log strings "get chaperone data", "save chaperone") |

The low 5 bits of `byte[2]` are kept by Pico's controller handler as a separate field (meaning
unknown). **Key on `byte[2]`, never on `byte[1]`.**

### Rate and timing (verified)

- **200 to 250 Hz per device**, in device-clock steps of exactly 5 or 4 ms (±18 µs). Windows
  2026-08-14: 4221 reports per device in 21.1 s (200 Hz). Linux 2026-12-22: 800 HMD reports in
  4.0 s (200 Hz). Linux 2026-12-23, with both controllers awake: 212 and 221 reports/s, a mix of
  5 and 4 ms steps (4 ms more often while the controllers moved). What sets the rate is unknown;
  the driver does not depend on it (it uses the device clock).
- Host arrival jitter is about ±1 ms (USB polling), so timestamp samples with the device clock,
  not with arrival time.
- A device that is asleep (controller put down, headset off the face) keeps sending its **last pose
  byte-identical** at full rate. Treat a stream that has not changed for ~0.5 s as untracked.
  Live data always has nonzero jitter (~0.05 mm position stdev when still).

### HMD and controller pose report (types 0, 1, 2)

| bytes | content | status |
|-------|---------|--------|
| 0 | `0xAA` report ID | verified |
| 1 | status byte. HMD: 0x2E (Windows, Aug), 0x2C/0x2B/0x2A/0x2C (Linux, Aug), **94** (Dec 22, after hours on USB power), **100** (Dec 23, charged). Controllers: always 5. | **hypothesis: battery** (HMD in %, controllers 0..5). Not an identity, not a counter (it went back up). |
| 2 | device / type (`0x01`, `0x22`, `0x42`) | verified |
| 3..18 | orientation quaternion, 4 × float32 LE, order **(x, y, z, w)** | verified (norm 1.00000 over >27 000 reports; held level, `q[3]` ≈ ±0.994) |
| 19..30 | position, 3 × float32 LE, metres | verified |
| 31..36 | linear velocity, 3 × **int16 big-endian / 1000** → m/s | from Pico's driver; **verified** against d(pos)/dt: world frame, but the velocity **of the IMU**, offset ≈ (−56, −12, −56) mm in the head frame from the tracked point (lever-arm fit residual 2.5 mm/s). Reads ~25 % high under rotation. |
| 37..42 | linear acceleration, 3 × int16 BE / 100 → m/s² | from Pico's driver; correlates only ~0.75 with d²(pos)/dt² (frame / IMU point not established) |
| 43..48 | **angular velocity (gyro)**, 3 × int16 BE / 100 → rad/s, **in the head (body) frame** | from Pico's driver; **verified**: corr 0.999, scale 1.01, no lag (≤ half a sample) against the body-frame derivative of the quaternion (`re/tools/kin.py`, Aug capture and a live Linux capture) |
| 49..54 | HMD: always zero. Controllers: **input state**, see below | verified |
| 55..62 | **device clock, uint64 big-endian, nanoseconds** — Pico's driver logs it as `hmd_time_stamp` | verified: monotonic, identical across the three streams, 5,000,000 per report, ~60 ppm off the host clock. Looks like headset uptime (4731 s into the Aug session, 7488 s on 2026-12-22). |
| 63 | HMD: **IPD**, `(b + 578) / 10000` m. `0x78` → 69.8 mm, `60` → 63.8 mm | from Pico's driver; verified (follows the physical slider). On controller reports in Aug it read the same `0x78`; meaning there unknown. |

Pose frame (verified, `docs/tracking.md`): right-handed, **+Y up, −Z forward, +X right** — OpenXR's
own convention, so the pose is a straight copy into `xrt_pose`. The origin is roughly
floor-referenced (y ≈ 1.79 m standing, worn).

Pico's SteamVR driver fills `DriverPose_t` directly from these fields:
`vecPosition` ← 19..30, `qRotation` ← 3..18, `vecVelocity` ← 31..36, `vecAcceleration` ← 37..42,
`vecAngularVelocity` ← 43..48 (head-frame values passed as-is), `poseTimeOffset` ← ini key
`[Function] hmdpose` (default `0`), `result = Running_OK`, `deviceIsConnected` ← report byte 0 of
its copy. It timestamps with host `QueryPerformanceCounter` at arrival, not with the device clock.

### Controller input, bytes 49..54 (verified 2026-12-23)

Pico's driver decodes these bytes into SteamVR input; measured on Linux with
`tools/pico-controllers.py` / `tools/pico-controller-test.py` on both controllers. `0x22` is the
**left** controller (X/Y, menu), `0x42` the **right** (A/B, home) — verified by pressing, and by
vibration index 0/1.

| byte | bits / value | meaning | status |
|------|--------------|---------|--------|
| 49 | bit 0 | **grip click** (digital, with hysteresis: sets at grip = 255, can stay set while the value falls) | verified; not in Pico's map (it uses grip == 255) |
| 49 | bit 4 | system / home button (pressed on the right controller) | verified |
| 49 | bit 5 | menu button (pressed on the left controller) | verified |
| 50 | bit 0 | X (left) / A (right) click | verified |
| 50 | bit 2 | Y (left) / B (right) click | verified |
| 50 | bit 4 | thumbstick click | verified |
| 50 | bit 6 | set **exactly when trigger ≠ 0** (Pico logs it as `kTriggerTouch`) | verified: not a capacitive sensor |
| 50 | bits 1, 3 | X/A and Y/B touch in Pico's map | **never set**: resting a thumb on A does nothing; these controllers have no touch sensors |
| 51 | uint8, `0x80` centre | thumbstick **y, +1 = pushed forward**: (b − 128) / 128, +1 above centre so `0xFF` → +1.0 | verified (full 0..255 range) |
| 52 | uint8, `0x80` centre | thumbstick **x, +1 = right**, same scaling | verified |
| 53 | uint8 | trigger 0..255 | verified (smooth, reaches 255) |
| 54 | uint8 | grip 0..255 | verified; ramps 0 → 255 within ~30 ms, behaves more like an animated button than an analog axis |

Idle: `00 00 80 80 00 00`. Pico's driver derives the rest: trigger click = (value == 255), trigger
touch = (value ≠ 0), thumbstick touch = (x or y ≠ `0x80`), grip touch = (value ≠ 0). The stick
axes match OpenXR's convention as they are.

The August 2026 Linux test that found "no byte behaves like a button" was wrong: it read 31..50 as
one int16 block and took the input bytes for sign-extension bytes. The Windows capture also shows
input: byte 54 (grip) of the `0x22` stream ramps `00 15 1c 20 21 04 00` at t = 11.45 s.

### Controller pose (measured 2026-12-23)

- **Frame**: the raw controller pose is already aim-like: held like a laser pointer aimed at the
  horizon, controller −Z points forward, +Y up, +X right (`tools/pico-controller-test.py motion`).
- **Pose components** from Pico's render-model files (`rendermodels/pico_neo3_*controller/*.json`,
  `component_local` relative to the raw pose, same for left and right):
  `tip` origin (0, −0.010, −0.007) m, rotated −1.282° about X; `handgrip` origin
  (0, 0.003, 0.097) m, rotated 5.037° about X; also `base` (0, −0.014, 0.174), (−0.821°, −180°, 0)
  and `front` (0, −0.010, −0.007), −55° about X. SteamVR's OpenXR layer uses `tip` for aim and
  `handgrip` for grip when no `openxr_*` components exist.
- **Angular velocity (43..48)** is in the **world frame** (unlike the HMD's head-frame gyro) and
  **lags the pose by ~4 samples (~16 ms)**: correlation with the quaternion's world-frame rate
  0.95–0.97 at that lag, least-squares scale ~0.8 (0.86–0.90 / 0.68–0.85 body frame). It looks
  filtered; the pose itself may be predicted by the headset.
- **Repeats**: while held, ~20 % of the reports repeat the previous pose byte for byte (bytes
  3..54 identical), almost none while lying still. Distinct poses come every 4–5 ms (some 8 ms).
- **Sleep**: lying still on a table, a controller kept updating its pose for 30 s (0.03 mm
  drift), so "stopped changing for 0.5 s" means asleep only after a longer idle time (not timed).
- Byte 1 is always 5 on controllers (battery level on a 0..5 scale? untested), byte 2's low five
  bits always 2, byte 63 copies the HMD's IPD byte.

### Heartbeat (type 3: `0x61` idle, `0x62` awake)

~1 Hz, before and after the wake writes. **12 float32 LE starting at byte 5** = per-eye lens
calibration in millimetres, three IPD zones × (left x, left y, right x, right y), zones in the
order narrow / middle / wide (from Pico's driver; consistent with the optics, see
`docs/optics.md`). If floats 4..11 are all zero, Pico's driver uses the first four for every zone.

This unit's values, identical in the August capture and live in December (so: factory data):
```
narrow  -0.110573 -0.212145  0.047271 -0.411019
middle   0.139120 -0.179821 -0.127228 -0.307870
wide     0.352415 -0.010906 -0.236750 -0.314506
```
The rest of the heartbeat payload is unexplored. The heartbeat is byte-identical across button
presses (verified August), so it carries no input.

### Type 4 (`0x80`): guardian boundary, formerly misread as audio

What is on the wire (verified): while idle, `AA 00 80 01 0D` + 16-bit big-endian counter
(increments by 7) + 7 pairs of float32 LE, every 5 ms; only 39 distinct payloads, cycling over 273
samples (195 ms); values within about ±1.6, some pairs exactly (0, 0). With Pico Connect connected,
the same type carries `AA 00 80 00 00` and all zeros. After the wake writes it drops to ~8 reports/s.

Earlier interpretation ("an audio pipe carrying canned/silent audio") is **superseded**: Pico's
driver treats type 4 as chaperone data — it allocates a buffer, logs `get chaperone data`, and when
`byte[2] & 0xE0 == 0x80` logs `save chaperone` and reads a 16-bit big-endian count from bytes 3..4
(`0x010D` = 269 here). Best current reading: **the guardian polygon, ~269 floor points (x, z in
metres?), streamed 7 points per report**. Verify by decoding the points and plotting them against the
guardian drawn in the headset. `safe_region.exe` (SteamVR side) then turns it into chaperone bounds.

## Misc facts

- The **audio-class interfaces** carry real isochronous traffic when idle (218 isoc OUT packets in
  the idle capture) and none while Pico Connect is connected. Whether the headset works as a USB
  sound card on Linux in DP mode has not been tested.
- **adb** (`2d40:00b7` port): `adb shell` hangs from time to time; `adb kill-server && adb
  start-server` fixes it. Useful: `getprop sys.pxr.ipd.distance.value` (live IPD sensor),
  `dumpsys pxrhmdservice`, `logcat` (tag `PxrCompositor` logs the IPD and lens parameters),
  `/system/etc/pxrconfig/` (lens/display config files, `docs/optics.md`).
- USBPcap on Windows: `USBPcapCMD.exe -d \\.\USBPcap2 -A -o out.pcap` (`-A` is required). Parse
  with `re/tools/pcap62.py`; payload offset is the pseudo
  header length at record offset 0, endpoint at +21.
