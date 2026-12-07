#!/usr/bin/env python3
"""Check a built rootfs image (PLAN.md E1) without mounting it (debugfs).

    tools/check-image.py [oneplus-instantnoodle/out/images/rootfs.img]

- our pieces are there (deskshell, deskstream, units and their enablement
  links, Qt Wayland compositor libraries, plugins and QML module, settings);
- every library our binaries and the added Qt pieces need (ELF NEEDED) is in
  the image;
- the first scheme is gone: Lomiri, qtmir and the system compositor are the
  stock ones (no instantnoodle/deskstream changes);
- free space on the filesystem.
Exit status 1 on any failure.
"""
import hashlib
import os
import re
import subprocess
import sys
import tempfile

TOP = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
IMG = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    TOP, "oneplus-instantnoodle/out/images/rootfs.img")
READELF = os.path.join(TOP, "oneplus-instantnoodle/workdir/downloads/linux-x86/"
                       "clang-r450784e/bin/llvm-readelf")
LIBDIR = "/usr/lib/aarch64-linux-gnu"
QTMIR_STOCK_MD5 = "06346413e7582cbae6ee82d426838ff0"   # deskstream/qtmir/*.orig

failures = []


def check(cond, what):
    print(("  PASS " if cond else "  FAIL ") + what)
    if not cond:
        failures.append(what)
    return cond


def debugfs(cmd):
    r = subprocess.run(["debugfs", "-R", cmd, IMG], capture_output=True, text=True)
    return r.stdout


def exists(path):
    return "Inode:" in debugfs("stat %s" % path)


def link_target(path):
    st = debugfs("stat %s" % path)
    m = re.search(r'Fast link dest: "([^"]*)"', st)
    if m:
        return m.group(1)
    # Longer targets (60 bytes and more) live in a data block: read it.
    if "Type: symlink" in st:
        return debugfs("cat %s" % path) or None
    return None


def dump(path):
    fd, out = tempfile.mkstemp()
    os.close(fd)
    subprocess.run(["debugfs", "-R", "dump %s %s" % (path, out), IMG],
                   capture_output=True)
    data = open(out, "rb").read()
    os.remove(out)
    return data


def listdir(path):
    names = set()
    for line in debugfs("ls -p %s" % path).splitlines():
        parts = line.strip("/").split("/")
        if len(parts) >= 5 and parts[4] not in (".", ".."):
            names.add(parts[4])
    return names


def needed(data):
    fd, tmp = tempfile.mkstemp()
    os.write(fd, data)
    os.close(fd)
    out = subprocess.run([READELF, "-d", tmp], capture_output=True, text=True).stdout
    os.remove(tmp)
    return re.findall(r"\(NEEDED\)\s+Shared library: \[([^\]]+)\]", out)


