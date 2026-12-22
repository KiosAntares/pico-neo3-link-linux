# Documentation

The Pico Neo 3 Link works on Linux as a native DisplayPort VR headset with a Monado driver:
72 Hz on any GPU, 90 Hz with DSC, 6-DoF head tracking over USB with Pico's own lens model.
Controllers are not supported yet.

| document | contents |
|----------|----------|
| [linux-setup.md](linux-setup.md) | how to use it: EDID override, udev, build, run, Steam/Proton, troubleshooting |
| [hid-protocol.md](hid-protocol.md) | the USB HID protocol: commands, pose reports, clock, gyro, IPD, calibration, controller input map, guardian stream |
| [display.md](display.md) | DisplayPort: EDID, non-desktop, 72/90 Hz, DPCD, DSC, live override, Monado mode selection |
| [optics.md](optics.md) | panel geometry, eye layout, distortion polynomial, chromatic aberration, IPD zones and per-eye calibration |
| [tracking.md](tracking.md) | pose frame, device-clock timestamps, prediction with the gyro, validation |
| [monado-driver.md](monado-driver.md) | driver structure, the two builds, environment variables, open items |
| [tools.md](tools.md) | every script and data file in this repo |
| [open-questions.md](open-questions.md) | what is not known yet and how to test it |

Reverse-engineering method: [../re/tools/README.md](../re/tools/README.md).
