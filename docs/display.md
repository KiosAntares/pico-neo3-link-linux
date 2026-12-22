# Pico Neo 3 Link: the DisplayPort side

State on 2026-12-22. Tested on an AMD RX 9070 XT (RADV / amdgpu, kernel 7.3 CachyOS), Hyprland
0.56, Monado 25.1.0 + this driver. Connector names (`DP-3`), AUX (`drm_dp_aux2`) and I2C (`i2c-11`)
numbers are from that machine.

## Summary

- The headset is a **plain DisplayPort sink**. No handshake, no Pico software, no firmware gate:
  plug it in, put it in "Link"/DP mode, and the GPU sees a 1920x3664 display.
- It is not marked as a VR display, so compositors treat it as a desktop monitor. An **EDID
  override** (or a kernel quirk) that marks it `non_desktop` makes it available for **DRM lease**,
  which is how Monado drives it directly.
- **72 Hz** works on any GPU. **90 Hz** needs **DSC** (Display Stream Compression); amdgpu enables it
  automatically. Both verified in the headset.

## Panel and surface

- DP surface **1920 x 3664, portrait**: two **1920 x 1832 strips** stacked vertically, one per eye.
- The panels are physically mounted rotated by 90°: natively 3664 x 1920 landscape (1832 x 1920 per
  eye). Each eye is rendered 1832 wide x 1920 tall and rotated onto its strip.
- **Left eye = bottom strip** (y = 1832..3663), right eye = top strip. See `docs/optics.md` for
  the proof and for what goes wrong otherwise (double images).

## EDID

What the headset sends (read raw over I2C-over-AUX by `tools/pico-dp-probe.sh`):

- Base block: manufacturer **`PIR`**, product code **8**, monitor name descriptor "Pico Neo3 Pr"
  (truncated; an unspecified-text descriptor says "Pico Neo3 Pro" — the Link reports itself as a
  Neo 3 Pro), week 20 / 2021, **no serial number**. One extension block.
- Extension: **DisplayID 1.2**, holding the only detailed timing as a **DisplayID type I timing**.
- **No CTA-861 block**, so no Microsoft HMD VSDB, so the kernel's `non_desktop` property stays 0.

The timing it advertises changed between August and December:

| | 2026-08-14 capture | 2026-12-22 capture |
|---|---|---|
| refresh | **72.000 Hz** | **90.044 Hz** |
| pixel clock | 566.01 MHz | 723.74 MHz |
| H active / front / sync / back / total | 1920 / 60 / 4 / 40 / 2024 | 1920 / 60 / 4 / 56 / 2040 |
| V active / front / sync / back / total | 3664 / 160 / 2 / 58 / 3884 | 3664 / 100 / 2 / 174 / 3940 |

Most likely the 90 Hz setting chosen in Windows Pico Link (`assistant.ini` `dprefreshrate=90`,
saved 2026-08-15) persisted in the headset: Pico Link sends `ddrrZ` / `ddrrH` over HID
(`docs/hid-protocol.md`), and the headset re-presents its EDID accordingly. It still displays a
72 Hz signal perfectly while advertising only 90 Hz.

Neither timing fits a CTA-861 detailed timing descriptor (the vertical front porch field is 6 bits,
max 63 lines; these need 160 and 100), which is why both live in the DisplayID block.

### Marking it non-desktop

The kernel (`drm_edid.c`) sets `non_desktop` from either an EDID quirk-table entry
(`EDID_QUIRK_NON_DESKTOP`), a **Microsoft VSDB with version ≥ 1 in a CTA block**, or a DisplayID
**2.0** "head-mounted" primary use case. The Pico has none of these.

The override used here appends a second extension block (`nix/pico-edid.nix`, `tools/make-pico-edid.py`):

```
CTA-861 block: 02 03 1A 00 | 75 5C 12 CA 01 00 <16 zero bytes> | zero padding | checksum
               tag rev dtd-offset   VSDB: tag 3 (vendor), length 21, OUI 5C-12-CA (Microsoft),
                                         version 1 = HMD, primary use case 0, container ID 0
base block:    byte 126 (extension count) 1 -> 2, byte 127 checksum recomputed
```

