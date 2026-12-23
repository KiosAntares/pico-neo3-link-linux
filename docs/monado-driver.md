# The Monado driver

An in-tree Monado driver, `drv_pico`, for the Pico Neo 3 Link in DisplayPort mode: the HMD and,
in the main port only (since 2026-12-23), both controllers. It exists in two forms:

- **The main port** (`monado/patches/*.patch` onto Monado `main`): the lean version, in Monado's
  commit style. **The default build since 2026-12-22**, in daily testing. See "Monado `main` port"
  below.
- **The legacy driver** (`monado/pico/` + `apply-to-monado.py`, Monado v25.1.0): the version it
  was developed in, with experiment switches. Daily-usable (Assetto Corsa at 90 Hz, 2026-12-22).
  HMD only, and it still sends the old third start report (a vibration pulse for the right
  controller). Selected with `PICO_MONADO=legacy`. Most of this file describes it; the lens model and the
  pose handling are the same in both.

## Files

| file | role |
|------|------|
| `monado/pico/pico_hmd.c` | the device: HID, calibration, pose thread, prediction, views, distortion (~1300 lines) |
| `monado/pico/pico_interface.h` | `drv_pico` doc group, `PICO_VID/PID`, `pico_hmd_present()`, `pico_hmd_create()` |
| `monado/pico/target_builder_pico.c` | the builder: claims the head when the HID node exists, priority 20 (beats `simulated`'s −50) |
| `monado/apply-to-monado.py` | grafts the three files into a Monado source tree and patches the registration points; idempotent |

All three source files carry `SPDX-License-Identifier: BSL-1.0` (Monado's licence), copyright
Kios Antares.

## Base and build

- Developed against **Monado v25.1.0** (the nixpkgs `monado.src`, tag `v25.1.0`); the port to `main`
  is in `monado/patches/`.
- `PICO_MONADO=legacy tools/pico-vr.sh build`: copies `nixpkgs#monado.src` to
  `~/.cache/pico-monado/monado` (once), runs `apply-to-monado.py`, then builds with CMake inside
  `nix develop nixpkgs#monado --profile ~/.cache/pico-monado/devshell` (the profile is a GC root,
  otherwise a garbage collection deletes the libraries the build links against). Output:
  `.../monado/build`. Rebuild after any change to `monado/pico/*` (the script re-copies the files).
  Builds clean, no warnings in `pico_hmd.c`.
- Registration points patched by `apply-to-monado.py` (nine): root `CMakeLists.txt` (`option`,
  `AVAILABLE_DRIVERS` entry — required or the driver never reaches the generated
  `xrt_config_drivers.h` — and the configure summary line); `src/xrt/drivers/CMakeLists.txt`
  (`drv_pico` static lib linking `aux_util aux_os aux_math`); `src/xrt/targets/common/CMakeLists.txt`
  (builder source + link); `target_builder_interface.h` (`T_BUILDER_PICO` define + create
  declaration — Monado gates the builder list on `T_BUILDER_*`); `target_lists.c` (builder list
  entry).
- **Plus one compositor change**, which turned out to be **inert**: `mesh.frag` gets an early-out that
  paints samples outside [0, 1] black. But on Linux Monado distorts in the compute path by default
  (`XRT_COMPOSITOR_COMPUTE` defaults to true off Android; the scripts never change it), so
  `mesh.frag` never runs; and the compute shader already samples with a border-black sampler.
  The black corners come from Monado itself. Kept only because it does no harm.

## How it works

`pico_hmd_create()`:
1. Find the hidraw node (`HID_ID=0003:00002D40:00000016` in `/sys/class/hidraw/*/device/uevent`),
   open with `os_hid_open_hidraw()`.
2. Write the three wake reports (`docs/hid-protocol.md`; the third is a vibration pulse, not
   needed — the main port sends only the first two).
3. `pico_read_calibration()`: read for ≤ 2.5 s until one HMD report (IPD, byte 63) and one
   heartbeat (12 calibration floats) are seen. Falls back to zero offsets / 63.4 mm with an error
   log.
4. Choose the lens-model IPD (`PICO_IPD_MM` > headset > `PICO_IPD_FALLBACK_MM` > 63.4).
5. `pico_setup_stacked_views()`: stacked, rotated views (left eye bottom), lens zone, lens-axis
   offsets, per-eye asymmetric FOV (`docs/optics.md`).
6. `pico_setup_distortion()`: installs `pico_hmd_compute_distortion` and fills Monado's mesh.
7. Create the `m_relation_history`, start `pico_read_thread`.

`pico_read_thread`: reads 64-byte reports; for `byte[2] == 0x01` copies quaternion + position,
tracks "last changed" (staleness), updates the live IPD, maps the device clock to host time,
computes velocities (gyro / position difference) and pushes into the history
(`docs/tracking.md`).

`pico_hmd_get_tracked_pose`: if the stream is live and prediction is on, interpolate/extrapolate the
history to the requested time (≤ 60 ms past the newest sample); otherwise the newest pose, untracked
when stale.

`pico_hmd_get_view_poses`: `u_device_get_view_poses` with eye separation = headset IPD (live).
Visibility mask: Monado's default (`u_device_get_visibility_mask`).

## Logs to expect (INFO level)

```
headset reports IPD 63.8 mm
per-eye calibration (mm, Lx Ly Rx Ry) narrow ... middle ... wide ...
FOV from lens model: 96.6 x 104.6 deg (panel tan 0.746 x 0.782)
IPD 63.8 mm -> middle zone; lens axis from half-panel centre: left -0.141, +0.174 mm, right -0.129, +0.299 mm (x towards the nose positive, y down)
FOV left eye 48.0 + 48.7 x 52.8 + 51.8, right eye 48.7 + 48.0 x 53.2 + 51.4 deg
eye layout: left eye on the bottom strip (as Pico's Windows driver)
lens polynomial: even powers in tan-angle, no fit; panel edge tan 0.746 -> factor 1.505 -> texture tan 1.123; chromatic on
pose prediction on (device clock; rotation from the headset gyro, position velocity over 2 samples)
Opened Pico Neo 3 Link on /dev/hidraw8
```

## Environment variables

Legacy driver (all read once at startup; the main port only reads `PICO_LOG`):

| variable | default | meaning |
|----------|---------|---------|
| `PICO_LOG` | info | driver log level |
| `PICO_PREDICT` | 1 | pose interpolation/prediction to the requested time |
| `PICO_GYRO` | 1 | angular velocity from the headset gyro (0: quaternion differences) |
| `PICO_VEL_SAMPLES` | 2 | position-difference baseline in 5 ms samples |
| `PICO_OPTICAL_OFFSETS` | 1 | apply the heartbeat's per-eye calibration |
| `PICO_IPD_MM` | — | force the lens-model IPD (mm); otherwise the headset's |
| `PICO_IPD_FALLBACK_MM` | — | used if no HMD report arrives at startup (`pico-vr.sh` exports the adb reading) |
| `PICO_EYES_LEFT_TOP` | 0 | old, wrong eye layout (for comparison) |
| `PICO_DIST_OFF` | 0 | no distortion (flat) |
| `PICO_DIST_NO_CA` | 0 | no chromatic correction |
| `PICO_DIST_CLAMP` | 0 | clamp corner samples onto the texture edge (only honoured with centred lens axes) |
| `PICO_DIST_LEGACY` | 0 | old UV-space model; with it `PICO_DIST_EVEN`, `PICO_DIST_SOLVE`, `PICO_DIST_NOFIT`, `PICO_FOV_DEG` |
| `PICO_DIST_K1..K4`, `PICO_DIST_SCALE`, `PICO_DIST_CA_R/B` | 0 / 1 | any non-default switches to Monado's panotools model (experiment knobs from before the real model was known) |

Monado / scripts:

| variable | used by | meaning |
|----------|---------|---------|
| `XRT_COMPOSITOR_DESIRED_MODE` | Monado | force a display mode index (e.g. the 72 Hz one) |
| `XRT_COMPOSITOR_SCALE_PERCENTAGE` | Monado | render scale; `serve` defaults it to 100 |
| `XRT_NO_STDIN=1` | Monado | required when monado-service has no terminal (else `epoll_ctl(stdin)` fails) |
| `PICO_DP_CONNECTOR` | `pico-vr.sh` | connector to wait for (default: the connected DP connector whose EDID says Pico) |
| `PICO_ADB_SERIAL` | `pico-vr.sh` | adb serial for the IPD fallback (default: the only adb device) |
| `PICO_MONADO_DIR` | scripts | build root (default `~/.cache/pico-monado`) |
| `PICO_MONADO` | `pico-vr.sh`, `xr-launch.sh` | `main` (default: Monado `main` + `monado/patches/`) or `legacy` (25.1.0 + `monado/pico/`) |
| `PICO_MONADO_BUILD` | `pico-vr.sh`, `xr-launch.sh` | run any other Monado build directory instead |
| `XR_LAUNCH_LOG=1` | `xr-launch.sh` | enable Proton's OpenXR trace (hundreds of MB per session) |

## Monado `main` port

Branch `pico-neo3` in `~/.cache/pico-monado/monado-main` (a cache: the durable copy is
`monado/patches/*.patch`, made with `git format-patch e0c88414..pico-neo3`; apply with `git am` on
a `main` checkout). Four commits in Monado's commit style:

1. `d/pico: Add Pico Neo 3 Link HMD driver`: `src/xrt/drivers/pico/` + the root and drivers
   `CMakeLists.txt` (option `XRT_BUILD_DRIVER_PICO`, depends on Linux + internal HID).
2. `t/common: Add Pico Neo 3 Link builder`: `target_builder_pico.c` + the target CMake,
   `target_builder_interface.h`, `target_lists.c`.
3. `a/bindings: Rebind Touch and simple controller bindings to the Pico Neo 3 controller`: two
   entries in `src/xrt/auxiliary/bindings/rebindings/` (copies of the Pico 4 ones; the two
   profiles have the same inputs). Without them only apps that suggest the
   `bytedance/pico_neo3_controller` or `khr/generic_controller` profile would get input.
4. `d/pico: Add Pico Neo 3 controllers` (2026-12-23): the HID pipe, reader thread, device-clock
   mapping and tracking origin move into a reference-counted `pico_system` (`pico_system.c`,
   `pico_internal.h`) shared by the HMD and two `pico_controller` devices
   (`pico_controller.c`); the builder opens all three through `pico_create_devices()`.

### Controllers (main port)

- Device `XRT_DEVICE_PICO_NEO3_CONTROLLER`, left/right hand roles, Monado's existing
  `bytedance/pico_neo3_controller` inputs and `XRT_OUTPUT_NAME_PICO_NEO3_HAPTIC`.
- Inputs from report bytes 49..54 (`docs/hid-protocol.md`): squeeze click from the grip-click bit,
  trigger click at 255, trigger touch at > 0, thumbstick touch when off centre or clicked; X/Y/A/B
  touch follow the clicks (no sensors).
- Pose: repeated poses (~20 % while held) are skipped; velocities are pose differences over two
  distinct samples, angular too (the report's angular velocity is world-frame and ~16 ms late);
  same history, prediction cap (60 ms) and 0.5 s staleness rule as the HMD — an asleep or
  switched-off controller reports no valid pose.
- Grip = raw pose × `handgrip` (0, 0.003, 0.097 m, 5.037° about X), aim = raw pose × `tip`
  (0, −0.010, −0.007 m, −1.282°): the pose components of Pico's controller render model.
- Haptics: one report per pulse (`AA 01 65 6F 33` + duration, frequency, amplitude, index),
  duration clamped to 0.03..10 s (`XRT_MIN_HAPTIC_DURATION` → 0.03 s), frequency at least 1,
  amplitude 0..1; Monado's stop (all zeros) becomes amplitude 0, which stops the motor. A stop is
  only written while a pulse may still be running (its duration + 100 ms for USB latency and a
  possible firmware minimum): Beat Saber sent ~204 000 stops among ~249 000 requests, nearly all
  to an idle motor.
- Tested 2026-12-23: `hello_xr` (Touch/simple bindings only) bound to the Neo 3 profile, its hand
  cubes followed the controllers and sat in the palm, squeeze vibrated, menu quit the session. A
  full Beat Saber session (native OpenXR via Proton) and a short Derail Valley test (OpenVR
  through xrizer) worked: poses, buttons, vibration on hits. Not yet tried: apps that suggest the
  Pico profile themselves, the aim pose on its own.

Differences from the daily driver (`monado/pico/`), which stays as is:

- Discovery through the prober: the builder finds `2d40:0016` with `u_builder_find_prober_device`,
  opens interface 3 with `xrt_prober_open_hid_interface` and reads the USB serial;
  `pico_create_devices(hid, serial, ...)` owns the handle (`pico_hmd_create(hid, serial)` before
  the controllers). No `/sys` scan, no `pico_hmd_present()`; builder priority 0 like other real
  HMDs.
- Only `PICO_LOG` is left. Gone: the legacy and panotools models, every `PICO_DIST_*`, `PICO_FOV_DEG`,
  `PICO_EYES_LEFT_TOP`, `PICO_PREDICT`, `PICO_GYRO`, `PICO_VEL_SAMPLES`, `PICO_OPTICAL_OFFSETS`,
  `PICO_IPD_MM`, `PICO_IPD_FALLBACK_MM` (always: prediction, gyro, 2-sample velocity, calibration,
  headset IPD or 63.4 mm).
- Device clock read as uint64 BE at bytes 55..62, no wrap logic.
- Thread helper and HID handle in the reference-counted `pico_system`, released by the last device;
  `u_device_populate_function_pointers`; `XRT_TRACKING_TYPE_OTHER`; serial from USB.
- No radial corner clamp (UVs may leave the texture; see "Panel corners" below).

Verified: builds warning-free (each commit on its own too); clang-tidy with Monado's config and the
`bugprone-*` checks clean; clang-format 19 (CI's version), codespell with Monado's word list,
`cmake-format --check` and `reuse lint` clean. The optics were byte-identical to the daily driver: a
harness ran both drivers' `pico_setup_*` and `compute_distortion` for three IPD zones x two eyes x
81 sample points with one unit's calibration, and the outputs matched exactly. The later rewrite
of the zone constants in millimetres (2026-12-22) moved the lens axes by float rounding only
(under 1e-5 px), in both drivers.
Headset test: the HMD in daily use since 2026-12-22; controllers tested 2026-12-23 (above).

Build and run: `tools/pico-vr.sh build` clones Monado (blobless) into
`~/.cache/pico-monado/monado-main` if needed, checks out `monado/patches/BASE` as branch
`pico-neo3`, applies the patches with `git am` and builds (RelWithDebInfo). It remembers the patch
series it applied (`.git/pico-applied`): a newer series in the repo replaces it, but a branch with
commits or uncommitted edits made by hand is built as it is, never overwritten. `serve`/`run` use
this build unless `PICO_MONADO=legacy`; `xr-launch.sh` follows the running `monado-service`.

Changing the driver: commit (amend or fixup) on `pico-neo3`, run `pico-vr.sh build`, then
re-export with `git format-patch -o monado/patches BASE..pico-neo3` (remove the old `*.patch`
first if a subject changed).

API drift since v25.1.0 (1342 commits) that the port must handle: `os_hid` moved to `a/hid`
(`hid/h_hid.h`, 2026-11); `u_builders` moved to `t/helpers` (2026-03); compositor shaders moved to
`src/xrt/auxiliary/render/shaders/` (2026-06); `xrt_device` changes (`is_form_factor_supported`
returns `xrt_result_t`, `get_presence` removed in favour of an input, `xrt_binding_profile`
removed, a unique ID field, `notify_chirality`); `m_relation_history`, `u_distortion_mesh`,
`xrt_prober` and `target_builder_interface.h` changed too.

Panel corners (checked 2026-12-22, corrects an earlier note): in both v25.1.0 and `main`, all four
final distortion passes (`crc_`/`crg_distortion_after_squash` and `_fast_path` in
`comp_render_cs.c` / `comp_render_gfx.c`) sample with `clamp_to_border_black`, and the vertex
shader's `transform_uv` puts the UVs in full-texture space, so a corner UV outside [0, 1] is black
without any patch. The compute path is the default on Linux, so `mesh.frag` was never involved. The
port needs no compositor change. Caveat: a UV outside the view's sub-rectangle but inside
the texture (app swapchains with both eyes in one image) samples the neighbouring texels, patch or
not; a visibility mask would fix that and save GPU time (`docs/open-questions.md`).

## Upstream

Not submitted to Monado, for now: this repo is a toolset for owners of the headset, and a
maintained Monado fork may follow.

Open items:

- Device naming: `XRT_DEVICE_GENERIC_HMD`; a proper device name would be cleaner.
- `nominal_frame_interval_ns` is a 72 Hz constant; harmless (the compositor uses the mode), but it
  could follow the EDID's preferred mode.
- Eye-to-head z offset (+0.038 m in Pico's driver): not added; nothing looks wrong without it.
- A visibility mask for the lens circle (`get_visibility_mask`), which also saves GPU time.
- Controllers: the remaining questions are in `open-questions.md`.
