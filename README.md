# Ubuntu Touch on the OnePlus 8 — with a PC desktop in your browser

An [Ubuntu Touch](https://ubports.com) 24.04 port for the **OnePlus 8**
(`instantnoodle`, Snapdragon 865), built on Halium 13, plus a desktop mode of
its own: plug the phone into a computer (or reach it over Wi‑Fi), open a web
page, and you get a full desktop with windows, a dock and your phone's apps —
streamed from the phone's GPU, while the phone screen stays a phone.

**On a PC, in the browser**

| Desktop | Android apps on the desktop |
|---|---|
| ![Desktop](docs/screenshots/desktop.png) | ![Android](docs/screenshots/android.png) |
| **System monitor** | **App menu** |
| ![System monitor](docs/screenshots/sysmon.png) | ![Menu](docs/screenshots/menu.png) |

**On the phone**

| Lock screen | Settings | Desktop on PC |
|:---:|:---:|:---:|
| <img src="docs/screenshots/phone-lock.png" width="240"> | <img src="docs/screenshots/phone-settings.png" width="240"> | <img src="docs/screenshots/phone-desktop.png" width="240"> |
| **USB modes** | **Battery and charging limit** | **Android (Waydroid)** |
| <img src="docs/screenshots/phone-usb.png" width="240"> | <img src="docs/screenshots/phone-battery.png" width="240"> | <img src="docs/screenshots/phone-android.png" width="240"> |

> Status: personal port, daily-driven by its author. Not affiliated with
> UBports or OnePlus. Installing replaces Android and wipes data — read
> [Installation](#installation) first.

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

- **Kernel**: `git clone -b ubuntu-touch https://github.com/KukhtoSlava/android_kernel_oneplus_sm8250 kernel`
  next to `oneplus-instantnoodle/` — LineageOS 20's kernel (`5dea892fe7e4`,
  4.19.304) with our commits on top (the same changes as `kernel-patches/`).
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

## Installation

> This replaces Android and **erases everything on the phone**. Back up first.
> It is a personal port: no warranty, you do this at your own risk.

### What you need

- **A OnePlus 8** (`instantnoodle`): IN2010, IN2011, IN2013 or IN2015 (tested
  on IN2013). The T-Mobile IN2017 needs OnePlus' unlock token first; the
  Verizon 5G UW model is a different device and is not supported.
- **OxygenOS 13.1 firmware** on the phone (tested with 13.1.0.593). The port
  keeps OnePlus' firmware (bootloader, modem, …) and runs on top of it.
- **A computer** with a recent [Android platform-tools](https://developer.android.com/tools/releases/platform-tools)
  (`adb`, `fastboot`) and a USB cable.
- **LineageOS 20 for instantnoodle**, build `lineage-20.0-20240213-nightly`:
  its recovery (for `fastbootd`) and its `vendor`, `odm` and `vbmeta` images
  (Ubuntu Touch runs on the Android 13 vendor). LineageOS no longer offers
  version 20 for download; if you find a copy, extract the images from its
  `payload.bin` with `tools/extract_payload.py` and check them:

  | Image | SHA-256 |
  |---|---|
  | `payload.bin` | `4b2bc3aa47eddc9ede64b11fb531b6f1dc19c1dacaeff0e593ef1d87b855839f` |
  | `recovery.img` | `616aabd639e769972c0ba0e2c31312c7e8fb56b21973ebcdd0f58f7d92b69d32` |
  | `vendor.img` | `2d944e0259489cf6ac07cf7be937aa6c07635bcae7622ec1866e86cfa2b5742a` |
  | `odm.img` | `5b13aa04f9380fd590943b44096a827f610ac3a913bb7d62d35e573ab82dfb0f` |
  | `vbmeta.img` | `1b3d0201031ffafcec9b0716d98f60ae9b8af84dd4a0a4b206b623745ea0ae3c` |
  | `dtbo.img` | `41574d7151c32920fd9cb0ef5a524c7bd5221cedff0b4ec18c69a1a4facfc7d9` |

- **The Ubuntu Touch images** `boot.img`, `dtbo.img` and `system.img.xz` from
  the [latest release](https://github.com/KukhtoSlava/ubuntu-touch-oneplus8/releases/latest)
  (check them against its `SHA256SUMS`, then `unxz system.img.xz`), or build
  them yourself as described in [Building](#building).

> ⚠️ **Never flash the firmware images from the LineageOS 20 package**
> (`abl`, `xbl`, `modem`, …). They are older than OxygenOS 13.1 and can leave
> the phone unable to boot. The steps below never touch them.

### 1. Update OxygenOS and unlock the bootloader

1. Update the phone to **OxygenOS 13.1** (Settings › System updates). Firmware
   lives in two copies (slots A and B) and Ubuntu Touch goes to slot A, so
   install the 13.1 update **twice** (or install the full 13.1 package again
   after rebooting) to have it in both slots.
2. Enable developer options (Settings › About device › tap *Build number*
   seven times), then turn on **OEM unlocking** and **USB debugging**.
3. Unlock — this wipes the phone:

   ```sh
   adb reboot bootloader
   fastboot oem unlock          # confirm on the phone with the volume keys and power
   ```

   The phone resets and reboots into Android; skip its setup, enable USB
   debugging again and go on.

### 2. Install the LineageOS recovery

Flashing the system partitions needs `fastbootd`, the fastboot mode inside
recovery. LineageOS' recovery provides it:

```sh
adb reboot bootloader
fastboot flash recovery_a recovery.img
fastboot reboot fastboot     # the phone shows "fastbootd"
fastboot getvar is-userspace # must say: is-userspace: yes
fastboot reboot bootloader
```

### 3. Flash Ubuntu Touch

With the phone in the bootloader (`fastboot devices` lists it):

```sh
cd oneplus-instantnoodle
./flash.sh /path/to/lineage-20-images /path/to/ubuntu-touch-images   # boot.img, dtbo.img, system.img
```

`flash.sh` checks that the device is a OnePlus 8 (`kona`), then flashes
`boot_a`, `dtbo_a` and `vbmeta_a` (verification off), switches to slot A,
goes to `fastbootd`, removes the unused `product_a`/`system_ext_a`, flashes
`vendor_a`, `odm_a` and `system_a`, wipes userdata and reboots. The first boot
takes a few minutes; then Ubuntu Touch's welcome wizard starts.

To get into the bootloader without a computer command: power the phone off,
then hold **Volume up + Volume down + Power**.

### 4. After the first boot

- **Desktop on a PC**: open *Settings › Desktop on PC* and turn it on. Connect
  the phone and the computer: the same Wi‑Fi, the phone's hotspot, or a USB
  cable with *Settings › USB › Desktop on PC*. Open the address the page
  shows (`https://…:8443`) in the computer's browser, accept the self-signed
  certificate once, choose *Ask the phone* and tap *Allow* on the phone. The
  browser is remembered after that.
- **Android apps**: once, in the Terminal app, run `sudo waydroid init`
  (downloads ~1 GB of LineageOS 20 images; `sudo` asks for your lock-screen
  passcode). Then an *Android* icon appears on the phone and Android apps in
  the desktop's menu.
- **Charging limit**: *Settings › Battery › Charging*.

### Updating

Updates replace only the system and keep your data:

```sh
# phone in the bootloader
fastboot flash boot_a boot.img
fastboot reboot fastboot
fastboot flash system_a system.img
fastboot reboot
```

### Back to Android

Install LineageOS or OxygenOS following their own instructions (OnePlus'
MSM Download Tool restores the phone completely).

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
[Waydroid](https://waydro.id).

## License

Copyright © 2026 Slava Kukhto.

This project is free software: you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the Free
Software Foundation, either version 3 of the License, or (at your option)
any later version — see [`LICENSE`](LICENSE). It comes with no warranty.

Files taken from other projects, and patches to them, keep their own
licenses: the kernel patches are GPL-2.0 like the Linux kernel; the
Settings pages, Lomiri and app patches, the Waydroid network script and the
lomiri-push-service patch come from GPL-3.0 projects.
