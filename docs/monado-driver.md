# The Monado driver

An in-tree Monado driver, `drv_pico`, for the Pico Neo 3 Link in DisplayPort mode: the HMD and
both controllers, as four patches for Monado `main` (`monado/patches/*.patch`, base commit in
`monado/patches/BASE`), in Monado's commit style. In daily use since 2026-12-22.

The driver was developed on Monado v25.1.0 as files grafted into the tree (HMD only, with
experiment switches). That version was retired on 2026-12-23 and removed from this repository; it
is still in the history (`monado/pico/` and `monado/apply-to-monado.py` up to commit `5daedcc`).

## Files

In the Monado tree after the patches:

| file | role |
|------|------|
| `src/xrt/drivers/pico/pico_system.c` | the shared part: HID pipe, start reports, reader thread (dispatch by `byte[2]`), device-clock mapping, tracking origin, velocity helper; reference-counted, released by the last device |
| `src/xrt/drivers/pico/pico_hmd.c` | the HMD: calibration, lens zones, views, distortion, pose history and prediction |
| `src/xrt/drivers/pico/pico_controller.c` | the two controllers: inputs, grip/aim poses, haptics |
| `src/xrt/drivers/pico/pico_internal.h` | shared definitions (report layout, `struct pico_system`) |
| `src/xrt/drivers/pico/pico_interface.h` | `drv_pico` doc group, `pico_create_devices()` |
| `src/xrt/targets/common/target_builder_pico.c` | the builder: finds `2d40:0016` through the prober, priority 0 like other real HMDs |
| `src/xrt/auxiliary/bindings/rebindings/*.json` | two entries: Touch and simple-controller bindings rebound to the Neo 3 controller |

