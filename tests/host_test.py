#!/usr/bin/env python3
"""Test the .deb (SlopOS for Linux Mint / Cinnamon) without installing it.

usage: host_test.py build/slopos_X_amd64.deb

The package is unpacked into a scratch directory and run from there with a
scratch HOME: the shell, spm and SlopScript on the command line, then the
SlopDE apps as X11 windows on Xvfb (typing into a terminal, the Store), and
finally, if Cinnamon is installed, a real Cinnamon session that has to load
the spm panel applet without errors. The X and Cinnamon parts are skipped
(and say so) when Xvfb / Cinnamon aren't there."""
import json, os, re, shutil, struct, subprocess, sys, tempfile, time

deb = sys.argv[1]
passed = failed = 0


def check(name, ok, detail=""):
    global passed, failed
    if ok:
        passed += 1
        print(f"  ok    {name}")
    else:
        failed += 1
        print(f"  FAIL  {name}")
        if detail:
            print("        " + str(detail).replace("\n", "\n        ")[:1500])


def skip(name, why):
    print(f"  skip  {name} ({why})")


tmp = tempfile.mkdtemp(prefix="slop-host-")
root, home = os.path.join(tmp, "root"), os.path.join(tmp, "home")
os.makedirs(home)
subprocess.run(["dpkg-deb", "-x", deb, root], check=True)
bindir = os.path.join(root, "usr/bin")
env = {"PATH": f"{bindir}:/usr/bin:/bin", "HOME": home, "LANG": "C.UTF-8", "TERM": "dumb", "USER": "slopper"}
ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")


def sh(cmd, timeout=60, **kw):
    r = subprocess.run(cmd, shell=isinstance(cmd, str), env=env, cwd=home, capture_output=True, text=True, timeout=timeout, **kw)
    return r.returncode, ANSI.sub("", r.stdout + r.stderr)


print("package")
listing = subprocess.run(["dpkg-deb", "-c", deb], capture_output=True, text=True).stdout
info = subprocess.run(["dpkg-deb", "-f", deb, "Package", "Architecture", "Depends"], capture_output=True, text=True).stdout
check("control: slopos, amd64, needs only libc + libX11", "Package: slopos" in info and "amd64" in info and "libx11-6" in info, info)
for f in ["usr/bin/slopsh", "usr/share/slopos/ports/slopsay/SLOPBUILD", "usr/share/applications/slopos-store.desktop",
          "usr/share/icons/hicolor/48x48/apps/slopos-store.png", "usr/share/backgrounds/slopos/slop-hills.png",
          "usr/share/cinnamon/applets/spm@slopos/applet.js"]:
    check(f"ships /{f}", os.path.exists(os.path.join(root, f)))
for f in ["slopde", "spm", "slopscript", "slopfetch"]:
    check(f"/usr/bin/{f} -> slopsh", os.readlink(os.path.join(bindir, f)) == "slopsh")
meta = json.load(open(os.path.join(root, "usr/share/cinnamon/applets/spm@slopos/metadata.json")))
check("applet metadata is valid JSON with the right uuid", meta.get("uuid") == "spm@slopos")
apps = sorted(f for f in os.listdir(os.path.join(root, "usr/share/applications")))
check("8 menu entries", len(apps) == 8, apps)
if shutil.which("desktop-file-validate"):
    bad = [a for a in apps if any(" error: " in l or " warning: " in l for l in subprocess.run(
        ["desktop-file-validate", os.path.join(root, "usr/share/applications", a)], capture_output=True, text=True).stdout.splitlines())]
    check("menu entries pass desktop-file-validate", not bad, bad)
for a in apps:
    text = open(os.path.join(root, "usr/share/applications", a)).read()
    icon = re.search(r"^Icon=(.*)$", text, re.M).group(1)
    check(f"{a}: icon {icon} exists", os.path.exists(os.path.join(root, "usr/share/icons/hicolor/48x48/apps", icon + ".png")))