With it, the connector's `non-desktop` property reads 1 (`drm_info`), Hyprland logs `Not configuring
non-desktop output` and offers DP-3 through `wp_drm_lease_device_v1`, and Monado leases it.

The cleaner fix is a kernel quirk, so that no override is needed at all:
`EDID_QUIRK('P', 'I', 'R', 8, ...NON_DESKTOP)` in `drivers/gpu/drm/drm_edid.c`, like the WMR and
other headsets already in that table. A patch for that is planned.

### The dual-mode override (current)

`tools/make-pico-edid.py NEW OLD PREFIX` takes the headset's current (90 Hz) EDID, appends the
August 72 Hz timing as a second DisplayID type I timing (payload 20 → 40 bytes, DisplayID section
and block checksums recomputed), then adds the same CTA HMD block:

- `edid/pico-hmd-90-72-original.bin` (256 B): the `pico-original.bin` for
  `nix/pico-edid.nix`, which adds the CTA block at build time.
- `edid/pico-hmd-90-72.bin` (384 B): the finished override, for live loading.
- `edid/pico-original-72hz-2026-08.bin`: the August single-mode EDID, kept for reference.

`edid-decode` reports the same conformity complaints for these as for the original Pico EDID
(inherited, harmless). Running `nix/pico-edid.nix`'s patch step on `-original.bin` gives byte-for-byte
the 384-byte file (checked 2026-12-22).

### Loading an override

- **Boot-time** (the tested setup): kernel parameter
  `drm.edid_firmware=DP-3:edid/pico-hmd.bin` and the file at `/lib/firmware/edid/pico-hmd.bin`
  (on NixOS: `hardware.firmware` + `boot.kernelParams`, see `nix/pico-edid.nix`; the store copy is
  zstd-compressed, which the kernel handles). On other distros the file must also be in the
  initramfs if amdgpu loads from there.
- **Live, no reboot**: debugfs. `tools/pico-edid-live.sh load <file>` writes the bytes to
  `/sys/kernel/debug/dri/<minor>/DP-3/edid_override` in **one** `write()`, which takes precedence
  over `drm.edid_firmware`. `reset` writes exactly the 5 bytes `reset`.
- **amdgpu gotcha:** the override is only read on a real detection. Writing `detect` to
  `/sys/class/drm/card1-DP-3/status` re-used the cached sink and the EDID did not change. amdgpu's
  debugfs `trigger_hotplug` (write `1` next to `edid_override`) re-runs link detection and the EDID
  read; the script uses it and checks that the sysfs EDID actually changed. Unplugging the headset
  / leaving DP mode also works.
- Stop Monado first: re-detection is a hotplug as far as the lease is concerned.

## DisplayPort link and DSC

DPCD as read over native AUX (`/dev/drm_dp_aux2`, `captures/dp-probe-*.txt`):

| DPCD | value | meaning |
|------|-------|---------|
| 0x000 | `12 14 C4 81 ...` | DPCD rev 1.2 in the legacy block; max link rate 0x14 = **HBR2 (5.4 Gbps)**; **4 lanes**, enhanced framing, TPS3 |
| 0x00E | `84` | extended receiver caps present |
| 0x2200 | `14 14 C4 ...` | **DPCD rev 1.4**, same rate/lanes |
| 0x060 | `01` | **DSC supported** |
| 0x061 | `21` | DSC **1.2** (minor 2, major 1) |
| 0x063 | `14` | RC buffer 21 × 1 KB |
| 0x064 | `28` | slice counts per line: 4 and 8 |
| 0x067-0x068 | `80 00` | **max 8.0 bits per pixel** compressed |
| 0x069 | `17` | decoder colour formats: RGB, YCbCr 4:4:4, simple 4:2:2, native 4:2:0 |
| 0x06A | `0E` | 8, 10, 12 bpc |
| 0x06C | `08` | max slice width 8 × 320 = 2560 |
| 0x090 | `0F` | FEC capable |
| 0x400 | zeros | no sink IEEE OUI / device ID |

Bandwidth: HBR2 x 4 lanes = 4 × 5.4 × 0.8 (8b/10b) = **17.28 Gbps** of payload.

- 72 Hz at 8 bpc: 566.01 MHz × 24 bit = 13.58 Gbps → fits; link trains HBR2 x 4, DSC off.
- 90 Hz at 8 bpc: 723.74 × 24 = **17.37 Gbps → does not fit** by 0.5 %. Hence Pico's "DSC required".
- 90 Hz with DSC at 8 bpp: 5.79 Gbps.

What amdgpu did at 90 Hz (verified, `captures/dp-probe-90-*.txt`, debugfs `/sys/kernel/debug/dri/1/DP-3/`):
`dsc_clock_en 1`, `dsc_bits_per_pixel 128` (= 8.0 bpp in 1/16 units, the sink's maximum),
`dsc_slice_width 480` (4 slices per line), `dsc_slice_height 229` (16 slice rows),
`dsc_chunk_size 480`, and it **retrained the link down to HBR x 4** (`link_settings Current: 4 0xa`)
since that is enough once compressed. Nothing had to be configured. Oddity: DPCD `DSC_ENABLE`
(0x160) still read `00` during that probe; the picture is clearly decoded, so this is treated as a
read-back quirk.

Image quality at 90 Hz: fine text "pretty good, not perfect" — the 3:1 compression is
slightly visible on small text. 72 Hz is uncompressed. An untested alternative for 90 Hz without
DSC would be 6 bpc (18 bpp = 13.03 Gbps, fits HBR2), if the sink accepts it.

Probing tool: `sudo tools/pico-dp-probe.sh [connector] [label]` (read-only: AUX reads, an I2C EDID
read, amdgpu debugfs) saves `captures/dp-probe-<label>-<time>.{txt,edid.bin}`.

## How Monado uses it

- Monado's Wayland direct mode (`comp_window_direct_wayland`) gets the connector through the
  compositor's DRM lease and logs `connector DP-3 (Pico Technology Inc. Pico Neo3 Pr (DP-3))`.
- **Mode choice:** `choose_best_vk_mode_auto` picks the highest refresh rate among modes with the
  surface's size, so with the dual-mode EDID it takes 90.044 Hz on its own
  (`estimated_frame_period: 11.105681ms`). `XRT_COMPOSITOR_DESIRED_MODE=<index>` forces a mode
  (indices as Monado logs them). The compositor's frame interval follows the chosen mode; the
  driver's `nominal_frame_interval_ns` (72 Hz) is only an initial value.
- Harmless at startup: `vkRegisterDisplayEventEXT: VK_ERROR_OUT_OF_HOST_MEMORY (started too
  early?)` (pre-dates this driver).
- The compositor runs with `QUEUE_GLOBAL_PRIORITY_MEDIUM` and logs `Could not raise priority`:
  monado-service lacks `CAP_SYS_NICE` (on NixOS only the WiVRn unit gets it). It was not needed for
  a steady 90 Hz in Assetto Corsa; it is the next thing to try if frame pacing ever suffers under
  heavy GPU load.

### Start-up race

When the headset boots or enters DP mode, the DP link connects, drops and reconnects over up to
~30 s. Monado started inside that window logs `Found no connectors available for direct mode` and
silently falls back to a desktop window (`caps.currentExtent: 4294967295x4294967295`).
`tools/pico-vr.sh run|serve` therefore wait until the connector has read `connected` for 5 s
(found by its EDID, or `PICO_DP_CONNECTOR`), and `serve` retries up to three times.

### Compositor notes

- Hyprland 0.56.2: handles the hotplug (`[CDRMLeaseDeviceResource] Sending new connector DP-3`);
  `hyprctl monitors all` lists DP-3 as `disabled: true`, which is normal.
- Other compositors with DRM lease support (KDE, GNOME, Sway) should work the same way; untested.

## If the headset ever goes back to 72 Hz

E.g. after a factory reset or after Pico Link on Windows is set to 72: the headset's own EDID would
then list 72 Hz only, but the override still offers 90 Hz and Monado will pick it — expect a black
headset. Options: `tools/pico-refresh.py 90` (sends `ddrrZ`; untested on Linux), force the 72 Hz mode
with `XRT_COMPOSITOR_DESIRED_MODE`, or boot with the 72 Hz-only override.
