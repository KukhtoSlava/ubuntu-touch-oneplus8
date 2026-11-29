#!/usr/bin/env python3
"""Test bench for the PC desktop (deskshell) on the phone, no person needed.

Drives the desktop with deskctl over SSH: the same control protocol
deskstream uses for a browser (frames from the GPU, pointer and keys in),
reads the desktop's state (deskshell's JSON hook: windows, dock, menu) and
checks the phone and the logs after every scenario.

    tools/desktest.py [scenario ...]     (default: all)
    tools/desktest.py --list

Environment:
    DESKTEST_PHONE     ssh target (phablet@10.42.0.1)
    DESKTEST_INSTANCE  main (the real desktop) or test (a second deskshell
                       on wayland-8, see PLAN.md); main refuses to run while a
                       browser is connected
    DESKTEST_OUT       screenshots (./desktest-out)

What it does not cover: the browser path (TLS, H.264, WebCodecs, the web
client's input) -- deskctl talks to deskshell directly.
"""
import json
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
TOP = os.path.dirname(HERE)
PHONE = os.environ.get("DESKTEST_PHONE", "phablet@10.42.0.1")
KEY = os.path.join(HERE, "ut_ssh_key")
OUT = os.environ.get("DESKTEST_OUT", os.path.join(os.getcwd(), "desktest-out"))
INSTANCE = os.environ.get("DESKTEST_INSTANCE", "main")
SSH = ["ssh", "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null",
       "-o", "LogLevel=ERROR", "-o", "ConnectTimeout=5", "-i", KEY]
RUNTIME = "/run/user/32011"
ENV = ("export XDG_RUNTIME_DIR=%s DBUS_SESSION_BUS_ADDRESS=unix:path=%s/bus; "
       % (RUNTIME, RUNTIME))
REMOTE = "/tmp/desktest"          # deskctl is copied here
if INSTANCE == "test":
    CONTROL = RUNTIME + "/deskshell-test-control"
    HOOK = "/tmp/deskshell2.rgba"  # DESKSHELL_SHOT of the test instance
else:
    CONTROL = RUNTIME + "/deskshell-control"
    HOOK = "/tmp/deskshell.rgba"
W, H = 1920, 1080

failures = []


# --- plumbing -------------------------------------------------------------------

def sh(cmd, timeout=60, check=False):
    """Run a shell command on the phone as phablet, return stdout. With
    check, a failing command (or ssh) raises: checks that read logs must not
    pass because the log could not be read."""
    try:
        r = subprocess.run(SSH + [PHONE, ENV + cmd], capture_output=True, text=True,
                           timeout=timeout)
    except subprocess.TimeoutExpired:
        # Rarely the ssh connection itself hangs (USB network); once more.
        print("  (ssh timed out, retrying: %s)" % cmd[:60])
        r = subprocess.run(SSH + [PHONE, ENV + cmd], capture_output=True, text=True,
                           timeout=timeout)
    if check and r.returncode != 0:
        raise RuntimeError("on the phone: %s: exit %d %s" % (cmd[:60], r.returncode,
                                                           r.stderr.strip()[:120]))
    return r.stdout


def root(cmd, timeout=60, check=False):
    return sh('echo "" | sudo -S -p "" sh -c %s 2>/dev/null' % quote(cmd), timeout, check)


def quote(s):
    return "'" + s.replace("'", "'\\''") + "'"


def check(cond, what):
    print(("  PASS " if cond else "  FAIL ") + what)
    if not cond:
        failures.append(what)
    return cond


def now():
    return sh("date '+%F %T'").strip()