with open(os.path.join(root, "usr/share/backgrounds/slopos/slop-hills.png"), "rb") as f:
    w, h = struct.unpack(">II", f.read(24)[16:24])
check("wallpaper is 1920x1080", (w, h) == (1920, 1080), (w, h))

print("command line")
rc, out = sh("slopfetch")
check("slopfetch names the host and SlopOS", "+ SlopOS v" in out and "Shell: slopsh" in out, out)
rc, out = sh(["slopsh", "-c", "echo hi | tr a-z A-Z"])
check("slopsh hands pipes to /bin/sh", "HI" in out, out)
rc, out = sh(["spm", "-f", "install", "slopsay"], timeout=120)
target = os.path.join(home, ".local/bin/slopsay")
check("spm installs into ~/.local/bin (no root)", rc == 0 and os.access(target, os.X_OK), out[-800:])
check("spm built the libraries into ~/.local/share/slopos/lib",
      os.path.exists(os.path.join(home, ".local/share/slopos/lib/libslop.slop")))
check("the program's #! points at the packaged interpreter",
      open(target).readline().strip() == "#!" + os.path.join(bindir, "slopscript"))
rc, out = sh([target, "hello from cinnamon"])
check("the installed program runs on its own", "hello from cinnamon" in out, out)
check("spm says how to run it when ~/.local/bin isn't on PATH yet", "from your next login on" in sh(["spm", "-f", "install", "hello"])[1])
rc, out = sh(["spm", "installed"])
check("spm installed lists them", "slopsay" in out and "hello" in out, out)
rc, out = sh(["spm", "remove", "hello"])
check("spm remove", not os.path.exists(os.path.join(home, ".local/bin/hello")), out)
rc, out = sh(["spm", "use", "slopsay", "+yell"])
check("spm use writes ~/.config/spm/package.use",
      "fun/slopsay yell" in open(os.path.join(home, ".config/spm/package.use")).read(), out)
rc, out = sh(["spm", "-f", "update"], timeout=120)
check("spm update rebuilds what the USE change touched", rc == 0 and "(USE changed)" in out, out[-800:])
check("... and the new flag is in the program", "HI!!!" in sh([target, "hi"])[1])
rc, out = sh(["spm", "sync"])
check("spm sync verifies every port's Manifest", rc == 0 and ", 0 failed, 0 missing" in out, out[-600:])
rc, out = sh(["spm", "verify"])
check("spm verify", rc == 0 and "intact" in out, out)
rc, out = sh(["spm", "-f", "install", "slop-tools"], timeout=300)
check("spm installs a whole set (virtual/slop-tools)", rc == 0 and "the whole set is in" in out, out[-800:])
check("... and its programs run", "2^3 * 3^2 * 5" in sh([os.path.join(home, ".local/bin/factor"), "360"])[1]
      and "February 2024" in sh([os.path.join(home, ".local/bin/cal"), "2", "2024"])[1])
rc, out = sh(["spm", "categories"])
check("spm categories", "virtual" in out and "games" in out and " ports in " in out, out)
check("spm keeps its state in ~/.local/share/slopos/spm",
      os.path.exists(os.path.join(home, ".local/share/slopos/spm/world")) and
      os.listdir(os.path.join(home, ".local/share/slopos/spm/packages")))
with open(os.path.join(home, "t.slop"), "w") as f:
    f.write("func f(n)\n    if n < 2 then return n end\n    return f(n - 1) + f(n - 2)\nend\nprint \"fib\", f(15)\n")
rc, out = sh(["slopscript", "t.slop"])
check("slopscript runs a file", "fib 610" in out, out)
rc, out = sh(["slopsh", "-c", "reboot"])
check("reboot refuses to touch the real computer", "not today" in out, out)
rc, out = sh(["slopde", "--app", "tasks"], timeout=10)
check("slopde --app without a display explains itself", "needs an X11 display" in out, out)

