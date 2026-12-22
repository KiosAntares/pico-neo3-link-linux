# Pico Neo 3 Link: head tracking and pose prediction

The headset does its own inside-out tracking and fusion; the PC receives finished 6-DoF poses at
200 Hz over HID (`docs/hid-protocol.md`). The driver's job is to timestamp them correctly and
predict them to the time each frame is displayed. Status: **verified in the headset at 90 Hz on
2026-12-22** ("perfect", after two iterations described below).

## Pose frame (verified 2026-08-14)

- Quaternion order **(x, y, z, w)**, position in metres, right-handed, **+X right, +Y up,
  −Z forward** — OpenXR's convention. The wire values are copied straight into `xrt_pose`.
- Established with a cued capture: isolate one rotation at a time and read the axis from
  the delta quaternion against a still reference. Yaw left → `(+0.04, +0.999, +0.03)` = +Y; look up
  → `(+0.967, −0.185, −0.177)` = +X; roll left ear down → `(+0.29, +0.07, +0.95)` = +Z.
- Two methodology traps that produced wrong answers first: verifying orientation from translation
  (projecting onto the floor plane makes it blind to pitch), and taking the largest angle inside a
  cue window (a late hold bleeds into the next window). Trust the per-0.5 s timeline.
- Origin roughly floor-referenced: y ≈ 1.79 m standing and worn, ≈ 1.1 m carried in the hands.
  Positional jitter when still ≈ 0.05 mm stdev.
- Sleeping devices repeat their last pose byte-identically; the driver reports a pose that has not
  changed for 500 ms as untracked (`relation_flags = 0`).

## Timestamps: the device clock

Every pose report carries a **64-bit big-endian nanosecond counter at bytes 55..62** (Pico's driver
calls it `hmd_time_stamp`). Measured: exactly 5,000,000 ns per report (±18 µs), the same clock on all
three streams, about 60 ppm off the host's `CLOCK_MONOTONIC`, value ≈ headset uptime.

Host arrival times jitter by ±1 ms (USB polling), so they are a poor sample time. The driver maps
the device clock onto the host clock:

```
offset = min over a 1–2 s window of (arrival_host_ns − device_ns)
sample_time_host = device_ns + offset
```

The minimum strips USB/scheduling delay; two alternating 1 s buckets let the offset follow the
60 ppm drift. Timestamps are forced strictly increasing. The result is the arrival time of a
"zero-delay" report — the true sensor time is earlier by an unknown constant (fusion + USB latency),
which prediction then cannot account for; that constant has not been measured.

(The legacy driver reads only the low 40 bits, bytes 58..62, and detects wraps itself — equivalent
to reading the 64-bit value, which is what the main port does.)

## Prediction

Before 2026-12-22 the driver ignored the time Monado asked for and returned the newest sample. Pose
age then varied 0–5 ms from frame to frame; at 72 Hz it went unnoticed, at 90 Hz it looked
"a bit choppier / less consistent". (200 Hz samples against a 90 Hz refresh beat at 2.2 samples per
frame.)

Now (`pico_read_thread`, `pico_hmd_get_tracked_pose`):

- Each report is pushed into Monado's `m_relation_history` with its mapped timestamp and
  velocities.
- `get_tracked_pose(t)` interpolates between samples (lerp position, slerp orientation) or
  extrapolates past the newest sample with Monado's `m_predict_relation` (constant linear and
  angular velocity), capped at **60 ms** ahead of the newest sample.
- **Angular velocity = the headset's gyro** (bytes 43..48, int16 BE / 100 rad/s, head frame),
  rotated into the world frame with the sample's orientation (Monado's history expects world-frame
  angular velocity and converts back to body frame for integration).
- **Linear velocity = position difference** over `PICO_VEL_SAMPLES` samples (default 2 = 10 ms).
  The reported velocity (bytes 31..36) is not used because it is the IMU's velocity, ~6 cm from the
  tracked point (see below). Position prediction matters little: 0.2 m/s for 25 ms is 5 mm, and the
  curvature error is well under a millimetre.

First iteration used the quaternion difference over 10 ms for angular velocity too. In the
headset that felt "a bit floaty (a tiny amount) when moving my head in a vertical-plane circle, otherwise
perfect": a finite difference describes the motion half a baseline ago, so on a curve the prediction
keeps pointing along the old direction. Switching to the gyro (no lag) fixed it: "I'd say perfect
now".

| env var | default | effect |
|---------|---------|--------|
| `PICO_PREDICT` | 1 | 0 = old behaviour, newest sample regardless of the requested time |
| `PICO_GYRO` | 1 | 0 = angular velocity from quaternion differences instead of the gyro |
| `PICO_VEL_SAMPLES` | 2 | baseline (in 5 ms samples, 1..7) for the position-difference velocity |

## The kinematic fields, validated

`re/tools/kin.py <pcap | raw hidraw dump>` compares bytes 31..48 with derivatives of the pose
(needs numpy: `nix shell --impure --expr 'with import (builtins.getFlake "nixpkgs") {};
python3.withPackages (p: [ p.numpy ])' -c python3 -I re/tools/kin.py <file>`). Results on the
August SteamVR capture (4221 HMD samples, up to ~2 rad/s):

| field | best match | quality |
|-------|-----------|---------|
| 43..48 / 100 | angular velocity in the **head frame** | corr **0.999** per axis, scale 1.006–1.012, lag ≈ 0 (RMS 0.012 rad/s) |
| same | world frame | corr 0.78–0.99 (wrong frame) |
| 31..36 / 1000 | world-frame d(pos)/dt | corr 0.87–0.98 but scale 0.69–0.81 |
| same, lever-arm fit `v_rep = v + ω × (R·r)` | r = **(−0.056, −0.012, −0.056) m** in the head frame | residual 2.5 mm/s vs 15 mm/s without — i.e. the IMU's velocity |
| 37..42 / 100 | d²(pos)/dt² | corr ~0.7–0.78, scale ~0.6 — probably also at the IMU point; unused |

A 5 s live capture on 2026-12-22 (`captures/linux-hidraw-20261222-live.bin`, small head motions)
gave the same gyro result (corr 0.99, quantisation dominates at 0.01 rad/s steps).

## Ideas not pursued

- Use the reported IMU velocity minus `ω × (R·r)` instead of the position difference.
- Second-order (angular acceleration) prediction from gyro differences, for long prediction
  horizons.
- Measure the constant sensor-to-arrival latency (e.g. a photodiode, or correlating the gyro with a
  known motion) and subtract it from the mapped timestamps.
- Pico's own driver passes the gyro (head frame) as SteamVR's `vecAngularVelocity` and lets SteamVR
  predict; it timestamps at host arrival with `QueryPerformanceCounter`.