All source files carry `SPDX-License-Identifier: BSL-1.0` (Monado's licence), copyright
Kios Antares.

The four commits, in Monado's commit style:

1. `d/pico: Add Pico Neo 3 Link HMD driver`: `src/xrt/drivers/pico/` + the root and drivers
   `CMakeLists.txt` (option `XRT_BUILD_DRIVER_PICO`, depends on Linux + internal HID).
2. `t/common: Add Pico Neo 3 Link builder`: `target_builder_pico.c` + the target CMake,
   `target_builder_interface.h`, `target_lists.c`.
3. `a/bindings: Rebind Touch and simple controller bindings to the Pico Neo 3 controller`: copies
   of the Pico 4 entries (the two profiles have the same inputs). Without them only apps that
   suggest the `bytedance/pico_neo3_controller` or `khr/generic_controller` profile would get
   input.
4. `d/pico: Add Pico Neo 3 controllers` (2026-12-23): the HID pipe, reader thread, device-clock
   mapping and tracking origin move into the shared `pico_system` (`pico_system.c`,
   `pico_internal.h`) used by the HMD and two `pico_controller` devices.

## Build

`tools/pico-vr.sh build` clones Monado (blobless) into `~/.cache/pico-monado/monado-main` if
needed, checks out `monado/patches/BASE` as branch `pico-neo3`, applies the patches with `git am`
and builds (RelWithDebInfo) inside `nix develop nixpkgs#monado --profile
~/.cache/pico-monado/devshell` (the profile is a GC root, otherwise a garbage collection deletes
the libraries the build links against). It remembers the patch series it applied
(`.git/pico-applied`): a newer series in the repo replaces it, but a branch with commits or
uncommitted edits made by hand is built as it is, never overwritten. Without Nix: the hand build
in `docs/linux-setup.md`. `xr-launch.sh` follows the running `monado-service`.

Changing the driver: commit (amend or fixup) on `pico-neo3`, run `pico-vr.sh build`, then
re-export from the repo root with
`git -C ~/.cache/pico-monado/monado-main format-patch -o "$PWD/monado/patches" $(cat monado/patches/BASE)..pico-neo3`
(remove the old `*.patch` first if a subject changed).

## How it works

`pico_create_devices(hid, serial, ...)`, called by the builder with the HID interface the prober
opened (interface 3) and the USB serial:
1. `pico_system_create()`: tracking origin, write lock, reader thread helper; writes the two start
   reports `AA 00 00` and `AA 00 01` (`docs/hid-protocol.md`).
2. `pico_hmd_create()`: `pico_read_calibration()` reads the pipe directly for ≤ 2.5 s until one
   HMD report (IPD, byte 63) and one heartbeat (12 calibration floats) are seen; without them the
   lens axes stay uncalibrated and the IPD is the middle stop (63.4 mm), with a warning.
   `pico_setup_optics()` picks the lens zone, lens-axis offsets and per-eye asymmetric FOV;
   `pico_setup_views()` sets up the stacked, rotated views (left eye bottom); the distortion is
   `pico_hmd_compute_distortion` (`docs/optics.md`).
3. Left and right controllers (`pico_controller_create()`).
4. The reader thread starts. It reads 64-byte reports and hands each to the device named by
   `byte[2]`, holding the system lock: the HMD copies quaternion + position, tracks "last changed"
   (staleness), follows the live IPD, maps the device clock to host time, computes velocities
   (gyro rotated to world, position difference over two samples) and pushes into its
   `m_relation_history` (`docs/tracking.md`); controllers likewise, plus their input bytes.

`pico_hmd_get_tracked_pose`: while the stream is live, interpolate/extrapolate the history to the
requested time (at most 60 ms past the newest sample); otherwise the newest pose, untracked when
stale (no change for 0.5 s).

`pico_hmd_get_view_poses`: `u_device_get_view_poses` with eye separation = headset IPD (live).
Visibility mask: Monado's default.

## Logs to expect (INFO level)

```
Headset reports IPD 63.8 mm
IPD 63.8 mm: middle lens zone
FOV left eye 48.0 + 48.7 x 52.8 + 51.8, right eye 48.7 + 48.0 x 53.2 + 51.4 deg
Opened Pico Neo 3 Link
Created Pico Neo 3 Left Controller
Created Pico Neo 3 Right Controller
```

`PICO_LOG=debug` (set by `pico-vr.sh run`, not by `serve`) adds a line per vibration command.

## Environment variables

| variable | used by | meaning |
|----------|---------|---------|
| `PICO_LOG` | driver | log level (default info) |
| `XRT_COMPOSITOR_DESIRED_MODE` | Monado | force a display mode index (e.g. the 72 Hz one) |
| `XRT_COMPOSITOR_SCALE_PERCENTAGE` | Monado | render scale; `serve` defaults it to 100 |
| `XRT_NO_STDIN=1` | Monado | required when monado-service has no terminal (else `epoll_ctl(stdin)` fails) |
| `PICO_DP_CONNECTOR` | `pico-vr.sh` | connector to wait for (default: the connected DP connector whose EDID says Pico) |
| `PICO_MONADO_DIR` | scripts | build root (default `~/.cache/pico-monado`) |
| `PICO_MONADO_BUILD` | `pico-vr.sh`, `xr-launch.sh` | run any other Monado build directory instead |
| `XR_LAUNCH_LOG=1` | `xr-launch.sh` | enable Proton's OpenXR trace (hundreds of MB per session) |

## Controllers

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

## Verification and porting notes

Verified: builds warning-free (each commit on its own too); clang-tidy with Monado's config and the
`bugprone-*` checks clean; clang-format 19 (CI's version), codespell with Monado's word list,
`cmake-format --check` and `reuse lint` clean. The optics were byte-identical to the v25.1.0
driver: a harness ran both drivers' `pico_setup_*` and `compute_distortion` for three IPD zones x
two eyes x 81 sample points with one unit's calibration, and the outputs matched exactly. The
later rewrite of the zone constants in millimetres (2026-12-22) moved
the lens axes by float rounding only (under 1e-5 px), in both drivers. Headset: the HMD in daily
use since 2026-12-22; controllers tested 2026-12-23 (above).

What the port changed against the v25.1.0 driver: discovery through the prober instead of a `/sys`
scan; only `PICO_LOG` left (always prediction, gyro, 2-sample velocity, calibration, headset IPD
or 63.4 mm; the old UV-space and panotools models and every experiment knob gone); the device
clock read as the full uint64 BE at bytes 55..62, no wrap logic; no radial corner clamp (see
"Panel corners"); `u_device_populate_function_pointers`, `XRT_TRACKING_TYPE_OTHER`, serial from
USB.

API drift since v25.1.0 (1342 commits) that the port had to handle: `os_hid` moved to `a/hid`
(`hid/h_hid.h`, 2026-11); `u_builders` moved to `t/helpers` (2026-03); compositor shaders moved to
`src/xrt/auxiliary/render/shaders/` (2026-06); `xrt_device` changes (`is_form_factor_supported`
returns `xrt_result_t`, `get_presence` removed in favour of an input, `xrt_binding_profile`
removed, a unique ID field, `notify_chirality`); `m_relation_history`, `u_distortion_mesh`,
`xrt_prober` and `target_builder_interface.h` changed too.

Panel corners (checked 2026-12-22): in both v25.1.0 and `main`, all four final distortion passes
(`crc_`/`crg_distortion_after_squash` and `_fast_path` in `comp_render_cs.c` /
`comp_render_gfx.c`) sample with `clamp_to_border_black`, and the vertex shader's `transform_uv`
puts the UVs in full-texture space, so a corner UV outside [0, 1] is black without any patch. The
compute path is the default on Linux. The driver needs no compositor change (the `mesh.frag` patch
the v25.1.0 graft carried was inert). Caveat: a UV outside the view's sub-rectangle but inside the
texture (app swapchains with both eyes in one image) samples the neighbouring texels; a visibility
mask would fix that and save GPU time (`docs/open-questions.md`).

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