# ---------- X11 ----------
xvfb = shutil.which("Xvfb")
xdotool = shutil.which("xdotool")


def xwd_pixel(display, x, y):
    """read one pixel of the root window via xwd (no PIL needed)"""
    raw = subprocess.run(["xwd", "-root", "-silent", "-display", display], capture_output=True).stdout
    hs = struct.unpack(">I", raw[:4])[0]
    f = struct.unpack(">25I", raw[:100])
    width, bpl, ncolors = f[4], f[12], f[19]
    off = hs + ncolors * 12 + y * bpl + x * 4
    b, g, r = raw[off], raw[off + 1], raw[off + 2]
    return (r << 16) | (g << 8) | b, width


def windows(display):
    out = subprocess.run(["xwininfo", "-root", "-tree", "-display", display], capture_output=True, text=True).stdout
    return out


if not (xvfb and xdotool and shutil.which("xwininfo") and shutil.which("xwd")):
    skip("SlopDE apps on X11", "needs Xvfb, xdotool, xwininfo and xwd")
else:
    print("X11 (Xvfb)")
    disp = ":73"
    xv = subprocess.Popen([xvfb, disp, "-screen", "0", "1280x900x24", "-nolisten", "tcp"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    xenv = dict(env, DISPLAY=disp)
    procs = []
    try:
        for _ in range(100):
            if subprocess.run(["xdpyinfo", "-display", disp], capture_output=True).returncode == 0:
                break
            time.sleep(0.1)

        def launch(*args):
            p = subprocess.Popen(["slopde", *args], env=xenv, cwd=home, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
            procs.append(p)
            return p

        def wait_window(cls, t=10):
            end = time.time() + t
            while time.time() < end:
                m = re.search(r'(0x[0-9a-f]+) "([^"]*)": \("%s"' % re.escape(cls), windows(disp))
                if m:
                    return m.group(1), m.group(2)
                time.sleep(0.2)
            return None, None

        launch("--app", "tasks")
        wid, title = wait_window("slop-tasks")
        check("Task Manager opens as its own window (class slop-tasks)", wid is not None, windows(disp))
        time.sleep(1.5)
        px, _ = xwd_pixel(disp, 20, 60)
        check("...and draws its CPU graph", px == 0x0d1b2a or px == 0x0f1d2c or (px >> 16) < 0x30, hex(px))
        subprocess.run(["xdotool", "windowclose", wid], env=xenv) if wid else None
        launch("--app", "terminal")
        wid, title = wait_window("slop-terminal")
        check("a slopsh terminal window opens", wid is not None and title.startswith("Terminal"), title)
        if wid:
            time.sleep(1.5)
            subprocess.run(["xdotool", "windowfocus", "--sync", wid], env=xenv)
            subprocess.run(["xdotool", "type", "--delay", "20", "echo typed-$((6*7)) > x11.txt"], env=xenv)
            subprocess.run(["xdotool", "key", "Return"], env=xenv)
            end = time.time() + 10
            while time.time() < end and not os.path.exists(os.path.join(home, "x11.txt")):
                time.sleep(0.2)
            got = open(os.path.join(home, "x11.txt")).read().strip() if os.path.exists(os.path.join(home, "x11.txt")) else ""
            check("keyboard -> X11 window -> pty -> shell", got == "typed-42", got)
        launch("--app", "store")
        wid, title = wait_window("slop-store")
        check("the Slop Store opens", wid is not None and title == "Slop Store", title)
        if wid:
            time.sleep(1)
            # the first card's "Get" button (calc), in window coordinates
            subprocess.run(["xdotool", "mousemove", "--window", wid, "289", "178", "click", "1"], env=xenv)
            rid, rtitle = wait_window("slop-run")
            check("Get opens the build in a new window", rid is not None and "spm install" in (rtitle or ""), windows(disp))
            end = time.time() + 60
            while time.time() < end and not os.path.exists(os.path.join(home, ".local/bin/calc")):
                time.sleep(0.5)
            check("...which builds and installs calc", os.path.exists(os.path.join(home, ".local/bin/calc")))
        launch()
        wid, title = wait_window("SlopDE")
        check("slopde opens the whole desktop in a window", wid is not None, windows(disp))
        if wid:
            subprocess.run(["xdotool", "windowsize", wid, "900", "700"], env=xenv)
            time.sleep(1.5)
            geo = re.search(r'%s "SlopDE": \("SlopDE" "SlopDE"\)\s+(\d+)x(\d+)' % wid, windows(disp))
            px, _ = xwd_pixel(disp, 450, 690 - 20)
            check("...and follows a resize (taskbar at the new bottom)", geo and geo.group(1) == "900" and (px & 0xff) > 0x90 and (px >> 16) < 0x60, (geo and geo.groups(), hex(px)))
    finally:
        for p in procs:
            try:
                os.killpg(p.pid, 15)
            except Exception:
                pass

    # ---------- Cinnamon ----------
    if not shutil.which("cinnamon") or not shutil.which("dbus-launch"):
        skip("the spm applet in Cinnamon", "Cinnamon isn't installed")
    else:
        print("Cinnamon")
        # Cinnamon only looks for applets in system and user dirs: use the user one
        applets = os.path.join(home, ".local/share/cinnamon/applets")
        os.makedirs(applets, exist_ok=True)
        shutil.copytree(os.path.join(root, "usr/share/cinnamon/applets/spm@slopos"), os.path.join(applets, "spm@slopos"))
        cenv = dict(xenv, XDG_CURRENT_DESKTOP="X-Cinnamon", XDG_SESSION_TYPE="x11", XDG_DATA_DIRS=f"{root}/usr/share:/usr/local/share:/usr/share",
                    XDG_RUNTIME_DIR=os.path.join(tmp, "run"))
        os.makedirs(cenv["XDG_RUNTIME_DIR"], mode=0o700)
        out = subprocess.run(["dbus-launch", "--sh-syntax"], env=cenv, capture_output=True, text=True).stdout
        for k, v in re.findall(r"(DBUS_SESSION_BUS_ADDRESS|DBUS_SESSION_BUS_PID)='?([^';]+)", out):
            cenv[k] = v
        subprocess.run(["gsettings", "set", "org.cinnamon", "enabled-applets",
                        "['panel1:left:0:menu@cinnamon.org:0', 'panel1:right:0:spm@slopos:1', 'panel1:right:1:calendar@cinnamon.org:2']"], env=cenv)
        log = open(os.path.join(tmp, "cinnamon.log"), "w")
        cin = subprocess.Popen(["cinnamon", "--replace"], env=cenv, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
        try:
            end = time.time() + 60
            text = ""
            while time.time() < end and "Loaded applet spm@slopos" not in text:
                time.sleep(0.5)
                text = open(log.name, errors="replace").read()
            check("Cinnamon loads the spm applet", "Loaded applet spm@slopos" in text, text[-1500:])
            time.sleep(2)
            text = open(log.name, errors="replace").read()
            errs = [l for l in text.splitlines() if "spm@slopos" in l and ("rror" in l or "xception" in l)]
            check("...without errors", not errs, "\n".join(errs))
            check("the panel is up", cin.poll() is None, text[-800:])
        finally:
            try:
                os.killpg(cin.pid, 15)
            except ProcessLookupError:
                pass
            if "DBUS_SESSION_BUS_PID" in cenv:
                subprocess.run(["kill", cenv["DBUS_SESSION_BUS_PID"]])
    xv.terminate()

shutil.rmtree(tmp, ignore_errors=True)
print(f"\n{passed} passed, {failed} failed")
sys.exit(1 if failed else 0)
