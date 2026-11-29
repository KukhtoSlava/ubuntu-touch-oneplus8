#!/usr/bin/env python3
"""Screenshots for the README (docs/screenshots), from the real desktop.

    tools/screenshots.py            (the phone on USB, no browser connected)

Opens a few apps, the system monitor, the menu and Android on the PC desktop,
takes full-size frames (1920x1080, as the browser gets them) and closes
everything again. Uses the test bench's plumbing (tools/desktest.py).
"""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(os.path.dirname(HERE), "docs", "screenshots")
os.environ["DESKTEST_OUT"] = OUT
sys.path.insert(0, HERE)
import desktest as T  # noqa: E402


def shot(d, name):
    remote = "%s/%s.rgba" % (T.REMOTE, name)
    r = d.cmd("shot " + remote)
    if not r.startswith("ok"):
        raise RuntimeError("capture: " + r)
    T.fetch(remote, name, d.w, d.h, scale=1)
    print("  " + os.path.join(OUT, name + ".png"))


def launch(d, prefix, timeout=15):
    app = T.app_id(d, prefix)
    if not app:
        raise RuntimeError("no app " + prefix)
    d.cmd("launch " + app)
    w, _ = T.wait_window(d, app, timeout)
    if not w:
        raise RuntimeError(app + " did not open")
    d.wait(1500)
    return app


def place(d, app, x, y, w, h):
    """Move the app's window by its title bar and size it by its corner."""
    win = T.windows(d.state(), app)[0]
    d.drag(win["x"] + 300, win["y"] + 12, x + 300, y + 12)
    win = T.windows(d.state(), app)[0]
    d.drag(win["x"] + win["w"] - 2, win["y"] + win["h"] - 2, x + w - 2, y + h - 2)
    d.wait(500)


def main():
    T.setup()
    T.close_apps()
    T.sh("systemctl --user stop deskshell-android 2>/dev/null; waydroid session stop >/dev/null 2>&1; true")
    d = T.Desk()
    try:
        # Apps as windows
        files = launch(d, "filemanager")
        place(d, files, 90, 50, 860, 600)
        calc = launch(d, "calculator")
        place(d, calc, 560, 520, 520, 520)
        term = launch(d, "terminal")
        place(d, term, 1000, 50, 880, 440)
        T.type_text(d, "uname -a")
        d.key(T.ENTER, settle=800)
        d.wait(1000)
        shot(d, "desktop")

        # System monitor over them
        st = d.state()
        x, y = T.centre(T.item(st, "sysmonButton"))
        d.click(x, y, settle=6000)  # a few samples for the graphs
        shot(d, "sysmon")
        x, y = T.centre(T.item(d.state(), "sysmonClose"))
        d.click(x, y)

        # App menu
        d.key(T.SUPER, settle=1200)
        shot(d, "menu")
        d.key(T.ESC, settle=600)

        # Android
        T.close_apps()
        d.wait(1000)
        files = launch(d, "filemanager")
        d.cmd("launch waydroid.com.android.calculator2")
        w, _ = T.wait_window(d, "waydroid.com.android.calculator2", 60)
        if not w:
            raise RuntimeError("Android did not open")
        d.wait(6000)
        shot(d, "android")
    finally:
        d.close()
        T.close_apps()
        T.sh("systemctl --user stop deskshell-android 2>/dev/null; waydroid session stop >/dev/null 2>&1; true")


if __name__ == "__main__":
    main()
