# Open questions and next experiments

Ordered roughly by value. Each item says what is known, what to try, and how to tell.

## Controllers

Answered 2026-12-23 (details in `docs/hid-protocol.md`): input is in bytes 49..54 and follows
Pico's map (plus a grip-click bit, minus the touch bits); `0x22` = left, `0x42` = right; the
vibration command is known and works; the raw pose is aim-like and Pico's render model gives the
grip and aim offsets. Still open:

1. **Driver support**: done on 2026-12-23 (`docs/monado-driver.md`, tested with
   `hello_xr`), then in games: a full Beat Saber session (native OpenXR through Proton) and a
   short Derail Valley test (OpenVR through xrizer and Proton) worked, with vibration on hits.
   Beat Saber sent ~249 000 vibration requests, ~204 000 of them stops (amplitude 0); the driver
   now writes a stop only while a pulse may still be running (not yet tested on the headset).
   Still to try: an app that suggests the Pico profile itself.
2. **Grip and aim offsets in practice**: grip checked 2026-12-23 — `hello_xr`'s hand cube (drawn
   at the grip pose) sat in the palm. In Beat Saber the sabers and the menu pointer matched the
   controllers in hand, but which pose the game draws them from is not known, so the aim pose is
   not confirmed on its own. Low risk: its offset comes from Pico's render model, like the
   grip's.
3. **Angular velocity**: world frame, ~16 ms behind the pose, scale ~0.8. For prediction either
   use it with that delay in mind or derive the rate from the pose history; compare both.
4. Smaller items:
   - **Sleep**: how long a still controller takes to freeze (more than 30 s), and what a
     switched-off controller sends (stream stops? frozen pose?).
   - Byte 1 = 5 on controllers: battery on a 0..5 scale? Watch it drop over a long session.
   - Vibration bytes 2..4 (`65 6F 33`): zeroing them still vibrated but felt different. Keep
     Pico's bytes; try other values only if it ever matters.
   - Why the report rate is sometimes 200 Hz and sometimes up to 250 Hz (4 ms steps).

## Display

5. **`ddrrH` / `ddrrZ` on Linux**: does the headset switch its EDID between 72 and 90 Hz when sent
   from Linux, and is the setting persistent (as it appears to be)? Test with
   `tools/pico-refresh.py 72` then `sudo tools/pico-dp-probe.sh DP-3 after72` (raw EDID), and back.
   Careful: with the dual-mode override Monado always picks 90.
6. **DSC_ENABLE (DPCD 0x160) read 00** while amdgpu reported `dsc_clock_en 1` and the picture was
   correct. Re-read during an active session; may be a read-back quirk of the sink.
7. **90 Hz without DSC at 6 bpc** (13.03 Gbps fits HBR2): would avoid DSC softness on fine text.
   Needs the sink to accept 6 bpc and a way to force `max bpc` on a leased connector.
8. **Compositor priority**: monado-service runs without `CAP_SYS_NICE` (medium queue priority).
   Not needed so far; try `setcap cap_sys_nice+ep` on the binary (or a wrapper) if frame pacing
   suffers under load.
9. Does the headset work as a **USB audio device** in DP mode (3 audio-class interfaces)? Untested.
10. ~~What happens when the headset sleeps mid-session?~~ Works in practice: taking the headset
    off and putting it back during a session has been done many times without trouble. What
    exactly happens on the DP link meanwhile was not looked at.

## Optics

11. **Narrow and wide IPD zones** are implemented with Pico's constants but have only been seen in
    the headset at the middle zone (and, before the eye-swap fix, at wide). Move the slider to each
    detent, restart `serve`, check near objects for doubling and straight lines for bending.
12. **Zone order of the calibration floats**: the PC driver reads them narrow/middle/wide; the
    Android compositor's `xrOpticalOffset` values are those numbers negated and mirrored. Only
    matters at the outer zones (item 11 decides).
13. **Eye-to-head z = +0.038 m** in Pico's driver: source unknown, not applied. Try it if
    near-field depth or head-rotation parallax ever feels off.
14. **Render resolution vs panel density.** At 100 % scale each eye renders 1832 px across a
    texture spanning tan ±1.123 = 816 px per tan unit ≈ **14 px/deg at the centre**, while the panel
    has 1832 px over tan ±0.746 = 1228 px per tan unit ≈ **21 px/deg at the centre** (the lens
    magnifies the centre; f(edge) = 1.505 is exactly the ratio). So the centre is under-sampled
    1.5x at 100 %: `XRT_COMPOSITOR_SCALE_PERCENTAGE=150` (with `serve`) should give visibly sharper
    text at a GPU cost. Monado's own default is 140 %; `serve` uses 100 % (chosen for MSFS's GPU
    load) and apps may apply their own multiplier on top (CSP's VR resolution setting in AC). Not
    tried over DP yet. Pico's streaming path renders 1920 x 1920 per eye.
15. A proper **visibility mask** for the round lens — saves GPU time (the corners are already black:
    Monado samples outside the texture as black, no patch needed).

## Tracking

16. Constant **sensor-to-arrival latency** is unmeasured (the mapped timestamp is the arrival of a
    "zero-delay" report). Prediction under-compensates by that amount.
17. Linear acceleration field (37..42): frame and reference point not established.
18. Status byte 1: battery? (HMD 46 → 42 → 44 in August, 94 after hours on USB on Dec 22, 100 on
    Dec 23; controllers always 5.) Compare with the battery shown in the headset UI.
19. ~~The wake report parameters (`eo3`, 0.1 / 1.0 / 0.16 / 1)~~ answered 2026-12-23: the third
    write is a vibration pulse (0.1 s, amplitude 0.16, right controller); only `AA 00 00` and
    `AA 00 01` are needed to start the streams.

## Type-4 reports

20. **Guardian boundary?** Decode the `AA 00 80` stream as a point list (count at bytes 3..4,
    index counter, 7 float pairs per report) and plot it; compare with the boundary drawn in the
    headset (redraw it and see whether the data changes). Could feed a Monado/OpenXR boundary
    later.

## Housekeeping

21. Open driver items (device name, frame interval from the EDID mode, eye-to-head z): see
    "Upstream" in `docs/monado-driver.md`.
