#!/usr/bin/env python3
"""SlopDE smoke test: boot the ISO into the desktop, poke it with a virtual
mouse through the QEMU monitor and check the screen and the serial log.

usage: gui_test.py <slopos.iso> [screenshot-dir]
"""
import os, socket, subprocess, sys, tempfile, time

ISO = sys.argv[1]
OUT = sys.argv[2] if len(sys.argv) > 2 else None
tmp = tempfile.mkdtemp(prefix="slopde-")
sock = os.path.join(tmp, "mon.sock")
serial_path = os.path.join(tmp, "serial.log")


class VM:
    pos = [512, 384]                     # SlopDE starts the pointer mid-screen

    def __init__(self):
        self.serial = open(serial_path, "wb")
        self.p = subprocess.Popen(
            ["qemu-system-i386", "-m", "128", "-cdrom", ISO, "-display", "none",
             "-monitor", f"unix:{sock},server,nowait", "-serial", "stdio", "-no-reboot"],
            stdin=subprocess.PIPE, stdout=self.serial, stderr=subprocess.STDOUT)
        for _ in range(50):
            if os.path.exists(sock):
                break
            time.sleep(.1)
        self.m = socket.socket(socket.AF_UNIX)
        self.m.connect(sock)
        self.m.settimeout(.05)
        self.drain()

    def drain(self):
        try:
            while self.m.recv(65536):
                pass
        except (socket.timeout, BlockingIOError):
            pass

    def mon(self, cmd, wait=.1):
        self.m.send((cmd + "\n").encode())
        time.sleep(wait)
        self.drain()

    def screen(self):
        path = os.path.join(tmp, "s.ppm")
        if os.path.exists(path):
            os.remove(path)
        self.mon(f"screendump {path}", .2)
        for _ in range(40):
            if os.path.exists(path) and os.path.getsize(path) > 1000:
                break
            time.sleep(.1)
        time.sleep(.2)
        data = open(path, "rb").read()
        parts = data.split(b"\n", 3)    # P6 / w h / 255 / pixels
        w, h = map(int, parts[1].split())
        return w, h, parts[3]

    def pixel(self, scr, x, y):
        w, _, px = scr
        i = (y * w + x) * 3
        return tuple(px[i:i + 3])

    def save(self, name):
        if OUT:
            os.makedirs(OUT, exist_ok=True)
            self.mon(f"screendump {os.path.join(OUT, name)}.ppm", .8)

    def move_to(self, x, y):             # QEMU drops big jumps: walk in small steps
        while self.pos != [x, y]:
            dx = max(-60, min(60, x - self.pos[0]))
            dy = max(-60, min(60, y - self.pos[1]))
            self.mon(f"mouse_move {dx} {dy}", .025)
            self.pos[0] += dx
            self.pos[1] += dy
        time.sleep(.25)

    def click(self, x, y, button=1):
        self.move_to(x, y)
        self.mon(f"mouse_button {button}", .06)
        self.mon("mouse_button 0", .08)
        time.sleep(.4)

    def log(self):
        return open(serial_path, "rb").read().decode("latin-1")

    def wait_log(self, text, timeout):
        end = time.time() + timeout
        while time.time() < end:
            if text in self.log():
                return True
            time.sleep(.3)
        return False

    def quit(self):
        try:
            self.mon("quit")
        except OSError:
            pass
        self.p.kill()


passed, failed = 0, []


def check(name, cond, detail=""):
    global passed
    if cond:
        passed += 1
        print(f"  ok    {name}")
    else:
        failed.append(name)
        print(f"  FAIL  {name} {detail}")


def blueish(c):
    return c[2] > 120 and c[2] > c[0] + 40


def greenish(c):
    return c[1] > 100 and c[1] > c[0] + 30 and c[1] > c[2] + 10


v = VM()
try:
    check("desktop starts", v.wait_log("SlopDE", 60), "(no SlopDE line on serial)")
    time.sleep(4)
    v.screen()                           # the first dump can be stale; refresh
    time.sleep(1)
    scr = v.screen()
    check("1024x768 framebuffer", scr[0] == 1024 and scr[1] == 768, f"got {scr[0]}x{scr[1]}")
    check("taskbar is blue", blueish(v.pixel(scr, 600, 750)), str(v.pixel(scr, 600, 750)))
    check("start button is green", greenish(v.pixel(scr, 20, 740)), str(v.pixel(scr, 20, 740)))
    check("sky is blue", blueish(v.pixel(scr, 512, 20)), str(v.pixel(scr, 512, 20)))
    check("hills are green", greenish(v.pixel(scr, 600, 600)), str(v.pixel(scr, 600, 600)))
    v.save("desktop")

    # start menu -> Slop Store -> "Get" on the first card (calc)
    v.click(50, 747)
    time.sleep(.6)
    scr = v.screen()
    check("start menu opens", v.pixel(scr, 120, 380) != v.pixel(scr, 120, 20))
    v.save("startmenu")
    v.click(120, 317 + 2 * 52)   # menu top = 768 - 40 (taskbar) - 504; items start 70px down, 52px apart
    time.sleep(1.2)
    v.save("store")
    v.click(417, 266)
    check("Store 'Get' runs spm install calc", v.wait_log("spm install calc", 10))
    check("calc builds and installs", v.wait_log("run it with: calc", 60))
    v.save("store_get")
finally:
    v.quit()

print(f"\n{passed} passed, {len(failed)} failed")
if failed:
    print("failed: " + ", ".join(failed))
    print("--- serial tail ---\n" + v.log()[-2000:])
sys.exit(1 if failed else 0)
