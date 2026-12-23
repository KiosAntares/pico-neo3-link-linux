# Pico Neo 3 Link on Linux

Native DisplayPort VR on Linux for the **Pico Neo 3 Link**: a [Monado](https://monado.freedesktop.org/)
driver, the tools around it, and documentation of the headset's USB protocol, display and optics,
worked out by reverse engineering.

No streaming, no Windows, no Pico software: the headset is driven directly over its DisplayPort
cable, like a PC VR headset.

## Status

Working and in daily use (Assetto Corsa through Steam/Proton, at 72 and 90 Hz). Controllers work
in the default build (tested in Beat Saber and Derail Valley).

| | |
|---|---|
| Image | native DisplayPort, 1832 × 1920 per eye; **72 Hz** on any GPU, **90 Hz** with DSC |
| Head tracking | 6-DoF from the headset's own inside-out tracking, 200–250 Hz over USB, device-clock timestamps, gyro-based prediction |
| Optics | Pico's lens model, chromatic correction and the per-unit factory calibration read from the headset |
| Controllers | poses, buttons, trigger, grip and stick as the Pico Neo 3 controller profile (apps that only know Oculus Touch or the simple controller get them mapped), and vibration; default build only |
| Guardian, audio | not yet |

Tested on one setup: AMD RX 9070 XT (RADV), Linux 7.3, Hyprland 0.56, NixOS, Monado 25.1.0. The
default build is now a port of the driver to Monado `main`, in daily testing.
Other GPUs and Wayland compositors with DRM lease support should work, but are untested. Reports
are welcome.

## Quick start

The full recipe, with troubleshooting, is in [docs/linux-setup.md](docs/linux-setup.md). In short:

1. **Mark the headset as a VR display.** Its EDID does not say it is a headset, so the desktop takes
   it as a monitor. Load the override `edid/pico-hmd-90-72.bin` with `drm.edid_firmware=` (NixOS:
   `nix/pico-edid.nix`).
2. **Give your user access** to the headset's HID node (`2d40:0016`) with a udev rule.
3. **Build Monado with the driver**: `tools/pico-vr.sh build` (uses Nix), or apply
   `monado/patches/*.patch` with `git am` onto Monado `main` at the commit in
   `monado/patches/BASE` and build Monado as usual.
4. **Run**: `tools/pico-vr.sh serve`, then start an OpenXR app against the build. For Steam games,
   set the launch options to `/path/to/tools/xr-launch.sh %command%`.

Put the headset in Link / DisplayPort mode with the Link cable. `tools/pico-vr.sh check` lists
every precondition with ok/FAIL.

## Documentation

| document | contents |
|----------|----------|
| [docs/linux-setup.md](docs/linux-setup.md) | setup: EDID override, udev, build, run, Steam/Proton, troubleshooting |
| [docs/hid-protocol.md](docs/hid-protocol.md) | the USB HID protocol: commands, vibration, pose reports, clock, gyro, IPD, calibration, controller input and pose, guardian stream |
| [docs/display.md](docs/display.md) | DisplayPort: EDID, non-desktop, 72/90 Hz, DPCD, DSC, live override, Monado mode selection |
| [docs/optics.md](docs/optics.md) | panel geometry, eye layout, distortion polynomial, chromatic aberration, IPD zones and per-eye calibration |
| [docs/tracking.md](docs/tracking.md) | pose frame, device-clock timestamps, prediction with the gyro, validation |
| [docs/monado-driver.md](docs/monado-driver.md) | driver structure, the two builds, environment variables, open items |
| [docs/tools.md](docs/tools.md) | every script and data file in this repo |
| [docs/open-questions.md](docs/open-questions.md) | what is not known yet and how to test it |

## Repository layout

```
monado/      the driver: patches/ (for Monado main, the default) and pico/ with
             apply-to-monado.py (the older version for Monado 25.1.0)
tools/       pico-vr.sh (build/check/run/serve), xr-launch.sh (Steam), EDID and DisplayPort tools
nix/         NixOS module for the EDID override
edid/        the headset's EDIDs and the override files
captures/    USB captures (Windows), a raw Linux HID dump, DisplayPort probes
re/tools/    reverse-engineering helper scripts (methods only)
docs/        the documentation above
```

## How this was made

The protocol, the display behaviour and the lens model were worked out by observing the device
(USB captures on Windows, raw HID on Linux, adb and logcat on the headset, its own configuration
files) and by decompiling Pico's Windows SteamVR driver, to make the headset work with Linux. The
driver is original code written from those facts. No Pico code, binaries or configuration files are
in this repository; the constants it uses are hardware parameters, cited in the docs.

**AI use.** This project was built with heavy use of an AI assistant (Anthropic's Claude, through
Claude Code): for the reverse engineering, the driver and the scripts, and for drafting these docs.
I tested everything on the hardware and decided what went in, and I am responsible for what is
here. Commits are authored by me alone; the AI is not credited as a co-author, but it was a
substantial part of the work.

## Scope

A toolset for people who own this headset: the driver as patches for Monado, the scripts that build
and run it, and the documentation. Nothing is being submitted upstream for now; a maintained Monado
fork may follow. The docs describe the protocol, the display and the lens model in plain text, so
they can serve other implementations too.

## Trademarks

Pico and Neo 3 are trademarks of their owners and are used here only to say which hardware this is
for. This project is not affiliated with or endorsed by Pico.

## Licence

- Code (`monado/`, `tools/`, `nix/`, `re/tools/`): [Boost Software License 1.0](LICENSE), the same
  licence as Monado.
- Documentation (`docs/`, this README): [CC BY 4.0](LICENSE-docs).
- Data (`edid/`, `captures/`): readings from the device, shared for interoperability work.
