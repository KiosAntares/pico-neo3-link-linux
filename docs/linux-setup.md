# Using a Pico Neo 3 Link on Linux over DisplayPort (current recipe)

Tested on one machine: NixOS, AMD RX 9070 XT, Hyprland 0.56, Steam + Proton. Machine-specific
details (such as the connector name `DP-3`) are marked as such.

## What you get

- Native DisplayPort image, 1832 x 1920 per eye, **72 Hz** (any GPU) or **90 Hz** (GPU with DSC).
- 6-DoF head tracking from the headset's own inside-out tracking, over USB, with pose prediction.
- Pico's own lens distortion, chromatic correction and per-unit lens calibration.
- **Controllers** (default build only, since 2026-12-23): poses, buttons, trigger, grip, stick and
  vibration, as the Pico Neo 3 controller profile; apps that only know Oculus Touch or the simple
  controller get them mapped. Tested with `hello_xr`, Beat Saber (OpenXR) and Derail Valley
  (OpenVR through xrizer). The legacy build (`PICO_MONADO=legacy`) is HMD only.
- Compared with streaming over Wi-Fi (WiVRn): much sharper, and 72 Hz over DP felt about as
  comfortable as 120 Hz over Wi-Fi — latency matters more than refresh rate.

## Requirements

- A GPU with a DisplayPort output (or a USB-C port with DP alt-mode) and Vulkan direct-mode support
  through DRM leasing. Tested: AMD RDNA4 with RADV. **90 Hz needs DSC** (most GPUs since ~2019).
- A Wayland compositor that supports DRM leasing (`wp_drm_lease_device_v1`). Tested: Hyprland 0.56.
- Kernel with the headset marked `non_desktop` (EDID override below, or a future kernel quirk).
- Monado with this driver (`docs/monado-driver.md`).
- The headset in "Link" / DisplayPort mode with the Link cable.
- Optional: a second USB-C cable to the headset's other port for adb (IPD fallback, debugging).

## 1. Mark the headset as a VR display (EDID override)

NixOS: copy `nix/pico-edid.nix` next to `configuration.nix` and import it, with the headset's raw
256-byte EDID beside it as `pico-original.bin`; for both 72 and 90 Hz use
`edid/pico-hmd-90-72-original.bin` as `pico-original.bin`. It adds `hardware.firmware` with the
patched EDID and `boot.kernelParams = [ "drm.edid_firmware=DP-3:edid/pico-hmd.bin" ]`. Adjust the
connector name (`DP-3` on the tested machine).

Other distros: copy `edid/pico-hmd-90-72.bin` (already patched, 384 bytes) to
`/usr/lib/firmware/edid/pico-hmd.bin` and add `drm.edid_firmware=<connector>:edid/pico-hmd.bin` to
the kernel command line. `tools/pico-vr.sh check` names the connector (it finds the headset by its
EDID, e.g. `DisplayPort connected: DP-3`). If the initramfs loads the GPU driver (early KMS), the
file must be in it too; then reboot:

- mkinitcpio (Arch): `FILES=(/usr/lib/firmware/edid/pico-hmd.bin)` in `/etc/mkinitcpio.conf`, then
  `mkinitcpio -P`;
- dracut (Fedora, openSUSE): `install_items+=" /usr/lib/firmware/edid/pico-hmd.bin "` in
  `/etc/dracut.conf.d/pico-edid.conf`, then `dracut --regenerate-all -f`;
- initramfs-tools (Debian, Ubuntu): a hook in `/etc/initramfs-tools/hooks/` that runs
  `copy_file firmware /usr/lib/firmware/edid/pico-hmd.bin`, then `update-initramfs -u`.

Only the NixOS route has been tested; the others follow each tool's documentation.

Check: `drm_info | grep -A8 'Model: Pico' | grep non-desktop` shows `= 1` (the property is not in
sysfs; on NixOS the module also installs `check-pico-edid`), and the compositor no longer shows the
headset as a monitor.

Without rebooting (testing): `sudo tools/pico-edid-live.sh load edid/pico-hmd-90-72.bin [connector]`
(debugfs, until reboot or `... reset`).

Note: the EDIDs in `edid/` were read from one unit (they contain no serial number). Other units are
probably identical; if yours differs, read it with `sudo tools/pico-dp-probe.sh` and patch it with
`tools/make-pico-edid.py` or the module's script.

## 2. USB access to the tracking pipe

The driver opens `/dev/hidrawN` of `2d40:0016` read-write as the user. If it is not already
accessible, add a udev rule:

```
# /etc/udev/rules.d/70-pico-neo3-link.rules
SUBSYSTEM=="hidraw", ATTRS{idVendor}=="2d40", ATTRS{idProduct}=="0016", TAG+="uaccess"
```

Then `sudo udevadm control --reload && sudo udevadm trigger` (or replug the headset). Untested as
such: the development machine has a blanket hidraw rule.

## 3. Build Monado with the driver

`tools/pico-vr.sh build` (Nix-based): clones Monado `main` (blobless) into
`~/.cache/pico-monado/monado-main`, applies the driver as git commits on branch `pico-neo3` at the
commit in `monado/patches/BASE`, and builds in a dev shell.

