# Pico Neo 3 Link: optics, distortion and stereo geometry

Everything here is implemented in `monado/pico/pico_hmd.c` and was **confirmed in the headset on
2026-12-22** at the middle IPD zone (headset IPD 63.8 mm), in Assetto Corsa at 72 and 90 Hz:
"basically perfect: no doubling, no warping, better aberration". The narrow and wide zones use the
same code path with different constants and have **not** been tried in the headset yet.

## Sources

| source | what it gave |
|--------|--------------|
| `/system/etc/pxrconfig/config/SDK_Lens_ConfigFile.txt` on the headset (via adb) | polynomial coefficients, `metersPerTanAngleAtCenter`, chromatic terms, frustum |
| `.../config/SDK_Display_ConfigFile.txt` | panel physical size, resolution, dpi, `screenGap` |
| `logcat` (`PxrCompositor`) while moving the IPD slider | lens separation per IPD stop, `xrOpticalOffset` |
| Pico's Windows DP driver `driver_pico.dll` (decompiled) | the exact formulation: polynomial use, chromatic form, lens-axis shift per IPD zone, per-eye calibration, eye viewports, projection |
| HID heartbeat (`docs/hid-protocol.md`) | this unit's per-eye calibration offsets |

Only the **base** config set applies to this headset: `ro.product.name` is `A7H10`
(`dumpsys pxrhmdservice` says `productName FalconCV3`), while the only product-rule file shipped,
`SDK_Product_Distortion_MatchConfigFile-A7L.txt`, matches `product_name == "A7L"` (another product;
its coefficients and `lensSeparation = 0.063` do not apply). `libpxrhmdservice.so` picks the set at
runtime from serial number and lens revision ("3K device with old lens. Use cv lens distortion
parameters"); `FalconCV3` lines up with the cv branch. Pico's Windows driver uses the same base
coefficients, which settles it.

## Panel geometry

| quantity | value |
|----------|-------|
| native resolution | 3664 x 1920 (landscape), 1832 x 1920 per eye |
| physical size, both eyes | 0.1203624 x 0.06307 m (`physicalWidth/Height`) |
| per eye | **0.0601812 x 0.06307 m** (= 1832 / 773 dpi x 1920 / 773 dpi) |
| `screenGap` | 0.0032176 m |
| `metersPerTanAngleAtCenter` (MPTA) | **0.040326** |
| `lensSeparation` (config) | 0.060182 m = per-eye width, i.e. the middle IPD stop |
| config frustum | ±0.05543847 at near 0.0508 → tan 1.0913 → 95° square (superseded by the derivation below) |
| `warpMesh` | 50 x 50 |

Per-eye panel half-extent in tan-angle: x 0.0601812/2/0.040326 = **0.7462**, y 0.06307/2/0.040326 =
**0.7820**; the corner is at 1.081.

## Rotation and eye layout

The DP surface is 1920 x 3664 portrait with the eyes stacked. Each eye renders **1832 wide x 1920
tall**, viewport **1920 x 1832** on its strip, `rot = u_device_rotation_left` (same arrangement as
Monado's HDK driver). Wrong rotation presents as "pitch and yaw are swapped" (head tilt moves the
view sideways) — easy to mistake for a pose bug; it is not.

**Left eye = bottom strip (y = 1832), right eye = top strip (y = 0).** Two independent proofs:

1. Pico's driver logs `HmdDeviceDriver::GetEyeOutputViewport: eye=0 x=0 y=1832 w=1920 h=1832` and
   `eye=1 ... y=0` (SteamVR `vrserver.txt`, 2026-08-14). It swaps this for SteamVR versions older
   than one read from `lastVersionNotice`, so the log alone is not conclusive.
2. Monado's maths: `u_device_rotation_left` = `{{0,-1},{1,0}}` and `mesh.vert` does
   `pos = rot * in_pos` = `(y, -x)`, so an eye's right edge lands at the top of its strip and the
   eye's top at the panel's left. The image is upright and a panel cannot mirror, so the bottom strip
   is physically on the left, and only left-eye-bottom puts both nasal edges at the panel middle.

With the eyes swapped (the first driver version had left on top), distant objects still fuse but
anything near cannot: in a car, the pillars, mirrors and dashboard (all in the periphery) showed
**double images**. Fixing the IPD/lens model alone did not help; swapping the strips did.
`PICO_EYES_LEFT_TOP=1` restores the wrong layout for comparison.

## Distortion model

**Even-power polynomial in panel tan-angle:**

```
t      = tan-angle of a panel point, measured from that eye's lens axis
f(t)   = sum_{i=0..10} K_i * t^(2i)
K      = 1.0, 0.346444, 0.548571, 0.012183, 0.321964, 0.808450,
         1.781837, 0.000025, 0.725699, 0.739226, 0.752608
texture tan-angle = t * f(t)          (the panel point shows this undistorted direction)
```

Panel → tan-angle uses MPTA and the physical per-eye size: `t_x = (u − 0.5) · 0.0601812 / 0.040326
+ bx`, `t_y = (v − 0.5) · 0.06307 / 0.040326 + by` (u, v in eye UV; bx, by = lens-axis offset, below).
At the panel edge: t = 0.746, f = 1.505, texture tan = 1.123.

This is exactly Pico's `ComputeDistortion`: `f(r²) = 1 + 0.346444 r² + ... +
0.752608 r²⁰` with r the panel tan radius, then `texture = 0.5 + 0.5 · tan · f · c / 1.07`, with a
symmetric **±1.07** projection from `GetProjectionRaw` (93.9° square).

Our driver differs in one deliberate way: instead of a fixed ±1.07 frustum, the **render FOV is
derived from the panel edges through the same mapping**, so the texture edge lands exactly on the
panel edge in both axes (no fit factor). Centred, that gives **96.6° x 104.6°**; with the lens-axis
offsets each side is derived from its own panel edge, so each eye's frustum is asymmetric (table
below). Pico's ±1.07 slightly under-covers the panel horizontally (edge needs 1.123). Both are
self-consistent.

**Valid range:** the polynomial diverges beyond tan ≈ 0.9 (factor 7 at 1.0, 18 at the corner).
The round Fresnel cannot show the panel corners anyway (the Android SDK masks them with
`stencilMeshRadius`). The driver evaluates f at `min(t, 0.9)` and lets corner samples fall outside
the texture, where Monado's distortion pass samples **black** (its sampler is border-black; see
"Panel corners" in `docs/monado-driver.md`). The `mesh.frag` patch in `monado/apply-to-monado.py`
turned out to be inert: the default compute path never runs `mesh.frag`.

## Chromatic aberration

Per-channel scale on the tan-angle, with t the panel tan radius (Pico's form, all six config values):

```
red  = 1 + ca0 + ca4·t + ca1·t² = 0.997106 − 0.007586 t − 0.007057 t²
green = 1
blue = 1 + ca2 + ca5·t + ca3·t² = 1.006197 + 0.01529 t  + 0.01459 t²
ca = (−0.002894, −0.007057, 0.006197, 0.01459, −0.007586, 0.01529)
```

The constant term means red/blue are scaled even near the axis — but a scale of the tan-angle is
still zero displacement on the axis itself. An earlier guess (`1 + ca0 t² + ca1 t⁴`, ca4/ca5 unused)
was about three times too weak at the panel edge (≈1° of uncorrected colour split).

## IPD, lens zones and per-eye calibration

The Neo 3 has a 3-detent IPD slider that moves the lenses. Inputs:

- **Headset IPD**: HMD report byte 63, `(b + 578) / 10000` m (continuous, e.g. 63.8, 69.8 mm).
  adb `getprop sys.pxr.ipd.distance.value` gives the same sensor (63.204 at the 63.4 detent).
- **Per-eye calibration**: 12 floats from the HID heartbeat (mm; zones × Lx, Ly, Rx, Ry).

Pico's PC driver (and ours) picks a **zone** from the IPD: **≤ 0.060 m narrow, ≥ 0.065 m wide
(Pico: > 0.065), else middle**. Each zone has a fixed lens-axis shift plus that zone's four
calibration values:

```
shift   = +2.5 mm (narrow), 0 (middle), −3.0 mm (wide)       [per eye, + = towards the nose]
fx_L    = (Lx − shift) / 60.1812          fx_R = (Rx + shift) / 60.1812    [mm / eye width, mm]
fy_eye  = Oy_eye / 63.07                                                     [mm / eye height, mm]
bx_eye  = 2·G·K·fx_eye                     by_eye = 2·G·K·fy_eye           [panel tan-angle]
G       = 0.969858                          (Pico's factor; physical meaning unknown)
K       = 960 px · (0.1203624 m / 3664 px) / 0.040326 = 0.782027
          = half the eye's height in tan-angle units          (2·G·K = 1.516909)
```

Pico's driver stores the shifts as fractions of the eye width, 0.0415412 and −0.0498495: exactly
2.5 mm and 3.0 mm over 60.1812 mm (bit for bit as float32). On the panel, 2.5 mm becomes 2.54 mm
and 3.0 mm becomes 3.05 mm (the factor 2·G·K·MPTA / 60.1812 mm). Pico picks wide for IPD > 0.065 m,
ours for ≥ 0.065 m (differs only at exactly 65.0 mm, which no detent produces). The driver wrote
these with the DLL's float digits until 2026-12-22; the millimetre form moved the lens axes by float
rounding only (under 1e-5 px).

(Pico's viewport (u, v) is our eye space (v, 1 − u) because of the rotation.) bx, by shift where
the lens axis sits relative to the half-panel centre; the distortion is evaluated around it and
each frustum side is derived from its own panel edge. Results for this unit:

| zone | lens axis left eye (mm, +x nasal, +y down) | right eye | of which fixed shift | FOV left eye (temple + nasal × up + down) | right eye |
|------|------|------|------|------|------|
| narrow | +2.65, +0.21 | +2.59, +0.40 | 2.54 mm nasal | 56.1 + 42.2 × 52.9 + 51.7° | 42.3 + 55.9 × 53.5 + 51.2° |
| middle | −0.14, +0.17 | −0.13, +0.30 | 0 | 48.0 + 48.7 × 52.8 + 51.8° | 48.7 + 48.0 × 53.2 + 51.4° |
| wide | −3.41, +0.01 | −3.29, +0.31 | 3.05 mm temporal | 40.6 + 58.7 × 52.4 + 52.3° | 58.3 + 40.9 × 53.2 + 51.4° |

(For the right eye the first number is the nasal side; columns as the driver logs them.)

The zone is chosen once at startup (moving the slider needs a restart of `serve`); the **render eye
separation** follows byte 63 live. Lens-model IPD precedence in the driver: `PICO_IPD_MM` (forced)
> headset byte 63 > `PICO_IPD_FALLBACK_MM` (adb, exported by `pico-vr.sh`) > 63.4 mm.

### Eye poses

Eye-to-head = ±IPD/2 on x with the **headset's** IPD (Pico's SteamVR log: ±0.0349 = half of 69.8 mm
on a wide-slider day). Pico also sets **z = +0.038 m** (eyes 38 mm behind the tracked point); where
that comes from was not found (probably a SteamVR property) and it is **not replicated** — so far
nothing looks wrong without it.

### What the Android compositor says (for cross-checking)

`logcat` (`PxrCompositor`) on every slider change logs `hard ipd notify msg.hardipd.ipd = X` and
`Distortion_used: lensSeparation Y`, giving **lensSeparation = IPD − screenGap**:

| hard IPD (detent) | lensSeparation | `xrOpticalOffset` (Lx, Ly, Rx, Ry) |
|-------------------|----------------|------------------------------------|
| 0.057400 | 0.054182 | 0.236750, 0.314506, −0.352415, 0.010906 |
| 0.063400 | 0.060182 | 0.070001, 0.307870, −0.081892, 0.179821 |
| 0.069400 | 0.066182 | −0.084748, 0.411019, 0.148050, 0.212145 |

The y values are the heartbeat's y values negated and mirrored (left↔right, narrow↔wide); the x
values differ by 0.04–0.06 mm at two stops. Whether the PC driver or the Android compositor has the
zone order "right" is unresolved. Our driver copies the PC driver. Note the Android lens separation
at the outer detents (±3 mm per eye) is close to the PC driver's zone shift (2.54 / 3.05 mm).

## Dead ends (so nobody repeats them)

- Evaluating the polynomial in eye-UV units (r = 0.5 at the edge) with plain powers and a corner
  "fit" factor: looked plausible, never right. The units were the problem; in tan-angle the even
  form needs no fit. `PICO_DIST_LEGACY=1` and the `PICO_DIST_*` knobs still select those variants.
- Solving the polynomial backwards (`PICO_DIST_SOLVE`): wrong direction, the forward mapping is
  correct.
- The A7L rule file's coefficients and `lensSeparation 0.063`: a different product.
- The 101° FOV from `RVRPlugin.ini`: Pico Link's streaming config, not the optics.
- `libpxrhmdservice.so` is stripped; the decisive clue there was a log format string (`Override
  LensParameters: ... distortionCoefficients=[20 values] chromaticAberration=[4] ...`), but the
  final formulation came from the Windows DP driver.
