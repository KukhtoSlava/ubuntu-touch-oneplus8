# Ubuntu Touch on the OnePlus 8 — with a PC desktop in your browser

An [Ubuntu Touch](https://ubports.com) 24.04 port for the **OnePlus 8**
(`instantnoodle`, Snapdragon 865), built on Halium 13, plus a desktop mode of
its own: plug the phone into a computer (or reach it over Wi‑Fi), open a web
page, and you get a full desktop with windows, a dock and your phone's apps —
streamed from the phone's GPU, while the phone screen stays a phone.

| PC desktop in the browser | Android apps on the desktop |
|---|---|
| ![Desktop](docs/screenshots/desktop.png) | ![Android](docs/screenshots/android.png) |
| **System monitor** | **App menu** |
| ![System monitor](docs/screenshots/sysmon.png) | ![Menu](docs/screenshots/menu.png) |

> Status: personal port, daily-driven by its author. Not affiliated with
> UBports or OnePlus. Flashing replaces Android and wipes data — read
> [Flashing](#flashing) first.

## What works

**The phone**

- Boot, Lomiri, touch, display, brightness
- Wi‑Fi (qcacld, started at boot), with wake‑on‑WLAN so it stays connected
  while the phone sleeps
- Sensors: light, proximity, magnetometer (a newer OnePlus sensor driver,
  matching this SLPI firmware)
- In‑display fingerprint (Goodix optical): the spot is drawn and HBM is voted
  from the kernel, see `kernel-patches/`
- Charging limit: *Settings › Battery › Charging* (daily 75–80 %, on cable
  45–55 %, or full once)
- USB modes: *Settings › USB* — charging only, MTP, **desktop** (USB
  networking that Windows, macOS, Linux and iPadOS all understand)
- Android apps (Waydroid, LineageOS 20): an *Android* icon on the phone
- Battery in standby: ~0.6 %/h with Wi‑Fi connected

**Desktop on a PC** — *Settings › Desktop on PC*

- A browser with WebCodecs (tested with Chromium-based browsers): pair once
  with a code shown on the phone, then just open the page
- 1080p at up to 60 fps, hardware H.264 (Venus), a click reaches the screen in
  20–60 ms
- Windows: move, resize, maximise, minimise; dock, app menu with search,
  Super, Alt+Tab, Alt+F4, the right mouse cursor shapes
- Your phone's apps (click apps too, with their AppArmor confinement) open
  as windows on the desktop; the phone keeps working independently
- Keyboard with modifiers and layouts, clipboard both ways, sound to the
  browser (Opus)
- Android apps in windows; Android starts with the first one and stops
  itself when nothing uses it
- A floating system monitor: CPU per core and frequencies, GPU, memory,
  temperatures, network, top processes
- Keeps streaming with the phone locked and its screen off

## How the desktop works

```
 phone                                                         computer
┌──────────────────────────────────────────────────────┐     ┌──────────────┐
│ apps (Qt 5/6, click, Waydroid)                       │     │ browser      │
│   │ Wayland                                          │     │  WebCodecs   │
│ deskshell — own Wayland compositor (QtWaylandCompositor,   │  H.264 →     │
│   Qt Quick UI rendered off‑screen on the Adreno GPU, │     │  <canvas>    │
│   converted to NV12 by a shader, async read‑back)    │     │              │
│   │ memfd frames + control socket                    │     │ keyboard,    │
│ deskstream — Venus H.264 encoder, HTTPS + WebSocket, │◄───►│ mouse,       │
│   pairing, Opus audio, clipboard, input              │ USB │ clipboard,   │
└──────────────────────────────────────────────────────┘ Wi‑Fi sound      │
                                                            └──────────────┘
```

The phone's own shell (Lomiri) does not know about the desktop: a second,
independent compositor runs only while a browser watches.

## Repository layout

| Path | What |
|---|---|
| `deskshell/` | The desktop compositor (C++/Qt 5.15) and its QML UI |
| `deskstream/` | The streaming server (C), web client (`www/`), Settings pages, Lomiri/app patches |
| `oneplus-instantnoodle/` | The device port: `deviceinfo`, build/flash scripts, `overlay/` (system files: services, udev rules, configs) |
| `kernel-patches/` | Kernel changes on top of LineageOS 20 (`5dea892fe7e4`, 4.19.304): AppArmor backports, sensors, UDFPS, display; `halium.config` |
| `pushfix/` | lomiri-push-service with a 15 min TCP keep-alive instead of 15 s (battery) |
| `tools/` | Test bench (`desktest.py`), image checker (`check-image.py`), sysroot builder, helpers |

## Building

Linux host (Ubuntu 22.04 was used). What is not in the repository:

- **Kernel**: `git clone https://github.com/LineageOS/android_kernel_oneplus_sm8250 -b lineage-20 kernel`,
  check out `5dea892fe7e4`, apply `kernel-patches/apparmor/*.patch` and
  `kernel-patches/0005-*.patch`, copy `kernel-patches/halium.config` to
  `arch/arm64/configs/`.
- **DTB/DTBO**: `oneplus-instantnoodle/prebuilt/kona.dtb` and `dtbo.img` from
  the official `lineage-20.0-20240213-nightly-instantnoodle-signed.zip`
  (`tools/extract_payload.py`); the same build gives `vendor.img`, `odm.img`
  and `vbmeta.img` for flashing.
- **Sysroot** for cross-compiling deskshell/deskstream:
  `tools/mksysroot.py sysroot <packages>` (arm64 debs from Ubuntu noble and
  repo.ubports.com); a host Qt 5.15 `moc` in `tools/hostqt/`.

Then:

```sh
cd oneplus-instantnoodle
./make-images.sh            # boot.img + system.img in out/images (no root needed)
python3 ../tools/check-image.py   # sanity checks on the built image
```

`make-images.sh` builds deskshell and deskstream into the overlay, the kernel
and boot image with UBports' halium-generic-adaptation-build-tools, and
the system image from the latest UBports 24.04-2.x rootfs.

## Flashing

The phone must be unlocked, with **OxygenOS 13.1 firmware** (`abl`, `xbl`,
modem…). Never flash the firmware images from the LineageOS 20 package: they
are older and can brick the bootloader.

First install (wipes userdata):

```sh
./flash.sh <lineage-20-images-dir> out/images     # phone in bootloader mode
```

Updates keep your data:

```sh
adb/ssh: sudo reboot bootloader
fastboot reboot fastboot
fastboot flash system_a out/images/system.img
fastboot reboot
```

## Testing

`tools/desktest.py` drives the desktop over the same control protocol the
streamer uses — windows, dock, menu, input, every installed app, clipboard,
sound, Android, the phone screen, reconnects, crashes — and checks the logs,
AppArmor denials and crashes after each scenario:

```sh
tools/desktest.py              # all scenarios (refuses while a browser is connected)
DESKTEST_INSTANCE=test tools/desktest.py android   # on a second, private desktop
```

It needs a debug image (`DEBUG=1 ./make-images.sh`: SSH with your own key in
`overlay-debug/…/authorized_keys/phablet`).

## Known limitations

- Android shows one window at a time (Waydroid's multi-window mode does not
  fit a normal desktop) and uses the phone's screen density, so its UI is
  large on a monitor; Google services are not included.
- Music played through media-hub (the stock Music app) still sounds on the
  phone, not in the browser.
- Restarting the desktop closes its apps.
- The push server itself sends TCP keep-alives every ~15–25 s, which wake
  the phone briefly (most of the remaining standby drain).

## Credits

Built on the work of [UBports](https://ubports.com) (Ubuntu Touch, Lomiri,
the Halium build tools), [Halium](https://halium.org),
[LineageOS](https://lineageos.org) (kernel, vendor) and
[Waydroid](https://waydro.id). Files taken from those projects keep their
licenses; patches are under the license of what they patch.