def main():
    print("image:", IMG)
    print("our pieces")
    for p in ["/usr/libexec/deskshell/deskshell",
              "/usr/share/deskshell/qml/Desktop.qml",
              "/usr/lib/systemd/user/deskshell.service",
              "/usr/libexec/deskstream/deskstream",
              "/usr/lib/systemd/system/deskstream.service",
              "/usr/share/deskstream/www/index.html",
              LIBDIR + "/libQt5WaylandCompositor.so.5",
              LIBDIR + "/qt5/qml/QtWayland/Compositor/qmldir",
              LIBDIR + "/qt5/plugins/platforms/libqwayland-egl.so",
              LIBDIR + "/qt5/plugins/wayland-shell-integration/libxdg-shell.so",
              LIBDIR + "/qt5/plugins/wayland-graphics-integration-server/"
                       "libqt-wayland-compositor-wayland-egl.so",
              LIBDIR + "/qt6/plugins/wayland-shell-integration/libxdg-shell.so",
              LIBDIR + "/libQt6WlShellIntegration.so.6",
              "/usr/share/lomiri-system-settings/qml-plugins/remote-desktop/PageComponent.qml",
              "/usr/share/lomiri-system-settings/qml-plugins/battery/ChargingPage.qml",
              "/usr/share/lomiri-system-settings/qml-plugins/usb/PageComponent.qml",
              "/usr/libexec/instantnoodle/charge-control",
              # the desktop's sound (deskshell/audio.cpp): recorder, sink, codec
              "/usr/bin/parec", "/usr/bin/pactl", LIBDIR + "/libopus.so.0"]:
        check(exists(p), "present: " + p)
    # Android (Waydroid): binder devices of its own, its network without the
    # CHECKSUM target our kernel lacks.
    for p in ["/usr/bin/waydroid", "/usr/libexec/instantnoodle/waydroid-binder",
              "/usr/lib/systemd/system/waydroid-binder.service",
              "/usr/libexec/instantnoodle/android-phone",
              # Wi-Fi stays associated while the phone sleeps (wake-on-WLAN)
              "/usr/libexec/instantnoodle/wlan-wowlan", "/usr/sbin/iw",
              "/usr/lib/systemd/system/wlan-wowlan.service",
              "/usr/lib/udev/rules.d/70-instantnoodle-wowlan.rules"]:
        check(exists(p), "present: " + p)
    launcher = dump("/usr/share/applications/android.desktop")
    check(b"X-Lomiri-Touch=true" in launcher and b"android-phone" in launcher,
          "the phone's Android launcher (android.desktop)")
    # lomiri-push-service with keep-alive every 15 min (pushfix/): the image
    # has the build from the overlay, not the package's.
    import os as _os
    ours = os.path.join(TOP, "oneplus-instantnoodle/overlay/system/usr/lib/lomiri-push-service/lomiri-push-service")
    push = dump("/usr/lib/lomiri-push-service/lomiri-push-service")
    check(_os.path.exists(ours) and push == open(ours, "rb").read(),
          "lomiri-push-service: our build (pushfix, keep-alive 15 min)")
    # No debug access in the image: adbd asks to approve computers, no
    # passwordless SSH job from UBports' devel image script.
    check(b"ADBD_SECURE=1" in dump("/etc/default/adbd"), "adbd: secure (computers need approval)")
    check(b"PermitEmptyPasswords" not in dump("/etc/init/ssh.override"), "no passwordless SSH job")
    net = dump("/usr/lib/waydroid/data/scripts/waydroid-net.sh")
    check(b"CHECKSUM --checksum-fill 2>/dev/null || true" in net, "waydroid-net.sh: CHECKSUM optional")
    for unit_dir, unit in [("/usr/lib/systemd/user/ubuntu-touch-session.target.wants", "deskshell.service"),
                           ("/usr/lib/systemd/system/multi-user.target.wants", "deskstream.service"),
                           ("/usr/lib/systemd/system/multi-user.target.wants", "waydroid-binder.service"),
                           ("/usr/lib/systemd/system/multi-user.target.wants", "wlan-wowlan.service")]:
        t = link_target("%s/%s" % (unit_dir, unit))
        check(t is not None and t.endswith(unit), "enabled: %s/%s -> %s" % (unit_dir, unit, t))
    # Apps on the desktop do not vibrate the phone (deskshell/mkappqml.sh):
    # the same entries as the image's Lomiri.Components, links that resolve.
    mine = "/usr/share/deskshell/appqml/Lomiri/Components"
    real = "/usr/lib/aarch64-linux-gnu/qt5/qml/Lomiri/Components"
    for sub in ("", "/1.1"):
        a, b = listdir(mine + sub), listdir(real + sub)
        check(a and a == b, "silent haptics module%s matches the toolkit (%s)"
              % (sub, ", ".join(sorted(a ^ b)) or "%d entries" % len(a)))
    for sub, own in (("", "1.1"), ("/1.1", "Haptics.qml")):
        for e in sorted(listdir(mine + sub) - {own}):
            t = link_target("%s%s/%s" % (mine, sub, e))
            want = "%s%s/%s" % (real, sub, e)
            check(t == want and exists(t), "link %s%s -> %s" % (sub.lstrip("/") + "/" if sub else "", e, t))
    check(b"enabled: false" in dump(mine + "/1.1/Haptics.qml"), "silent Haptics.qml")
    for lib in ["libQt5WaylandCompositor.so.5", "libQt6WlShellIntegration.so.6",
                "libQt6WaylandCompositor.so.6"]:
        t = link_target("%s/%s" % (LIBDIR, lib))
        check(t is not None and exists("%s/%s" % (LIBDIR, t)), "symlink %s -> %s" % (lib, t))

    print("libraries (ELF NEEDED)")
    available = listdir(LIBDIR) | listdir("/usr/lib")
    elves = ["/usr/libexec/deskshell/deskshell", "/usr/libexec/deskstream/deskstream",
             LIBDIR + "/libQt5WaylandCompositor.so.5.15.13",
             LIBDIR + "/qt5/qml/QtWayland/Compositor/libqwaylandcompositorplugin.so",
             LIBDIR + "/qt5/plugins/platforms/libqwayland-egl.so",
             LIBDIR + "/qt5/plugins/wayland-shell-integration/libxdg-shell.so",
             LIBDIR + "/qt5/plugins/wayland-graphics-integration-server/"
                      "libqt-wayland-compositor-wayland-egl.so",
             LIBDIR + "/qt6/plugins/wayland-shell-integration/libxdg-shell.so",
             LIBDIR + "/libQt6WlShellIntegration.so.6.10.2"]
    for path in elves:
        deps = needed(dump(path))
        missing = [d for d in deps if d not in available]
        check(deps and not missing, "%s: %d libraries%s" % (
            os.path.basename(path), len(deps), "" if not missing else ", missing " + ", ".join(missing)))
    check(not any("mir" in d for d in needed(dump("/usr/libexec/deskstream/deskstream"))),
          "deskstream does not need Mir")

    print("first scheme gone (stock Lomiri, qtmir, system compositor)")
    for p in ["/usr/share/lomiri/ShellScreen.qml", "/usr/share/lomiri/Shell.qml",
              "/usr/share/lomiri/OrientedShell.qml", "/usr/share/lomiri/Stage/Stage.qml",
              "/usr/share/lomiri/Stage/WindowStateSaver.qml"]:
        data = dump(p)
        check(data and b"instantnoodle" not in data, "stock: " + p)
    qtmir = dump(LIBDIR + "/libqt5mir1server.so.1")
    if not qtmir:  # a symlink: follow it
        t = link_target(LIBDIR + "/libqt5mir1server.so.1")
        qtmir = dump("%s/%s" % (LIBDIR, t)) if t else b""
    # Stock = as its package ships it (UBports updates qtmir; the base
    # image is their latest build): the package's own md5sums.
    sums = dump("/var/lib/dpkg/info/libqt5mir1server1:arm64.md5sums").decode(errors="replace")
    want = {l.split()[1].lstrip("/").split("/")[-1]: l.split()[0] for l in sums.splitlines() if len(l.split()) == 2}
    real = next((n for n in want if n.startswith("libqt5mir1server.so.1")), None)
    check(real and hashlib.md5(qtmir).hexdigest() == want[real],
          "stock qtmir server library (as packaged: %s)" % (real or "no md5sums"))
    usc = dump("/usr/sbin/lomiri-system-compositor")
    check(usc and b"deskstream" not in usc, "stock lomiri-system-compositor")

    print("space")
    stats = debugfs("stats")
    bc = int(re.search(r"Block count:\s+(\d+)", stats).group(1))
    free = int(re.search(r"Free blocks:\s+(\d+)", stats).group(1))
    bs = int(re.search(r"Block size:\s+(\d+)", stats).group(1))
    check(free * bs > 300 << 20, "free space %.0f MiB of %.0f MiB" % (free * bs / 2**20, bc * bs / 2**20))

    print("\n%d failure(s)" % len(failures))
    for f in failures:
        print("  - " + f)
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
