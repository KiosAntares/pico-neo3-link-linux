# Reverse-engineering helpers

How the facts in `docs/` were obtained, and the scripts used. Nothing of Pico's (binaries,
decompiled code, configuration files) is in this repository: only the facts read from them, in the
docs.

## Sources

- **USB captures on Windows** with USBPcap (`USBPcapCMD.exe -d \\.\USBPcap2 -A -o out.pcap`;
  `-A` is required), while Pico Link / Pico Connect / SteamVR ran. Results in `captures/`.
- **Raw HID on Linux**: `/dev/hidrawN` reads, replaying the wake writes seen on Windows.
- **adb** on the headset's second USB port: the lens and display configuration under
  `/system/etc/pxrconfig/`, `getprop`, `dumpsys pxrhmdservice`, `logcat` (tag `PxrCompositor`
  logs the IPD and lens parameters on every slider move).
- **Pico's Windows SteamVR driver** (`driver_pico.dll`) and `Pico Link.exe`, decompiled with Ghidra
  for interoperability: the report dispatch, the field scaling, the controller input map, the
  distortion formulation and the refresh-rate command.
- SteamVR's `vrserver.txt` log, which has the Pico driver's own log lines (eye viewports, IPD).

## Scripts

| script | what it does |
|--------|--------------|
| `decompile.sh <binary>...` | Ghidra (from nixpkgs, headless) import + `DecompileAll.java` → `re/private/decompiled/<name>.c` (gitignored: decompiled code is never published) |
| `DecompileAll.java` | Ghidra post-script: every function's decompilation into one file |
| `peconst.py <pe> <va>...` | print the float/double at virtual addresses of a PE file (constants in `.rdata`) |
| `pcap62.py <pcap>` | decode the heartbeat calibration floats and the IPD byte from a USBPcap capture |
| `kin.py <pcap or raw dump>` | validate pose bytes 31..48 (velocity, acceleration, gyro) against derivatives of the pose; needs numpy |
| `simcheck.py [-k K] [--funcs F,...] <decompiled.c> <file.c>... [-- <control.c>...]` | token-sequence overlap of C files with a Ghidra decompilation, with unrelated files as controls: a screen for copied code (see below) |

USBPcap record layout: the payload starts at the pseudo-header length stored at record offset 0;
the endpoint is at +21.

## Copied-code check (2026-12-22)

The driver was written from the facts, not from Pico's code; this was checked against the
decompilation of `driver_pico.dll`:

- **Text and token order**: `simcheck.py` (identifiers and numbers blanked, so renaming cannot hide
  a copy) finds no more overlap with the relevant Pico functions than seven unrelated Monado drivers
  have: 0.4 % of 12-token runs for `pico_hmd.c`, against 0.1 to 0.8 % for the controls (Xreal Air,
  Rokid, PS VR2, Blubur S1, Pimax P2, Vive, PSVR).
- **Structure**, read side by side: Pico's driver selects the zone and calibration per sample
  inside its distortion callback and uses a fixed symmetric projection; this driver computes the
  lens axes and an asymmetric frustum once per eye at startup and clamps the polynomial. Report
  parsing, clock mapping and prediction are of a different design altogether.
- **What did come from the DLL**: facts and formulas, listed in `docs/optics.md` and
  `docs/hid-protocol.md` (zone thresholds and shifts, the factor G, the calibration formula, the
  heartbeat layout, the IPD formula, the eye viewports).
