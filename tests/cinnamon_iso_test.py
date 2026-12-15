#!/usr/bin/env python3
"""Boot test for SlopOS, Cinnamon edition.

    tests/cinnamon_iso_test.py build/slopos-1.0-cinnamon-amd64.iso [screenshot.png]

1. The ISO's GRUB menu comes up under BIOS (SeaBIOS) and UEFI (OVMF), read off the serial port.
2. The live system boots with slopos.selftest=poweroff: /usr/lib/slopos/selftest checks Cinnamon,
   the spm applet, the theme, slopfetch, spm and the installer from inside, prints SLOPTEST lines
   on the serial port and powers off. A screenshot of the desktop is taken first.

Uses KVM when /dev/kvm is usable; otherwise plain emulation (slow, and llvmpipe's AVX2 code can
crash under QEMU's emulated CPU, so then it uses a CPU model without AVX).
"""
import os, re, socket, subprocess, sys, tempfile, time

ISO = sys.argv[1]
SHOT = sys.argv[2] if len(sys.argv) > 2 else None
KVM = os.access("/dev/kvm", os.R_OK | os.W_OK)
ACCEL = ["-accel", "kvm", "-cpu", "host"] if KVM else ["-accel", "tcg,thread=multi", "-cpu", "Westmere"]
TMP = tempfile.mkdtemp(prefix="slopiso-")
passed = failed = 0


def report(ok, name, detail=""):
    global passed, failed
    if ok:
        passed += 1
        print(f"  ok    {name}", flush=True)
    else:
        failed += 1
        print(f"  FAIL  {name}" + (f"\n{detail}" if detail else ""), flush=True)


def qemu(args, log):
    cmd = ["qemu-system-x86_64", *ACCEL, "-m", "4096", "-smp", "2", "-vga", "std", "-display", "none",
           "-serial", f"file:{log}", "-nic", "user,model=e1000", "-no-reboot", *args]
    return subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)


def wait_log(log, pattern, timeout, proc=None):
    end = time.time() + timeout
    while time.time() < end:
        text = open(log, errors="replace").read() if os.path.exists(log) else ""
        if re.search(pattern, text):
            return text
        if proc and proc.poll() is not None:
            return text
        time.sleep(2)
    return open(log, errors="replace").read() if os.path.exists(log) else ""


def find_ovmf():
    for p in ["/usr/share/ovmf/OVMF.fd", "/usr/share/OVMF/OVMF_CODE.fd", "/usr/share/qemu/OVMF.fd"]:
        if os.path.exists(p):
            return p
    return None


print(f"SlopOS Cinnamon ISO boot test: {ISO} ({os.path.getsize(ISO) >> 20} MB), "
      f"{'KVM' if KVM else 'no KVM: emulated CPU, this is slow'}", flush=True)

# ---- 1. the boot menu, BIOS and UEFI ----
firmwares = [("BIOS", [])]
ovmf = find_ovmf()
if ovmf:
    firmwares.append(("UEFI", ["-bios", ovmf]))
else:
    print("  (no OVMF here: skipping the UEFI menu check)")
for name, fw in firmwares:
    log = os.path.join(TMP, f"grub-{name}.log")
    p = qemu([*fw, "-cdrom", ISO, "-boot", "d"], log)
    text = wait_log(log, r"Cinnamon \(safe graphics\)", 120 if KVM else 300, p)
    p.kill(); p.wait()
    report("SlopOS" in text and "Cinnamon (live" in text, f"GRUB menu under {name}",
           text[-1500:])
    if name == "BIOS":
        report("SlopOS Lite" in text, "SlopOS Lite is in the BIOS menu")

# ---- 2. the live system, with the self-test ----
k, i = os.path.join(TMP, "vmlinuz"), os.path.join(TMP, "initrd")
subprocess.run(["xorriso", "-osirrox", "on", "-indev", ISO, "-extract", "/casper/vmlinuz", k,
                "-extract", "/casper/initrd", i], check=True, stderr=subprocess.DEVNULL)
log = os.path.join(TMP, "live.log")
mon = os.path.join(TMP, "mon.sock")
p = qemu(["-cdrom", ISO, "-kernel", k, "-initrd", i, "-append",
          "boot=casper console=tty1 console=ttyS0,115200 slopos.selftest=poweroff",
          "-monitor", f"unix:{mon},server,nowait"], log)
t0 = time.time()
# the self-test leaves the Slop Store open and waits 15 s before powering off: screenshot then
text = wait_log(log, r"SLOPTEST done", 900 if KVM else 2400, p)
if SHOT and p.poll() is None:
    try:
        s = socket.socket(socket.AF_UNIX); s.connect(mon); time.sleep(0.5); s.recv(65536)
        s.send(f"screendump {SHOT}.ppm\n".encode()); time.sleep(3); s.close()
        try:
            from PIL import Image
            Image.open(SHOT + ".ppm").save(SHOT); os.remove(SHOT + ".ppm")
        except ImportError:
            os.rename(SHOT + ".ppm", SHOT.rsplit(".", 1)[0] + ".ppm")
    except OSError as e:
        print(f"  (no screenshot: {e})")
try:
    p.wait(timeout=120)
except subprocess.TimeoutExpired:
    p.kill(); p.wait()
print(f"  (booted and self-tested in {time.time() - t0:.0f} s)")
lines = [l.strip() for l in text.splitlines() if "SLOPTEST" in l]
for l in lines:
    m = re.search(r"SLOPTEST (ok|FAIL)\s+(.*)", l)
    if m:
        report(m.group(1) == "ok", "live: " + m.group(2))
    elif "|" in l:
        print("        " + l.split("SLOPTEST", 1)[1])
report(any("SLOPTEST done" in l for l in lines), "the self-test finished", text[-3000:])

print(f"\n{passed} passed, {failed} failed")
sys.exit(1 if failed else 0)