class Desk:
    """A deskctl session: the desktop draws while it is open."""

    def __init__(self, w=W, h=H):
        self.p = subprocess.Popen(
            SSH + [PHONE, ENV + "DESKCTL_SOCKET=%s %s/deskctl 2>&1" % (CONTROL, REMOTE)],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
        r = self.cmd("open %d %d" % (w, h))
        if not r.startswith("ok"):
            raise RuntimeError("deskctl: " + r)
        self.w, self.h = [int(v) for v in r.split()[2].split("x")]

    def cmd(self, line):
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()
        while True:
            reply = self.p.stdout.readline()
            if not reply:
                raise RuntimeError("deskctl went away")
            reply = reply.strip()
            if reply.startswith(("ok", "err")):
                return reply

    def wait(self, ms):
        self.cmd("wait %d" % ms)

    def move(self, x, y):
        self.cmd("move %d %d" % (x, y))

    def click(self, x, y, button=0, settle=600):
        self.move(x, y)
        self.wait(80)
        self.cmd("click %d" % button)
        self.wait(settle)

    def key(self, code, settle=0):
        self.cmd("key %d" % code)
        if settle:
            self.wait(settle)

    def combo(self, mod, code, settle=600):
        self.cmd("keydown %d" % mod)
        self.cmd("key %d" % code)
        self.cmd("keyup %d" % mod)
        self.wait(settle)

    def drag(self, x0, y0, x1, y1, steps=20):
        self.move(x0, y0)
        self.wait(80)
        self.cmd("down 0")
        for i in range(1, steps + 1):
            self.move(x0 + (x1 - x0) * i // steps, y0 + (y1 - y0) * i // steps)
            self.wait(16)
        self.cmd("up 0")
        self.wait(400)

    def frames(self):
        return int(self.cmd("frames").split()[2])

    def latency(self, x, y):
        """ms from a click to the first new frame (-1: nothing changed)."""
        return int(self.cmd("latency %d %d" % (x, y)).split()[3])

    def shot(self, name):
        remote = "%s/%s.rgba" % (REMOTE, name)
        r = self.cmd("shot " + remote)
        if not r.startswith("ok"):
            raise RuntimeError("capture: " + r)
        return fetch(remote, name, self.w, self.h)

    def state(self):
        """deskshell's own view: windows, named items, installed apps."""
        path = HOOK + ".json"
        sh("rm -f %s; touch %s.req" % (path, path))
        for _ in range(40):
            self.wait(50)  # frames keep flowing meanwhile
            out = sh("cat %s 2>/dev/null" % path)
            if out.strip():
                try:
                    return json.loads(out)
                except ValueError:
                    continue  # (deskshell renames a complete file in; be safe)
        raise RuntimeError("no state from deskshell")

    def close(self):
        if self.p.poll() is None:
            try:
                self.cmd("close")
                self.p.stdin.write("quit\n")
                self.p.stdin.flush()
            except (BrokenPipeError, RuntimeError):
                pass
            self.p.wait(timeout=20)


def fetch(remote, name, w, h, scale=2):
    from PIL import Image
    os.makedirs(OUT, exist_ok=True)
    raw = os.path.join(OUT, name + ".rgba")
    subprocess.run(["scp", "-q"] + SSH[1:] + ["%s:%s" % (PHONE, remote), raw],
                   check=True, timeout=60)
    im = Image.frombytes("RGBA", (w, h), open(raw, "rb").read()).convert("RGB")
    os.remove(raw)
    im.resize((w // scale, h // scale)).save(os.path.join(OUT, name + ".png"))
    return im


def changed(a, b, box):
    """Did the region (desktop pixels) change noticeably between two shots?"""
    from PIL import ImageChops
    diff = ImageChops.difference(a.crop(box), b.crop(box)).convert("L")
    moved = sum(diff.histogram()[24:])
    return moved > (box[2] - box[0]) * (box[3] - box[1]) * 0.01


def item(state, name):
    for it in state["items"]:
        if it["name"] == name:
            return it
    return None


def centre(it):
    return int(it["x"] + it["w"] / 2), int(it["y"] + it["h"] / 2)


def windows(state, app_id=None):
    return [w for w in state["windows"] if app_id is None or w["appId"] == app_id]


def wait_window(d, app_id, timeout=10.0):
    """First window of the app; returns (window, seconds) or (None, timeout)."""
    t0 = time.time()
    while time.time() - t0 < timeout:
        wins = windows(d.state(), app_id)
        if wins:
            return wins[0], time.time() - t0
        d.wait(150)
    return None, timeout


def app_id(d, prefix):
    return next((a["appId"] for a in d.state()["apps"] if a["appId"].startswith(prefix)), None)


# --- the phone and the logs ---------------------------------------------------------

KEYS = {c: code for c, code in zip("qwertyuiop", range(16, 26))}
KEYS.update({c: code for c, code in zip("asdfghjkl", range(30, 39))})
KEYS.update({c: code for c, code in zip("zxcvbnm", range(44, 51))})
KEYS.update({str(i): 1 + i for i in range(1, 10)})
KEYS.update({"0": 11, "-": 12, " ": 57, ".": 52, "/": 53})
ENTER, ESC, ALT, SUPER, TAB, F4 = 28, 1, 56, 125, 15, 62
CTRL, SHIFT = 29, 42


def type_text(d, text):
    for ch in text:
        d.key(KEYS[ch])
        d.wait(25)


def deskshell_unit():
    if INSTANCE == "test":
        return "deskshell-test2"
    for unit in ("deskshell", "deskshell-test"):
        if sh("systemctl --user is-active %s" % unit).strip() == "active":
            return unit
    return "deskshell"


def unit_pid(unit):
    try:
        return int(sh("systemctl --user show -p MainPID --value %s" % unit).strip() or 0)
    except ValueError:
        return 0


def lomiri_pid():
    return sh("pgrep -x lomiri").strip()


def cpu_ticks(pid, seconds=3):
    out = sh('a=$(awk "{print \\$14+\\$15}" /proc/%d/stat); sleep %d; '
             'b=$(awk "{print \\$14+\\$15}" /proc/%d/stat); echo $((b-a))'
             % (pid, seconds, pid), timeout=seconds + 20)
    try:
        return int(out.strip())
    except ValueError:
        return -1


def close_apps():
    sh("systemctl --user stop 'deskshell-app-*' 2>/dev/null; sleep 1")


def viewers():
    """Browsers connected to deskstream right now (its local API); None when
    that cannot be told -- callers must then assume somebody is there."""
    out = sh("python3 - <<'EOF'\n"
             "import json, urllib.request\n"
             "t = open('/run/deskstream/ui-token').read().strip()\n"
             "r = urllib.request.Request('http://127.0.0.1:8444/local/status',"
             " headers={'Authorization': 'Bearer ' + t})\n"
             "print(len(json.load(urllib.request.urlopen(r, timeout=3))['viewers']))\n"
             "EOF")
    try:
        return int(out.strip())
    except ValueError:
        return None


# Known messages from the stock system, not ours: Messages asking libertine
# (no AppArmor rule for it on the phone either).
DENIED_NOISE = ("com.lomiri.libertine",)


def crashes_since(t):
    """App or desktop processes killed by a signal since t (not our stops)."""
    out = sh("journalctl --user --since %s --no-pager -q -o cat "
             "-u 'deskshell*' -u 'deskshell-app-*'" % quote(t), check=True)
    bad = []
    for line in out.splitlines():
        if ("code=killed" in line or "code=dumped" in line) and \
                "status=9/" not in line and "status=15/" not in line:
            bad.append(line[:140])
    return bad


def denials_since(t):
    out = root("journalctl -k --since %s --no-pager -q -o cat" % quote(t), check=True)
    return [l[:160] for l in out.splitlines()
            if 'apparmor="DENIED"' in l and not any(n in l for n in DENIED_NOISE)]


STATE = {}


def common_checks(t, label):
    crashed = crashes_since(t)
    check(not crashed, "%s: nothing crashed%s" % (label, "" if not crashed else ": " + "; ".join(crashed[:3])))
    denied = denials_since(t)
    check(not denied, "%s: no AppArmor denials%s" % (label, "" if not denied else ": " + denied[0]))
    pid = unit_pid(STATE["unit"])
    check(pid == STATE["desk_pid"], "%s: deskshell not restarted (pid %s, was %s)"
          % (label, pid, STATE["desk_pid"]))
    lp = lomiri_pid()
    check(lp == STATE["lomiri_pid"], "%s: phone shell not restarted (pid %s, was %s)"
          % (label, lp, STATE["lomiri_pid"]))


# --- scenarios ------------------------------------------------------------------------

def scenario_menu():
    """The Ubuntu button, the panel button and Super open/close the app menu."""
    print("menu")
    t = now()
    close_apps()
    d = Desk()
    s = d.state()
    menu = lambda: item(d.state(), "appMenu")["visible"]
    check(not menu(), "menu closed at the start")
    d.click(*centre(item(s, "dockAppsButton")))
    check(menu(), "the dock's Ubuntu button opens the menu")
    d.key(ESC, 400)
    check(not menu(), "Esc closes it")
    d.click(*centre(item(s, "appMenuButton")))
    check(menu(), "the panel button opens it")
    d.key(SUPER, 400)
    check(not menu(), "Super closes it")
    d.key(SUPER, 400)
    check(menu(), "Super opens it")
    type_text(d, "calc")
    d.key(ENTER)
    win, secs = wait_window(d, app_id(d, "calculator."))
    check(win is not None, "search + Enter starts Calculator (%.1f s)" % secs)
    check(not menu(), "the menu closed after launching")
    d.close()
    close_apps()
    common_checks(t, "menu")


def scenario_dock():
    """Dock: start, then minimise/restore the same window; no second copy."""
    print("dock")
    t = now()
    close_apps()
    d = Desk()
    app = "lomiri-system-settings"
    icon = item(d.state(), "dock-" + app)
    if not check(icon is not None, "Settings is pinned in the dock"):
        d.close()
        return
    d.click(*centre(icon))
    win, secs = wait_window(d, app)
    check(win is not None, "click starts Settings (window after %.1f s)" % secs)
    d.wait(1500)
    d.click(*centre(icon))
    s = d.state()
    check(len(windows(s, app)) == 1 and windows(s, app)[0]["minimized"],
          "second click minimises it, no second copy")
    d.click(*centre(icon))
    s = d.state()
    w = windows(s, app)
    check(len(w) == 1 and not w[0]["minimized"] and w[0]["focused"],
          "third click restores and focuses it")
    known = {"dock-" + a["appId"] for a in s["apps"]}
    stray = [i["name"] for i in s["items"] if i["name"].startswith("dock-") and i["name"] not in known]
    check(not stray, "no unknown dock icons%s" % ("" if not stray else ": " + ", ".join(stray)))
    d.close()
    close_apps()
    common_checks(t, "dock")


def scenario_input():
    """Typing reaches the focused app; the wheel scrolls."""
    print("input")
    t = now()
    close_apps()
    d = Desk()
    term = app_id(d, "terminal.")
    if not check(term is not None, "Terminal installed"):
        d.close()
        return
    nonce = str(int(time.time()) % 100000)
    sh("rm -f ~/desktest-kb-*")
    d.cmd("launch " + term)
    win, _ = wait_window(d, term)
    if check(win is not None, "Terminal window"):
        d.wait(2500)  # the shell prompt
        d.click(int(win["x"] + win["w"] / 2), int(win["y"] + win["h"] / 2))
        type_text(d, "touch desktest-kb-" + nonce)
        d.key(ENTER, 1500)
        check(sh("ls ~/desktest-kb-%s 2>/dev/null" % nonce).strip() != "",
              "typed command ran in Terminal")
        sh("rm -f ~/desktest-kb-*")
    d.cmd("launch lomiri-system-settings")
    win, _ = wait_window(d, "lomiri-system-settings")
    if check(win is not None, "Settings window"):
        d.wait(2000)
        win = windows(d.state(), "lomiri-system-settings")[0]
        x, y = int(win["x"] + win["w"] * 0.2), int(win["y"] + win["h"] * 0.6)
        d.move(x, y)
        d.wait(300)
        a = d.shot("in-0")
        d.cmd("wheel 0 5")
        d.wait(1000)
        b = d.shot("in-1")
        box = (int(win["x"]), int(win["y"] + 60), int(win["x"] + win["w"] * 0.45),
               int(win["y"] + win["h"] - 10))
        check(changed(a, b, box), "the wheel scrolls Settings")
    d.close()
    close_apps()
    common_checks(t, "input")


def scenario_windows():
    """Move, resize, maximise, Alt+Tab, Alt+F4."""
    print("windows")
    t = now()
    close_apps()
    d = Desk()
    d.cmd("launch lomiri-system-settings")
    w0, _ = wait_window(d, "lomiri-system-settings")
    calc = app_id(d, "calculator.")
    d.cmd("launch " + calc)
    c0, _ = wait_window(d, calc)
    if not check(w0 is not None and c0 is not None, "two windows open"):
        d.close()
        close_apps()
        return
    d.wait(1500)
    c0 = windows(d.state(), calc)[0]
    tx, ty = int(c0["x"] + c0["w"] / 2), int(c0["y"] + 12)
    d.drag(tx, ty, tx + 200, ty + 100)
    c1 = windows(d.state(), calc)[0]
    check(abs(c1["x"] - c0["x"] - 200) < 8 and abs(c1["y"] - c0["y"] - 100) < 8,
          "title bar drag moves the window (%d,%d -> %d,%d)" % (c0["x"], c0["y"], c1["x"], c1["y"]))
    bx, by = int(c1["x"] + c1["w"] - 3), int(c1["y"] + c1["h"] - 3)
    d.drag(bx, by, bx + 150, by + 80)
    c2 = windows(d.state(), calc)[0]
    check(c2["w"] > c1["w"] + 100 and c2["h"] > c1["h"] + 50,
          "corner drag resizes it (%dx%d -> %dx%d)" % (c1["w"], c1["h"], c2["w"], c2["h"]))
    d.wait(1500)
    c2b = windows(d.state(), calc)[0]
    check((c2b["x"], c2b["y"], c2b["w"], c2b["h"]) == (c2["x"], c2["y"], c2["w"], c2["h"]),
          "geometry stays put after the resize (client agreed)")
    tx, ty = int(c2["x"] + c2["w"] / 2), int(c2["y"] + 12)
    d.click(tx, ty, settle=60)
    d.click(tx, ty, settle=1200)
    c3 = windows(d.state(), calc)[0]
    check(c3["maximized"] and c3["w"] > W * 0.8, "double click on the title maximises it")
    before = [w["appId"] for w in d.state()["windows"] if w["focused"]]
    d.combo(ALT, TAB)
    after = [w["appId"] for w in d.state()["windows"] if w["focused"]]
    check(after and before != after, "Alt+Tab moves the focus (%s -> %s)" % (before, after))
    d.combo(ALT, F4, settle=2000)
    left = [w["appId"] for w in d.state()["windows"]]
    check(len(left) == 1 and after and after[0] not in left, "Alt+F4 closes the focused window")
    d.close()
    close_apps()
    common_checks(t, "windows")


def launch_to_content(since, app):
    """deskshell's own timing (ms timestamps it logs at launch and at the
    window's first content), finer than polling over ssh."""
    out = sh("journalctl --user -u %s --since %s --no-pager -q -o cat"
             % (STATE["unit"], quote(since)), check=True)
    start = end = None
    for line in out.splitlines():
        if ("launch %s at " % app) in line and start is None:
            start = int(line.split(" at ")[1].split()[0])
        if ("first content %s at " % app) in line and end is None:
            end = int(line.split(" at ")[1].split()[0])
    if start and end and end >= start:
        return (end - start) / 1000.0
    return None


def scenario_apps():
    """Every installed app shows its content and keeps running."""
    print("apps")
    t = now()
    close_apps()
    d = Desk()
    # Android's apps have their own scenario (the first one boots Android).
    apps = [a for a in d.state()["apps"] if not a.get("android")]
    for a in apps:
        t_app = now()
        t0 = time.time()
        d.cmd("launch " + a["appId"])
        content = None
        while time.time() - t0 < 12:
            wins = windows(d.state(), a["appId"])
            if wins and wins[0]["hasContent"]:
                content = time.time() - t0
                break
            d.wait(100)
        if not check(content is not None, "%s: draws its window" % a["name"]):
            close_apps()
            continue
        precise = launch_to_content(t_app, a["appId"])
        if precise is not None:
            content = precise
        check(content < 2.5, "%s: first content in %.2f s (want < 2.5)" % (a["name"], content))
        d.wait(10000)
        crashed = crashes_since(t_app)
        alive = windows(d.state(), a["appId"])
        check(alive and not crashed, "%s: still running after 10 s%s"
              % (a["name"], "" if not crashed else ": " + crashed[0]))
        close_apps()
    d.close()
    common_checks(t, "apps")


def scenario_perf():
    """Frame rate while dragging, click latency, idle cost."""
    print("perf")
    t = now()
    close_apps()
    d = Desk()
    d.cmd("launch lomiri-system-settings")
    w, _ = wait_window(d, "lomiri-system-settings")
    if not check(w is not None, "Settings window"):
        d.close()
        return
    d.wait(1500)
    w = windows(d.state(), "lomiri-system-settings")[0]
    x, y = int(w["x"] + w["w"] / 2), int(w["y"] + 12)
    d.move(x, y)
    d.wait(100)
    d.cmd("down 0")
    f0, t0 = d.frames(), time.time()
    for i in range(150):
        d.move(x + (i % 50) * 6, y + (i % 30) * 4)
        d.wait(10)
    fps = (d.frames() - f0) / (time.time() - t0)
    d.cmd("up 0")
    check(fps >= 50, "dragging a window: %.0f frames/s (want >= 50)" % fps)
    button = centre(item(d.state(), "dockAppsButton"))
    lat = []
    for _ in range(3):
        lat.append(d.latency(*button))   # opens the menu
        d.key(ESC, 400)
    lat = [v for v in lat if v >= 0]
    check(lat and max(lat) < 100, "click to first frame: %s ms (want < 100)" % lat)
    d.wait(1000)
    f0 = d.frames()
    d.wait(3000)
    idle = d.frames() - f0
    check(idle <= 2, "nothing changes, nothing drawn: %d frames in 3 s" % idle)
    ticks = cpu_ticks(STATE["desk_pid"], 3)
    check(0 <= ticks < 15, "deskshell idle while watched: %d ticks/3 s" % ticks)
    d.close()
    close_apps()
    common_checks(t, "perf")


PHONE_SETTINGS = "lomiri-app-launch--application-legacy--lomiri-system-settings--.service"


def phone_shot(name):
    """The phone's screen (as the system compositor shows it)."""
    remote = "%s/%s.rgba" % (REMOTE, name)
    root("GLIBC_TUNABLES=glibc.rtld.optional_static_tls=4096000 timeout 10 mirscreencast "
         "-m /run/mir_socket -r 0 0 1080 2400 -s 540 1200 -n 1 -f %s >/dev/null 2>&1; "
         "chmod 644 %s" % (remote, remote), check=True)
    return fetch(remote, name, 540, 1200, scale=1)


def scenario_phone():
    """The phone is untouched while the desktop works, and opens apps itself."""
    print("phone")
    t = now()
    lp = int(STATE["lomiri_pid"])
    base = cpu_ticks(lp, 3)
    d = Desk()
    d.cmd("launch lomiri-system-settings")
    w, _ = wait_window(d, "lomiri-system-settings")
    if w:
        tx, ty = int(w["x"] + w["w"] / 2), int(w["y"] + 12)
        d.drag(tx, ty, tx + 300, ty + 200)
    during = cpu_ticks(lp, 3)
    check(during <= base + 15, "phone shell CPU unchanged (%d -> %d ticks/3 s)" % (base, during))
    # The phone itself: its own Settings opens on its own screen meanwhile.
    sh("systemctl --user stop %s 2>/dev/null; sleep 1" % PHONE_SETTINGS)
    sh("lomiri-url-dispatcher settings:///system/about >/dev/null 2>&1")
    up = False
    for _ in range(20):
        time.sleep(0.5)
        if sh("systemctl --user is-active %s" % PHONE_SETTINGS).strip() == "active":
            up = True
            break
    check(up, "an app opens on the phone while the desktop runs")
    # The display may have timed out during the run: a black picture would
    # say nothing. Wake it, as the power key does.
    screen_power("on")
    time.sleep(3)
    shot = phone_shot("phone-screen")
    lo, hi = shot.convert("L").getextrema()
    check(hi - lo > 40, "the phone's screen shows something (contrast %d)" % (hi - lo))
    sh("systemctl --user stop %s 2>/dev/null" % PHONE_SETTINGS)
    d.close()
    close_apps()
    common_checks(t, "phone")


def scenario_reconnect():
    """20 viewers come and go: no leaks, the desktop keeps working."""
    print("reconnect")
    t = now()
    pid = STATE["desk_pid"]
    fds = lambda: int(sh("ls /proc/%d/fd | wc -l" % pid).strip() or 0)
    rss = lambda: int(sh("awk '/VmRSS/{print $2}' /proc/%d/status" % pid).strip() or 0)
    f0, r0 = fds(), rss()
    for i in range(20):
        d = Desk()
        d.wait(300 + 100 * (i % 4))
        d.close()
    d = Desk()
    check(d.state()["streaming"], "the desktop streams after 20 reconnects")
    d.close()
    f1, r1 = fds(), rss()
    check(f1 <= f0 + 4, "file descriptors stable (%d -> %d)" % (f0, f1))
    check(r1 <= r0 + 8192, "memory stable (%d -> %d KiB)" % (r0, r1))
    common_checks(t, "reconnect")


def scenario_lifecycle():
    """deskshell killed mid-session comes back by itself; a stop is clean."""
    print("lifecycle")
    t = now()
    unit = STATE["unit"]
    if unit != "deskshell":
        check(False, "lifecycle needs the real user service (unit deskshell), not %s" % unit)
        return
    close_apps()
    d = Desk()
    d.cmd("launch lomiri-system-settings")
    wait_window(d, "lomiri-system-settings")
    old = unit_pid(unit)
    sh("kill -9 %d" % old)
    time.sleep(0.5)
    r = d.cmd("frames")
    check(r.startswith("err"), "the streamer notices the desktop went away (%s)" % r)
    d.close()
    new = 0
    for _ in range(20):
        time.sleep(0.5)
        new = unit_pid(unit)
        if new and new != old and sh("systemctl --user is-active %s" % unit).strip() == "active":
            break
    check(new and new != old, "systemd started a new deskshell (pid %d -> %d)" % (old, new))
    time.sleep(2)
    d = Desk()
    s = d.state()
    check(s["streaming"] and not s["windows"], "a fresh desktop streams again, no stale windows")
    d.cmd("launch lomiri-system-settings")
    w, _ = wait_window(d, "lomiri-system-settings")
    check(w is not None, "apps start on the new desktop")
    d.close()
    close_apps()
    left = sh("systemctl --user list-units --plain --no-legend 'deskshell-app-*' | grep -c running").strip()
    check(left in ("", "0"), "no app units left running (%s)" % (left or "0"))
    # A normal stop: clean, not "failed".
    sh("systemctl --user stop %s" % unit)
    state = sh("systemctl --user is-failed %s" % unit).strip()
    check(state == "inactive", "systemctl stop is a clean exit (%s)" % state)
    sh("systemctl --user start %s; sleep 4" % unit)
    STATE["desk_pid"] = unit_pid(unit)
    check(STATE["desk_pid"] > 0, "started again (pid %d)" % STATE["desk_pid"])
    # The kill above (status 9) is already ignored; apps on the killed
    # desktop die with it (their display is gone) -- only those are excused.
    crashed = [c for c in crashes_since(t) if not c.startswith("deskshell-app-")]
    check(not crashed, "lifecycle: nothing else crashed%s" % ("" if not crashed else ": " + crashed[0]))
    lp = lomiri_pid()
    check(lp == STATE["lomiri_pid"], "lifecycle: phone shell not restarted")


def scenario_phoneapp():
    """An app already open on the phone: the desktop asks, and can move it here."""
    print("phoneapp")
    t = now()
    close_apps()
    sh("systemctl --user stop %s 2>/dev/null; sleep 1" % PHONE_SETTINGS)
    sh("lomiri-url-dispatcher settings:///system/about >/dev/null 2>&1")
    for _ in range(20):
        time.sleep(0.5)
        if sh("systemctl --user is-active %s" % PHONE_SETTINGS).strip() == "active":
            break
    d = Desk()
    dialog = lambda: item(d.state(), "phoneDialog")["visible"]
    d.cmd("launch lomiri-system-settings")
    d.wait(1500)
    check(dialog(), "launching Settings open on the phone asks first")
    check(not windows(d.state(), "lomiri-system-settings"), "no window appeared yet")
    d.click(*centre(item(d.state(), "phoneDialogCancel")))
    check(not dialog(), "Cancel closes the question")
    check(sh("systemctl --user is-active %s" % PHONE_SETTINGS).strip() == "active",
          "Cancel leaves the phone's copy alone")
    d.cmd("launch lomiri-system-settings")
    d.wait(1500)
    d.click(*centre(item(d.state(), "phoneDialogMove")))
    win, secs = wait_window(d, "lomiri-system-settings", timeout=12)
    check(win is not None, "Move here: Settings opens on the desktop (%.1f s)" % secs)
    check(sh("systemctl --user is-active %s" % PHONE_SETTINGS).strip() != "active",
          "and is closed on the phone")
    d.close()
    close_apps()
    # The phone's copy was stopped by us (status 15/TERM is not a crash).
    common_checks(t, "phoneapp")


def scenario_contenthub():
    """A desktop app asks content-hub for a picture: the source app opens here, not on the phone."""
    print("contenthub")
    t = now()
    close_apps()
    d = Desk()
    gallery = app_id(d, "gallery.")
    sh("systemctl --user stop 'lomiri-app-launch--application-click--gallery*' "
       "'lomiri-app-launch--application-legacy--lomiri-messaging-app--.service' 2>/dev/null")
    if item(d.state(), "phoneDialog")["visible"]:
        d.key(ESC, 300)
    screen_power("on")
    time.sleep(1.5)
    phone_before = phone_shot("hub-phone-0")
    d.cmd("launch lomiri-messaging-app")
    w, _ = wait_window(d, "lomiri-messaging-app")
    if not check(w is not None, "Messages runs on the desktop"):
        d.close()
        return
    d.wait(1500)
    # What Messages does for "attach a picture": create the transfer, start it.
    out = sh("gdbus call --session --dest com.lomiri.content.dbus.Service --object-path / "
             "--method com.lomiri.content.dbus.Service.CreateImportFromPeer "
             "'%s' lomiri-messaging-app pictures" % gallery, check=True)
    path = out.split("'")[1]
    sh("gdbus call --session --dest com.lomiri.content.dbus.Service --object-path %s "
       "--method com.lomiri.content.dbus.Transfer.Start >/dev/null" % path, check=True)
    win, secs = wait_window(d, gallery, timeout=15)
    check(win is not None, "Gallery opens on the desktop (%.1f s)" % secs)
    on_phone = sh("systemctl --user list-units --plain --no-legend --state=running "
                  "'lomiri-app-launch--application-click--gallery*' | wc -l").strip()
    check(on_phone == "0", "and not on the phone (%s copies there)" % on_phone)
    # When the transfer ends, content-hub goes back to the asker through the
    # phone's launcher: that copy must not stay on the phone.
    sh("timeout 10 lomiri-app-launch lomiri-messaging-app >/dev/null 2>&1; sleep 4")
    msg_phone = sh("systemctl --user list-units --plain --no-legend --state=running "
                   "'lomiri-app-launch--application-legacy--lomiri-messaging-app--.service' | wc -l").strip()
    check(msg_phone == "0", "back to Messages: no copy left on the phone (%s)" % msg_phone)
    w = windows(d.state(), "lomiri-messaging-app")
    check(w and w[0]["focused"], "the desktop's Messages is raised")
    # Lomiri on the phone must not keep a starting splash of the Gallery it
    # saw start there (stopped too early, it never learns that it ended).
    screen_power("on")
    time.sleep(2)
    phone_after = phone_shot("hub-phone-1")
    check(not changed(phone_before, phone_after, (0, 60, 540, 1200)),
          "the phone's screen is as before (no app or splash left on it)")
    d.close()
    close_apps()
    common_checks(t, "contenthub")


def screen_power(mode):
    """The phone's display on/off as the power key does (reason 1: power key)."""
    sh("gdbus call --system --dest com.canonical.Unity.Screen --object-path "
       "/com/canonical/Unity/Screen --method com.canonical.Unity.Screen.setScreenPowerMode "
       "%s 1 >/dev/null" % mode, check=True)


def suspends_since(t):
    out = root("journalctl -k --since %s --no-pager -q -o cat" % quote(t), check=True)
    return [l for l in out.splitlines() if "PM: suspend entry" in l or "Freezing user space" in l]


def scenario_locked():
    """Screen off and locked on the phone: the PC desktop keeps working, no sleep."""
    print("locked")
    t = now()
    close_apps()
    d = Desk()
    d.cmd("launch lomiri-system-settings")
    w, _ = wait_window(d, "lomiri-system-settings")
    if not check(w is not None, "Settings window"):
        d.close()
        return
    def drag_fps(i):
        w = windows(d.state(), "lomiri-system-settings")[0]
        x, y = int(w["x"] + w["w"] / 2), int(w["y"] + 12)
        f0, t0 = d.frames(), time.time()
        d.drag(x, y, x + (60 if i % 2 == 0 else -60), y + 20, steps=30)
        return (d.frames() - f0) / (time.time() - t0)
    # The same drag with the screen on is the yardstick (this drag is paced
    # by deskctl's round trips, not by the desktop).
    base = min(drag_fps(i) for i in range(2))
    screen_power("off")
    worst = None
    for i in range(6):          # a minute with the screen off
        d.wait(8000)
        fps = drag_fps(i)
        worst = fps if worst is None else min(worst, fps)
    check(worst is not None and worst >= 0.8 * base, "screen off: the desktop keeps drawing "
          "(worst %.0f frames/s while dragging, %.0f with the screen on)" % (worst or 0, base))
    sl = suspends_since(t)
    check(not sl, "the phone did not go to sleep while the desktop was in use%s"
          % ("" if not sl else ": " + sl[0]))
    screen_power("on")
    time.sleep(2)
    shot = phone_shot("locked-phone")
    lo, hi = shot.convert("L").getextrema()
    check(hi - lo > 40, "screen back on (lock screen shown, contrast %d)" % (hi - lo))
    d.cmd("launch " + app_id(d, "calculator."))
    c, _ = wait_window(d, app_id(d, "calculator."))
    check(c is not None, "apps still start on the desktop while the phone is locked")
    d.close()
    close_apps()
    common_checks(t, "locked")


def scenario_cursor():
    """The viewer's pointer follows the desktop: resize arrows, the apps' own cursors."""
    print("cursor")
    t = now()
    close_apps()
    d = Desk()
    cur = lambda: d.cmd("cursor").split(" ", 2)[2]
    d.move(1700, 900)
    d.wait(300)
    check(cur() == "default", "over the desktop: the normal arrow (%s)" % cur()[:30])
    d.cmd("launch " + app_id(d, "terminal."))
    w, _ = wait_window(d, app_id(d, "terminal."))
    if not check(w is not None, "Terminal window"):
        d.close()
        return
    d.wait(2500)
    w = windows(d.state(), app_id(d, "terminal."))[0]
    d.move(int(w["x"] + w["w"] - 2), int(w["y"] + w["h"] / 2))
    d.wait(300)
    check(cur() == "ew-resize", "on the window's right edge: resize arrows (%s)" % cur()[:30])
    d.move(int(w["x"] + w["w"] - 2), int(w["y"] + w["h"] - 2))
    d.wait(300)
    check(cur() in ("nwse-resize", "nesw-resize"), "on its corner: diagonal arrows (%s)" % cur()[:30])
    d.move(int(w["x"] + w["w"] / 2), int(w["y"] + w["h"] / 2))
    d.wait(800)
    c = cur()
    check(c.startswith("url(data:image/png"), "over the app: the app's own cursor (%s)" % c[:30])
    d.close()
    close_apps()
    common_checks(t, "cursor")


def scenario_clipboard():
    """Clipboard both ways: the viewer's text pastes into an app; an app's copy reaches the viewer."""
    print("clipboard")
    t = now()
    close_apps()
    d = Desk()
    term = app_id(d, "terminal.")
    d.cmd("launch " + term)
    win, _ = wait_window(d, term)
    if not check(win is not None, "Terminal window"):
        d.close()
        return
    d.wait(2500)
    win = windows(d.state(), term)[0]
    d.click(int(win["x"] + win["w"] / 2), int(win["y"] + win["h"] / 2))
    nonce = str(int(time.time()) % 100000)
    sh("rm -f ~/desktest-clip-*")
    # viewer -> desktop: Ctrl+Shift+V pastes a command; Enter runs it
    d.cmd("clip touch desktest-clip-" + nonce)
    d.wait(300)
    d.cmd("keydown %d" % CTRL)
    d.combo(SHIFT, KEYS["v"], settle=800)
    d.cmd("keyup %d" % CTRL)
    d.key(ENTER, 1500)
    check(sh("ls ~/desktest-clip-%s 2>/dev/null" % nonce).strip() != "",
          "text from the viewer pasted into Terminal")
    sh("rm -f ~/desktest-clip-*")
    # modifiers reach the app: Shift+letter is uppercase
    type_text(d, "touch desktest-clip-")
    d.cmd("keydown %d" % SHIFT)
    d.key(KEYS["q"])
    d.cmd("keyup %d" % SHIFT)
    d.key(ENTER, 1500)
    check(sh("ls ~/desktest-clip-Q 2>/dev/null").strip() != "", "Shift reaches the app (uppercase)")
    sh("rm -f ~/desktest-clip-*")
    # desktop -> viewer: select the screen (drag) and Ctrl+Shift+C
    type_text(d, "echo copy" + nonce)
    d.key(ENTER, 800)
    d.drag(int(win["x"] + 8), int(win["y"] + 90), int(win["x"] + win["w"] - 20),
           int(win["y"] + win["h"] - 20))
    d.cmd("keydown %d" % CTRL)
    d.combo(SHIFT, KEYS["c"], settle=1000)
    d.cmd("keyup %d" % CTRL)
    got = d.cmd("copied").split(" ", 2)[2]
    check(("copy" + nonce) in got, "text copied in Terminal reached the viewer (%s)" % got[:40])
    d.close()
    close_apps()
    common_checks(t, "clipboard")


def scenario_sound():
    """The apps' sound goes to the desktop's own sink and to the viewer, not to the phone's speaker."""
    print("sound")
    t = now()
    close_apps()
    sinks = sh("pactl list short sinks", check=True)
    check("\tdeskshell\t" in sinks, "the desktop's sink exists")
    check(sh("pactl get-default-sink").strip() != "deskshell",
          "the phone's own output stays the default")
    d = Desk()
    count = lambda: int(d.cmd("audio").split()[2])
    d.wait(1500)
    a0 = count()
    sh("paplay --device=deskshell /usr/share/sounds/lomiri/notifications/LowBattery.ogg",
       timeout=30)
    d.wait(500)
    a1 = count()
    check(a1 - a0 > 20, "a sound in the desktop's sink reaches the viewer (%d packets)" % (a1 - a0))
    d.wait(1500)
    a2 = count()
    d.wait(1500)
    check(count() == a2, "silence is not sent")
    term = app_id(d, "terminal.")
    d.cmd("launch " + term)
    win, _ = wait_window(d, term)
    pid = sh("systemctl --user show -p MainPID --value $(systemctl --user list-units "
             "--plain --no-legend 'deskshell-app-*' | awk '{print $1}' | head -1)").strip()
    env = sh("tr '\\0' '\\n' < /proc/%s/environ 2>/dev/null" % pid) if pid not in ("", "0") else ""
    check("PULSE_SINK=deskshell" in env, "apps on the desktop play into its sink")
    d.close()
    close_apps()
    common_checks(t, "sound")


def scenario_sysmon():
    """The system monitor window: opens from the panel, shows live load, costs little, closes."""
    print("sysmon")
    t = now()
    close_apps()
    d = Desk()
    st = d.state()
    btn = item(st, "sysmonButton")
    if not check(btn is not None, "the panel has the system monitor button"):
        d.close()
        return
    d.click(*centre(btn), settle=800)
    st = d.state()
    win = item(st, "systemMonitor")
    check(win is not None and win["visible"], "the button opens the window")
    d.wait(3500)
    sm = d.state().get("sysmon", {})
    check(sm.get("active"), "it samples while open")
    check(0 <= sm.get("cpu", -1) <= 100, "CPU load %.0f %%" % sm.get("cpu", -1))
    check(len(sm.get("cores", [])) == 8, "8 cores (%s)" % [round(c) for c in sm.get("cores", [])])
    check(6000 < sm.get("memTotalMB", 0) < 9000 and 0 < sm.get("memUsedMB", 0) < sm.get("memTotalMB", 0),
          "memory %.0f of %.0f MB" % (sm.get("memUsedMB", 0), sm.get("memTotalMB", 0)))
    check(0 <= sm.get("gpu", -1) <= 100, "GPU load %.0f %%" % sm.get("gpu", -1))
    check(15 < sm.get("cpuTempC", -1) < 100, "CPU temperature %.1f C" % sm.get("cpuTempC", -1))
    print("  (one sample costs %.1f ms)" % sm.get("sampleMs", -1))
    check(len(sm.get("historyCpu", [])) >= 2, "the graph fills (%d samples)" % len(sm.get("historyCpu", [])))
    shot = d.shot("sysmon")
    # Load two cores for a few seconds: the numbers must see it.
    sh("timeout 5 sh -c 'yes > /dev/null & yes > /dev/null & wait' >/dev/null 2>&1 &")
    d.wait(3500)
    sm = d.state().get("sysmon", {})
    names = [p["name"] for p in sm.get("top", [])]
    check(sm.get("cpu", 0) > 15, "under load the CPU graph rises (%.0f %%)" % sm.get("cpu", 0))
    check("yes" in names, "and the busy processes are listed (%s)" % names[:4])
    d.wait(2500)
    # What the open window costs the desktop (sampling + redraw), idle.
    pid = unit_pid(STATE["unit"])
    open_cost = cpu_ticks(pid, 5)
    close = item(d.state(), "sysmonClose")
    if check(close is not None, "the window has a close button"):
        d.click(*centre(close), settle=800)
    st = d.state()
    win = item(st, "systemMonitor")
    check(win is None or not win["visible"], "the close button closes it")
    d.wait(1500)
    check(not d.state().get("sysmon", {}).get("active"), "no sampling once closed")
    closed_cost = cpu_ticks(pid, 5)
    check(open_cost - closed_cost < 60, "cost of the open window: %d vs %d ticks/5 s"
          % (open_cost, closed_cost))
    d.close()
    close_apps()
    common_checks(t, "sysmon")



def android_sinks():
    """{sink-input index: sink name} of Android's streams (PulseAudio)."""
    names = {}
    for line in sh("pactl list sinks short").splitlines():
        f = line.split()
        if len(f) > 1:
            names[f[0]] = f[1]
    out, index, sink = {}, None, None
    for line in sh("pactl list sink-inputs").splitlines():
        line = line.strip()
        if line.startswith("Sink Input #"):
            index, sink = line[len("Sink Input #"):], None
        elif line.startswith("Sink:"):
            sink = names.get(line.split()[1], line.split()[1])
        elif line == 'application.name = "Waydroid"' and index:
            out[index] = sink
    return out


def scenario_android():
    """Android (Waydroid) on the desktop: boots for the first app, more apps
    open quickly, its sound goes to the desktop's sink, idle cost is small."""
    print("android")
    t = now()
    if "Vendor type" not in sh("waydroid status 2>&1"):
        check(False, "android: Waydroid is set up (waydroid init)")
        return
    close_apps()
    sh("systemctl --user stop deskshell-android 2>/dev/null; waydroid session stop >/dev/null 2>&1; true")
    d = Desk()
    apps = {a["appId"]: a for a in d.state()["apps"] if a.get("android")}
    check("Waydroid" in apps, "android: in the menu (%d Android entries)" % len(apps))
    calc = "waydroid.com.android.calculator2"
    if calc not in apps:
        # Waydroid writes the app entries when Android first starts.
        d.cmd("launch Waydroid")
        wait_window(d, "Waydroid", 45)
        d.wait(5000)
        apps = {a["appId"]: a for a in d.state()["apps"] if a.get("android")}
        sh("systemctl --user stop deskshell-android; waydroid session stop >/dev/null 2>&1; true")
    check(calc in apps, "android: its apps are in the menu")
    # Two apps at once while Android boots: one start, both open (the
    # last one is shown: Android has one window at a time).
    settings = "waydroid.com.android.settings"
    t0 = time.time()
    d.cmd("launch " + calc)
    d.cmd("launch " + settings)
    w, s = wait_window(d, settings, 45)
    while w and not w["hasContent"] and time.time() - t0 < 45:
        d.wait(200)
        w = (windows(d.state(), settings) or [None])[0]
    check(w and w["hasContent"], "android: cold start of two apps, Settings drawn in %.1f s (want < 45)"
          % (time.time() - t0))
    log = sh("journalctl --user -u %s --since %s --no-pager -o cat" % (STATE["unit"], quote(t)))
    check("Failed to start transient" not in log and log.count("Android session for") == 1,
          "android: one session start for the two launches")
    t0 = time.time()
    d.cmd("launch " + calc)
    w, s = wait_window(d, calc, 15)
    check(w is not None and s < 6, "android: another app window in %.1f s (want < 6)" % s)
    d.cmd("launch Waydroid")
    w, s = wait_window(d, "Waydroid", 15)
    check(w is not None, "android: whole Android UI window in %.1f s" % s)
    d.wait(3000)
    # (Waydroid makes it writable again after a start; it stays hidden.)
    entry = sh("cat ~/.local/share/applications/Waydroid.desktop")
    check("NoDisplay=true" in entry, "android: Waydroid's own launcher stays hidden on the phone")
    zone = sh("timedatectl show -p Timezone --value").strip()
    andzone = root("waydroid shell -- getprop persist.sys.timezone").strip()
    check(zone and andzone == zone, "android: clock in the phone's zone (%s / %s)" % (andzone, zone))
    # Nothing audible on the phone: its speaker is muted while the test tone
    # plays (PulseAudio may first open the stream where Android played last).
    speaker = sh("pactl get-default-sink").strip()
    sh("pactl set-sink-mute %s 1" % speaker)
    root("waydroid shell -- am start -a android.intent.action.VIEW "
         "-d file:///product/media/audio/alarms/Helium.ogg -t audio/ogg >/dev/null 2>&1")
    streams = {}
    for _ in range(20):
        d.wait(300)
        streams = android_sinks()
        if streams and all(v == "deskshell" for v in streams.values()):
            break
    check(streams and all(v == "deskshell" for v in streams.values()),
          "android: sound to the desktop's sink %s" % streams)
    root("waydroid shell -- am force-stop org.lineageos.eleven")
    d.wait(1000)
    sh("pactl set-sink-mute %s 0" % speaker)
    d.wait(9000)  # Android settles after the starts
    busy = root("python3 - <<'EOF'\n"
                "import os, time\n"
                "cg = '/sys/fs/cgroup/lxc.payload.waydroid/cpu.stat'\n"
                "u = lambda: int(open(cg).read().split()[1])\n"
                "a = u(); time.sleep(5); print((u() - a) / 50000.0)\n"
                "EOF").strip()
    try:
        busy = float(busy)
    except ValueError:
        busy = -1
    check(0 <= busy < 10, "android: idle with its window open, %.1f%% of one core (want < 10)" % busy)
    d.shot("android")
    sh("systemctl --user stop deskshell-android; waydroid session stop >/dev/null 2>&1; true")
    d.wait(2000)
    check(not windows(d.state(), "Waydroid"), "android: window gone when Android stops")
    d.close()
    common_checks(t, "android")

SCENARIOS = {
    "menu": scenario_menu,
    "dock": scenario_dock,
    "input": scenario_input,
    "windows": scenario_windows,
    "perf": scenario_perf,
    "phone": scenario_phone,
    "reconnect": scenario_reconnect,
    "apps": scenario_apps,
    "lifecycle": scenario_lifecycle,
    "phoneapp": scenario_phoneapp,
    "contenthub": scenario_contenthub,
    "locked": scenario_locked,
    "cursor": scenario_cursor,
    "clipboard": scenario_clipboard,
    "sound": scenario_sound,
    "sysmon": scenario_sysmon,
    "android": scenario_android,
}
DEFAULT = ["menu", "dock", "input", "windows", "cursor", "clipboard", "sound", "sysmon", "perf", "phone", "phoneapp",
           "contenthub", "reconnect", "apps", "android"]


def setup():
    """Put the current deskctl on the phone and note who is running."""
    sh("mkdir -p %s" % REMOTE)
    subprocess.run(["scp", "-q"] + SSH[1:] + [os.path.join(TOP, "deskstream", "deskctl"),
                                             "%s:%s/deskctl" % (PHONE, REMOTE)], check=True)
    if INSTANCE == "main":
        n = viewers()
        if n is None:
            sys.exit("cannot tell whether a browser is connected (deskstream's local API); "
                     "refusing to run on the real desktop")
        if n:
            sys.exit("a browser is connected to the desktop; run with DESKTEST_INSTANCE=test "
                     "or close it first")
    STATE["unit"] = deskshell_unit()
    STATE["desk_pid"] = unit_pid(STATE["unit"])
    STATE["lomiri_pid"] = lomiri_pid()
    if not STATE["desk_pid"]:
        sys.exit("deskshell (%s) is not running" % STATE["unit"])
    print("deskshell %s pid %d, phone shell pid %s, instance %s"
          % (STATE["unit"], STATE["desk_pid"], STATE["lomiri_pid"], INSTANCE))


if __name__ == "__main__":
    if "--list" in sys.argv:
        for n, f in SCENARIOS.items():
            print("%-10s %s" % (n, f.__doc__.strip().splitlines()[0]))
        sys.exit(0)
    names = sys.argv[1:] or DEFAULT
    setup()
    for n in names:
        try:
            SCENARIOS[n]()
        except Exception as e:  # a broken scenario must not hide the others
            check(False, "%s: aborted: %s" % (n, e))
            close_apps()
    print("\n%d failure(s)" % len(failures))
    for f in failures:
        print("  - " + f)
    sys.exit(1 if failures else 0)
