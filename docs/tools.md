# Tools and data

## Daily use (`tools/`)

| tool | what it does | root? |
|------|--------------|-------|
| `pico-vr.sh` | `check` / `build` / `run` / `serve` / `pose` / `stop` (see `linux-setup.md`). `build` needs Nix and builds Monado `main` with `monado/patches/` (`PICO_MONADO=legacy`: 25.1.0 with `monado/pico/`); `serve`/`run` stop and restore a running WiVRn user service; `run` takes `hello_xr` from the same nixpkgs as the build (an older one fails with "GLIBC_2.xx not found"). | no |
| `xr-launch.sh` | Steam launch wrapper: points the game at the Pico Monado build whose service is running (main or legacy) or at WiVRn, shares the IPC socket with pressure-vessel, works around Proton's winewayland OpenXR bug | no |
| `pico-pose-monitor.py` | live HMD pose line; runs alongside the driver (every hidraw reader gets every report) | no |
| `pico-controllers.py` | prints a line per controller input change (decoded bytes 49..54, tracking/asleep); `--buzz left/right` sends a vibration, `-r` records raw reports, `--replay` decodes a recording; runs alongside the driver with `--no-wake` | no |
| `pico-controller-test.py` | guided controller tests with a countdown and a vibration cue per step, raw recording plus step markers: `motion` (pose frame, gyro, rest), `buttons`, `haptics` (numbered pulses) | no |
| `pico-dp-probe.sh` | DPCD and DSC caps over AUX, the raw EDID over I2C-over-AUX, amdgpu's debugfs DSC state; saves to `captures/` | yes |
| `pico-edid-live.sh` | load or reset a debugfs EDID override and force re-detection (amdgpu `trigger_hotplug`, else `status` detect) | yes |
| `make-pico-edid.py` | build the dual-mode (90 + 72 Hz) EDID with the HMD block from two raw EDIDs | no |
| `pico-refresh.py` | send Pico Link's `ddrrH` / `ddrrZ` (72 / 90 Hz) command and watch the DP status; **untested** on Linux | no |
| `make-lens-test-scene.py` | Blender scene of straight grid lines, for judging distortion by eye | no |

The root tools find the headset's connector by its EDID (or take it as an argument).

## Monado (`monado/`)

`patches/` is the driver as four `git am` patches for Monado `main` at the commit in `patches/BASE`
(the default build). `pico/` is the older version for Monado 25.1.0, with
experiment switches; `apply-to-monado.py` grafts it into a 25.1.0 tree. See `monado-driver.md`.

## NixOS (`nix/pico-edid.nix`)

Installs the EDID override (`hardware.firmware` + `drm.edid_firmware`) and a `check-pico-edid`
command (see `display.md`).

## Reverse-engineering helpers (`re/tools/`)

See [`re/tools/README.md`](../re/tools/README.md).

## Data

| path | content |
|------|---------|
| `edid/pico-original-72hz-2026-08.bin` | the headset's EDID in August 2026 (72 Hz only) |
| `edid/pico-hmd-90-72-original.bin` | the December EDID (90 Hz) with the 72 Hz timing added: the `pico-original.bin` for the Nix module |
| `edid/pico-hmd-90-72.bin` | the finished override (plus the CTA block with the HMD VSDB) |
| `captures/pass-a-nolink.pcap`, `pass-b-link.pcap` | Windows USB captures (USBPcap), idle |
| `captures/pass-b-connect.pcap` | Pico Connect connecting (serial number overwritten) |
| `captures/pass-c-steamvr.pcap` | a SteamVR session with Pico's driver, including the wake writes (serial number overwritten) |
| `captures/linux-hidraw-20261222-live.bin` | 5 s raw hidraw dump on Linux (64-byte records), small head motions |
| `captures/dp-probe-{72,90}-*.{txt,edid.bin}` | `pico-dp-probe.sh` output at 72 and 90 Hz |

None of the EDIDs contains a serial number.
