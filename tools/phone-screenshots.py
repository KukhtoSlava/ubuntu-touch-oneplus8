#!/usr/bin/env python3
"""Phone screenshots for the README (docs/screenshots/phone-*.png).

    tools/phone-screenshots.py      (phone on USB, unlocked, screen on)

Opens System Settings on our pages and Android on the phone's screen and
captures the screen (1080x2400, saved at half size) through the system
compositor, then closes them again. Uses the test bench's plumbing.
"""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(os.path.dirname(HERE), "docs", "screenshots")
os.environ["DESKTEST_OUT"] = OUT
sys.path.insert(0, HERE)
import desktest as T  # noqa: E402


def settings(page, name, wait=5):
    # A running Settings ignores the link: start it afresh on the page.
    # (lomiri-app-launch drops the link; the URL dispatcher passes it.)
    T.sh("lomiri-app-stop lomiri-system-settings 2>/dev/null; sleep 1; "
         + ("timeout 10 lomiri-url-dispatcher settings:///system/%s >/dev/null 2>&1 &" % page if page
            else "lomiri-app-launch lomiri-system-settings >/dev/null 2>&1 &"))
    time.sleep(wait)
    T.phone_shot(name)
    print("  " + os.path.join(OUT, name + ".png"))


def main():
    T.screen_power("on")
    settings("", "phone-settings")
    settings("remote-desktop", "phone-desktop")
    settings("usb", "phone-usb")
    settings("battery", "phone-battery")
    T.sh("lomiri-app-stop lomiri-system-settings 2>/dev/null; true")
    # Android on the phone's screen (moves the session here if it ran on
    # the desktop); nothing audible is played.
    T.sh("lomiri-app-launch android >/dev/null 2>&1 &")
    for _ in range(40):
        time.sleep(2)
        if T.sh("waydroid prop get sys.boot_completed 2>/dev/null").strip().endswith("1"):
            break
    time.sleep(8)
    T.phone_shot("phone-android")
    print("  " + os.path.join(OUT, "phone-android.png"))
    T.sh("lomiri-app-stop android 2>/dev/null; waydroid session stop >/dev/null 2>&1; true")


if __name__ == "__main__":
    main()
