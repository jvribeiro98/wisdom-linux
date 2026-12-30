# Changelog

All notable changes to this repository. Dates are ISO 8601.

## Unreleased

- Start the system on the internal storage also after an unclean power-off. The
  initramfs kept its partition read-only, so ext4 could not replay the journal
  and the tablet stayed in the built-in shell. Tested on the tablet by
  restarting it without unmounting. A new boot image is needed.
- Add a driver, an overlay, a loader and a small service for the SS310AP modem.
  On the development tablet it reads the SIM, registers on the network,
  reports the signal and connects to the mobile internet; no calls yet.
  A switch on the desktop turns it on and off, and it reconnects by itself when
  the signal comes back, in 3G or 4G. The loader first gives the power
  management firmware the plugin that the modem calls; without it that firmware
  crashed, which froze the CPU and GPU clocks until a reboot. See [docs/MODEM.md](docs/MODEM.md).
- Receive text messages and show them in a window. Each one is on the disk before
  the network is told that it arrived. Confirmed on 2G only: sending, done just
  for the test, failed on 3G, and receiving there is untested.

## 2026-12-13 — first public snapshot

First public tree, exported from the development branch. It is a bring-up
snapshot, not a stable release.

### Working on the development SM-P205

- Kernel 6.18.65 boots through S-Boot and uniLoader to a BusyBox shell and to a
  Debian 13 + XFCE desktop on the internal storage or on microSD.
- Display through DRM (DPU/DSIM, HX8279D panel) at 1200 × 1920 with brightness
  control; GPU through Panfrost (Mali-G71 MP2).
- CPU and GPU DVFS, guarded by an ASV-group check (group 7, ECT table 20).
- eMMC HS400, microSD, USB serial gadget, buttons, thermal zones and ramoops.
- Wi-Fi 2.4 GHz and Bluetooth 5.0 through the SCSC modules adapted from ztOS.
- S Pen, accelerometer, vibration, battery gauge, light sensor.
- Speaker, microphones and both cameras (raw frames, no ISP).

### Known gaps in this snapshot

- No hardware video decoding (MFC).
- No suspend; CPU7 does not come back after being taken offline.
- No charger driver.
- Firefox WebRender shows checkered artefacts in the corners on the Mali-G71.
- Camera ISP, proximity sensor, modem and GNSS are not implemented.
- The touch panel of the development device is damaged; finger input is not
  validated.

### Repository

- 18 kernel/device-tree patches and one SCSC patch series against pinned
  upstream revisions.
- Out-of-tree modules for battery, DVFS guard, light, overlay loading, pen and
  sound.
- Runtime device-tree overlays for the optional peripherals.
- Offline QEMU and artifact tests.
- No vendor binary, firmware, boot image or device dump is included.