On another distro, install Monado's build dependencies (listed under "Getting Started" in its
README) **plus the Wayland, wayland-protocols and libdrm development packages**, which Monado calls
optional but needs to lease the headset from a Wayland compositor. Then build by hand in the same
place, so that `check`, `serve` and `xr-launch.sh` find the build (or build elsewhere and set
`PICO_MONADO_BUILD` to the build directory):

```
git clone https://gitlab.freedesktop.org/monado/monado.git ~/.cache/pico-monado/monado-main
cd ~/.cache/pico-monado/monado-main
git checkout -b pico-neo3 $(cat /path/to/repo/monado/patches/BASE)
git am /path/to/repo/monado/patches/*.patch     # needs git user.name and user.email set
cmake -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo && cmake --build build -j
```

The configure summary must show `DRIVER_PICO: ON` and, on Wayland, `WAYLAND_DIRECT: ON`.

The older driver for Monado 25.1.0 is still there: `PICO_MONADO=legacy tools/pico-vr.sh build`
(fetches `nixpkgs#monado.src` and grafts `monado/pico/` in with `monado/apply-to-monado.py`), and
`PICO_MONADO=legacy` with `serve`/`run` to use it. `tools/pico-vr.sh check` lists every
precondition with ok/FAIL.

## 4. Run

```
tools/pico-vr.sh serve        # runtime up, waits for apps; Ctrl-C stops it
tools/pico-vr.sh run          # same plus hello_xr and a live pose readout (smoke test)
tools/pico-vr.sh pose         # pose readout only, no Monado
tools/pico-vr.sh stop         # kill a stray monado-service, restore WiVRn
```

`serve`/`run` stop the WiVRn user service if it is running (both use Monado's IPC socket) and
restore it on exit; wait for the DP link to be stable before starting Monado; retry if Monado
still finds no connector. The scripts find the headset's connector by its EDID; set
`PICO_DP_CONNECTOR` to override. Logs: `~/.cache/pico-monado/logs/`.

Apps: point OpenXR at the build — `XR_RUNTIME_JSON=~/.cache/pico-monado/monado-main/build/openxr_monado-dev.json`
(`monado/build/` for the legacy one).

## 5. Steam / Proton games

Launch options: `/path/to/tools/xr-launch.sh %command%`. It detects whether the Pico Monado or
WiVRn is running and sets:
- `XR_RUNTIME_JSON` to the build whose `monado-service` is running (main or legacy);
- `PRESSURE_VESSEL_FILESYSTEMS_RW` so the game's container can reach Monado's IPC socket;
- **unsets `PROTON_ENABLE_WAYLAND`** when a headset is present: Proton 11's winewayland never
  advertises `VK_WINE_openxr_device_extensions`, so D3D12 games die at startup with a real headset;
- optionally `XR_LAUNCH_LOG=1` → `PROTON_LOG=+openxr` (very large logs).

Verified with Assetto Corsa (CSP in OpenXR mode, Content Manager) at 72 and 90 Hz. Proton's own
probes (xrizer, `wineopenxr`) see `Head: 'Pico Neo 3 Link'`.

## 6. 90 Hz

If the headset's EDID advertises 90 Hz (on this unit it does, since Windows Pico Link was set to
90), use the dual-mode override; Monado picks 90 Hz itself and the GPU driver enables DSC (verify
with `sudo tools/pico-dp-probe.sh DP-3 90`: `dsc_clock_en 1`). If the headset only advertises 72
Hz, `tools/pico-refresh.py 90` sends Pico Link's "ddrrZ" command (untested on Linux). Force 72 Hz
with `XRT_COMPOSITOR_DESIRED_MODE`.

## Troubleshooting

| symptom | cause / fix |
|---------|-------------|
| Monado opens a desktop window instead of the headset; log `Found no connectors available for direct mode` | started while the DP link was still flapping (headset booting); `serve` waits and retries; otherwise wait ~30 s |
| headset shows the desktop / compositor lists it as a monitor | `non-desktop` not set: EDID override not applied (check with `drm_info`, step 1) |
| `XRT_ERROR_IPC_SERVICE_ALREADY_RUNNING` | previous monado-service still exiting (it is slow on SIGTERM) or WiVRn running; `pico-vr.sh stop` |
| `epoll_ctl(stdin) failed` | run monado-service with `XRT_NO_STDIN=1` |
| no head tracking, `no HMD report within 2.5 s` | headset asleep / not in DP mode (only the 1 Hz heartbeat arrives); wake it and restart |
| double images on near objects | eyes swapped (`PICO_EYES_LEFT_TOP` set?) |
| game dies at start with a headset connected (Proton) | `PROTON_ENABLE_WAYLAND` — use `xr-launch.sh` |
| `monado-service` fails to start after a `nix-collect-garbage` | build lost its libraries; `pico-vr.sh build` (uses a GC-rooted dev shell now) |
| `vkRegisterDisplayEventEXT: VK_ERROR_OUT_OF_HOST_MEMORY` | harmless |
| black headset at 90 Hz | headset only accepts 72 → `XRT_COMPOSITOR_DESIRED_MODE`, or send `pico-refresh.py 90` |
