#!/usr/bin/env python3
"""Boot a SlopOS image in QEMU and drive slopsh over the serial port.

usage: run_tests.py <slopos.iso>          (or --kernel <bzImage> --initrd <initramfs.gz>)
Also boots SlopOS Classic (the frozen from-scratch kernel) for a smoke test.
"""
import os, re, select, subprocess, sys, time

ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]|\x1bc")
VERSION = re.search(r'SLOPOS_VERSION\s+"([^"]+)"', open(os.path.join(os.path.dirname(__file__), "..", "src", "shell.h")).read()).group(1)
PROMPT = re.compile(r"slop:[^\n]*> $")
DESKTOP_UP = re.compile(r"\n?SlopDE: desktop is up \(\d+x\d+\)\n\n?")


class Slop:
    def __init__(self, args):
        self.p = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.buf = ""
        self.log = []
        self.raw = ""                   # an escape sequence cut in half by a read

    def read(self, timeout):
        r, _, _ = select.select([self.p.stdout], [], [], timeout)
        if not r:
            return False
        data = os.read(self.p.stdout.fileno(), 65536)
        if not data:
            return False
        raw = self.raw + data.decode("latin-1")
        cut = raw.rfind("\x1b")
        if cut >= 0 and not ANSI.match(raw, cut) and len(raw) - cut < 16:
            raw, self.raw = raw[:cut], raw[cut:]       # wait for the rest of it
        else:
            self.raw = ""
        text = ANSI.sub("", raw).replace("\r", "")
        self.log.append(text)
        # SlopDE announces itself on the serial console when its desktop comes up, and that
        # can land after a prompt; it is noise to the shell tests.
        self.buf = DESKTOP_UP.sub("", self.buf + text)
        return True

    def wait_for(self, pattern, timeout=30):
        rx = re.compile(pattern) if isinstance(pattern, str) else pattern
        end = time.time() + timeout
        while time.time() < end:
            if rx.search(self.buf):
                return True
            self.read(0.2)
        return bool(rx.search(self.buf))

    def send(self, text):
        for i in range(0, len(text), 8):
            self.p.stdin.write(text[i:i + 8].encode())
            self.p.stdin.flush()
            time.sleep(0.01)

    def cmd(self, line, timeout=30):
        """Run a shell command, return its output (without the echo and prompt)."""
        self.buf = ""
        self.send(line + "\r")
        if not self.wait_for(PROMPT, timeout):
            raise TimeoutError(f"no prompt after {line!r}; got:\n{self.buf[-2000:]}")
        out = self.buf
        out = out[out.find("\n") + 1:] if "\n" in out else ""
        return PROMPT.sub("", out)


def main():
    if sys.argv[1] == "--kernel":
        qemu = ["qemu-system-i386", "-m", "256", "-kernel", sys.argv[2], "-initrd", sys.argv[4],
                "-append", "console=tty1 console=ttyS0 quiet"]
        build = os.path.dirname(os.path.dirname(os.path.abspath(sys.argv[2])))
    else:
        qemu = ["qemu-system-i386", "-m", "256", "-cdrom", sys.argv[1], "-boot", "d"]
        build = os.path.dirname(os.path.abspath(sys.argv[1]))
    qemu += ["-display", "none", "-serial", "stdio", "-monitor", "none", "-no-reboot"]
    s = Slop(qemu)
    passed, failed = 0, []

    def check(name, cond, detail=""):
        nonlocal passed
        if cond:
            passed += 1
            print(f"  ok    {name}")
        else:
            failed.append(name)
            print(f"  FAIL  {name}\n{detail}")

    def expect(line, *want, nowant=(), timeout=30):
        try:
            out = s.cmd(line, timeout)
        except TimeoutError as e:
            check(line, False, str(e))
            return ""
        missing = [w for w in want if w not in out]
        bad = [w for w in nowant if w in out]
        check(line, not missing and not bad,
              f"    missing: {missing} unexpected: {bad}\n    output:\n" + "\n".join("      " + l for l in out.splitlines()))
        return out

    try:
        check("boots to a prompt", s.wait_for(PROMPT, 60), s.buf[-3000:])
        check("Linux booted and ran the boot script", re.search(r"SlopOS [\d.]+ on Linux \S+-slop: up in", s.buf) is not None, s.buf[-2000:])
        check("motd shown", "the Linux distribution nobody asked for" in s.buf)

        print("shell")
        expect("help", "spm <command>", "slopfetch")
        expect("echo hello   slop world", "hello slop world")
        expect('echo "quoted   spaces"', "quoted   spaces")
        expect("nonsense", "command not found: nonsense")
        expect("slop 3", "Introducing:")
        expect("slopfetch", "SlopOS " + VERSION, "Packages: 0")
        expect("slopfe\t", "OS: SlopOS")                       # tab completion
        expect("\x1b[A", "OS: SlopOS")                         # up arrow = history
        expect("echo abc\x1b[D\x1b[DX", "aXbc")                # cursor editing
        expect("date", str(time.gmtime().tm_year))
        expect("mem", "heap:", "slopfs:")
        expect("uptime", "load average: slop")
        expect("pwd", "/home")
        expect("mkdir a/b/c")
        expect("cd a/b/c")
        expect("pwd", "/home/a/b/c")
        expect("cd ../../..")
        expect("write a/b/c/f.txt line one")
        expect("append a/b/c/f.txt line two")
        expect("cat a/b/c/f.txt", "line one\nline two")
        expect("rm a/b", "directory not empty")
        expect("rm a/b/c/f.txt a/b/c a/b a")
        expect("ls", "README.txt", "examples/", nowant=("a/",))
        expect("rm /", "refusing")
        expect("cd /nope", "not a directory")
        expect("cat /usr/share/doc/slopscript.txt", "SLOPSCRIPT")
        expect("history", "cat /usr/share/doc/slopscript.txt")

        print("editor")
        s.buf = ""; s.send("edit /home/t.txt\r"); s.wait_for(r"1> $", 10)
        for line in ["one", "two", ":i 1", "zero", ":p"]:
            s.buf = ""; s.send(line + "\r"); s.wait_for(r"[+>] $", 10)
        check("edit :p shows inserted line", "1  zero" in s.buf and "2  one" in s.buf, s.buf)
        s.send(":x\r"); s.wait_for(PROMPT, 10)
        expect("cat /home/t.txt", "zero\none\ntwo")

        print("spm")
        expect("spm", "Slop Package Manager", "spm install", "spm update", "spm depclean")
        expect("spm list", "slopsay", "libslop", "snake", "fun/slopsay", "dev-slop/libslop", "(* = installed)")
        expect("spm search corporate", "fun/slopgen", "Applications found : 1", nowant=("snake",))
        expect("spm info slopsay", "depends:     libascii>=1.0", "installed:   no", "+color", "-yell")
        expect("spm install nosuchthing", "no such port")
        expect("spm install slopsy", "did you mean 'slopsay'")
        expect("spm sync", "Manifests: 51 ok, 0 failed, 0 missing", "Sync completed")
        expect("spm -p install slopsay", "[slop    N     ] dev-slop/libslop-1.0::slopports", "dev-slop/libascii-1.0",
               'fun/slopsay-2.2::slopports  USE="color -yell"', "Total: 3 packages (3 new)", nowant=("Slopping",))
        expect("spm install slopsay", "Slopping (1 of 3) dev-slop/libslop-1.0", "Slopping (3 of 3) fun/slopsay-2.2",
               "main.slop FNV64 size ;-) ...", 'Recording fun/slopsay in "world"', "3 package(s) slopped",
               nowant=("error", "!!"), timeout=60)
        expect("spm install slopsay", "already installed")
        expect("slopsay moo", "< moo >", "ooo___ooo")
        expect("spm installed", "@ fun/slopsay", "dev-slop/libascii", "dev-slop/libslop")
        expect("spm world", "fun/slopsay", nowant=("libslop",))
        expect("spm tree slopsay", "fun/slopsay-2.2 [installed]", "`-- dev-slop/libascii-1.0 [installed]", "    `-- dev-slop/libslop-1.0")
        expect("spm why libslop", "dev-slop/libascii-1.0 needs libslop", "fun/slopsay-2.2 needs libascii>=1.0", "@world")
        expect("ls /usr/local/bin", "slopsay")
        expect("head -1 /usr/local/bin/slopsay", "#!/usr/bin/slopscript")
        expect("sh -c 'slopsay from-sh | head -2'", "< from-sh >")              # a real executable, via the kernel
        expect("ls /lib", "libascii.slop", "libslop.slop")
        expect("spm remove libslop", "needed by libascii")
        expect("spm use slopsay +yell", 'fun/slopsay: USE="color yell"', "spm update")
        expect("spm -p update", "[slop      R   ] fun/slopsay-2.2", "yell*", "(USE changed)", nowant=("libslop",))
        expect("spm -f update", "Slopping (1 of 1) fun/slopsay-2.2", "1 package(s) slopped")
        expect("slopsay moo", "< MOO!!! >")
        expect("spm use slopsay -yell")
        expect("spm -f update", "[binary    R   ] fun/slopsay-2.2", "slopcache hit", "1 package(s) slopped")
        expect("slopsay moo", "< moo >")
        expect("spm verify", "all 3 packages intact")
        expect("spm remove slopsay", "removed slopsay")
        expect("slopsay", "command not found", "try: spm install slopsay")
        expect("spm why libascii", "orphan")
        expect("spm depclean", "dev-slop/libascii", "dev-slop/libslop", "2 packages depcleaned")
        expect("ls /lib", nowant=("libslop.slop",))
        expect("spm -f install slopsay", "slopcache hit", "3 package(s) slopped", nowant=("error",))
        expect("spm reinstall libslop", "Slopping (1 of 1) dev-slop/libslop", "1 package(s)")
        out = expect("spm -f install hello fizzbuzz guess fortune primes calc snake rot13 slopgen matrix slopwc todo",
                     "Slopping (12 of 12)", "games/snake", "app-misc/todo", "Messages for package games/snake-1.0",
                     "12 package(s) slopped", nowant=("error", "failed"), timeout=120)
        expect("slopfetch", "Packages: 15")
        expect("spm history slopsay", ">>> fun/slopsay-2.2", "<<< fun/slopsay-2.2")
        expect("spm news", "spm 2.0: now with USE flags")
        expect("spm news", "no unread news")
        expect("spm info", "spm 2.0", "Repository:  slopports at /usr/ports, 51 ports", "Installed:   15 packages, 14 in @world")
        expect("spm -f --use=ascii-art install slopgen", "saved in package.use", "already installed")
        expect("spm -f update", "fun/slopgen-3.1", "(USE changed)", "1 package(s) slopped")
        expect("slopgen 1", "We must", "synergies delivered")

        print("programs")
        expect("hello", "Hello, world!")
        expect("hello Bob", "Hello, Bob!")
        expect("fizzbuzz 15", "Fizz\n4\nSlop", "14\nFizzSlop")
        expect("primes 50", "2 3 5 7 11", "47", "15 primes up to 50")
        expect("primes 1000", "168 primes up to 1000", timeout=60)
        expect("rot13 Hello, Slop!", "Uryyb, Fybc!")
        expect("fortune", nowant=("error",))
        expect("slopgen 3", "We must")
        motd = open(os.path.join(os.path.dirname(__file__), "..", "rootfs", "etc", "motd")).read()
        expect("slopwc /etc/motd", f"{motd.count(chr(10))} lines", f"{len(motd)} chars")
        expect("todo", "nothing to do")
        expect("todo add buy more slop", "added: buy more slop")
        expect("todo add ship it")
        expect("todo", "1. buy more slop", "2. ship it")
        expect("todo done 1", "done: buy more slop")
        expect("todo", "1. ship it", nowant=("buy",))
        expect("todo done 7", "no such item")
        expect("run examples/fib.slop 20", "fib(20) = 6765", timeout=60)

        print("interactive programs")
        s.buf = ""; s.send("guess\r")
        lo, hi, won = 1, 100, False
        for _ in range(10):
            if not s.wait_for(r"your guess> $", 10):
                break
            g = (lo + hi) // 2
            s.buf = ""; s.send(f"{g}\r")
            s.wait_for(r"(higher|lower|correct)", 10)
            if "correct" in s.buf:
                won = True; break
            if "higher" in s.buf: lo = g + 1
            else: hi = g - 1
        check("guess: binary search wins", won and s.wait_for(PROMPT, 10), s.buf)

        s.buf = ""; s.send("calc\r"); s.wait_for(r"calc> $", 10)
        for line, want in [("6 * 7", "= 42"), ("1 / 0", "division by zero"), ("2 ^ 3", "unknown operator"),
                           ("x + 1", "aren't numbers"), ("-5 - 10", "= -15")]:
            s.buf = ""; s.send(line + "\r"); s.wait_for(r"calc> $", 10)
            check(f"calc: {line}", want in s.buf, s.buf)
        s.send("q\r"); check("calc: quits", s.wait_for(PROMPT, 10))

        s.buf = ""; s.send("snake\r")
        check("snake: draws the board", s.wait_for(r"SNAKE[\s\S]*\$[\s\S]*score: 0", 10), s.buf[-500:])
        s.send("\x1b[B"); time.sleep(0.5); s.send("q")
        check("snake: game over on q", s.wait_for("game over", 10) and s.wait_for(PROMPT, 10), s.buf[-500:])

        s.buf = ""; s.send("matrix\r"); time.sleep(1); s.send("x")
        check("matrix: wakes up on a key", s.wait_for("you woke up", 10) and s.wait_for(PROMPT, 10), s.buf[-300:])

        print("slopscript")
        def script(name, body, *want, nowant=(), timeout=30):
            s.cmd(f"rm /home/{name}")
            for i, line in enumerate(body.split("\n")):
                s.cmd(f"{'write' if i == 0 else 'append'} /home/{name} {line}")
            return expect(f"run {name}", *want, nowant=nowant, timeout=timeout)

        script("ops.slop", 'print 7 / 2, 7 % 3, -7 / 2, 2 + 3 * 4, (2 + 3) * 4\n'
               'print "ab" * 3, "x" + 1, 1 < 2, "a" < "b", 1 == "1", not 0\n'
               'print len("slop"), sub("hello", 1, 3), upper("ab"), find("hello", "ll"), chr(65), ord("A")',
               "3 1 -3 14 20", "ababab x1 1 1 0 1", "4 ell AB 2 A 65")
        script("scope.slop", 'let x = 1\nfunc f(x)\nx = x + 100\nreturn x\nend\nprint f(5), x\n'
               'func g()\nlet y = 2\nreturn y\nend\nprint g()\nprint y', "105 1", "2", "unknown variable 'y'")
        script("hoist.slop", 'print later(2)\nfunc later(n) return n * 21 end', "42")
        script("syntax.slop", 'print "ok"\nif 1 then\nprint "no end"', "syntax.slop:3:", "expected 'end'",
               nowant=("ok\n",))
        script("strerr.slop", 'print "a" - 1', "can't subtract strings")
        script("div0.slop", 'let z = 0\nprint 5 / z', "division by zero")
        script("unk.slop", 'nope(1)', "unknown function 'nope'")
        script("brk.slop", 'break', "'break' outside of a loop")
        script("deep.slop", 'func f(n) return f(n + 1) end\nf(0)', "recursion too deep")
        script("mknest.slop", 'writefile("/home/nest.slop", "print " + "(" * 300 + "1" + ")" * 300)')
        expect("run nest.slop", "nested too deeply")
        script("mkrec.slop", 'writefile("/home/rec.slop", "func f(n)" + " if 1 then" * 150 + " return f(n + 1)" + " end" * 150 + " end f(0)")')
        expect("run rec.slop", "rec.slop:1:", "the slop stack overflowed")
        script("gc.slop", 'let s = ""\nlet keep = "kept"\nfor i = 1 to 30000 do s = "x" * 200 + str(i) end\n'
               'print sub(s, 200, 10), keep', "30000 kept", nowant=("memory",), timeout=120)
        s.cmd("write /home/loop.slop while true do end")
        s.buf = ""; s.send("run loop.slop\r"); time.sleep(1); s.send("\x03")
        check("Ctrl-C stops an infinite loop", s.wait_for("interrupted", 10) and s.wait_for(PROMPT, 10), s.buf)
        s.buf = ""; s.send("run examples/hello.slop\r"); s.wait_for("name\\? $", 10); s.send("Ada\r")
        check("input() works", s.wait_for("hello, Ada!", 10) and s.wait_for("slopslopslop", 10)
              and s.wait_for(PROMPT, 10), s.buf)

        print("the bigger ports tree")
        expect("spm categories", "51 ports in 8 categories", "virtual", "slop-games")
        expect("spm list games", "games/tictactoe", "games/slordle", nowant=("fun/slopsay",))
        expect("spm -p install slop-games", "virtual/slop-games-1.0", "games/tictactoe-1.0", "dev-slop/libgrid-1.0", nowant=("Slopping",))
        expect("spm -f install slop-games slop-fun slop-tools", "the whole set is in", nowant=("error", "failed", "!!"), timeout=600)
        expect("spm tree slop-games", "virtual/slop-games-1.0 [installed]", "|-- games/tictactoe-1.0 [installed]")
        expect("spm verify slop-tools bigtext", "(a set: no files of its own)", "all 2 packages intact")
        expect("bigtext hi", "#   # #####")
        expect("factor 360 97", "360 = 2^3 * 3^2 * 5", "97 = 97  (prime!)")
        expect("base ff 16", "bin  11111111", "dec  255")
        expect("caesar 3 Hello", "Khoor")
        expect("caesar -d 3 Khoor", "Hello")
        expect("morse sos", "... --- ...")
        expect("morse -d ... --- ...", "sos")
        expect("piglatin hello apple", "ellohay appleway")
        expect("collatz 27", "reaches 1 in 111 steps, peaking at 9232")
        expect("cal 2 2024", "February 2024", "29")
        expect("roll 2d6+1", "2d6+1", " = ")
        expect("mandelbrot 30 12", "::", nowant=("error",), timeout=60)
        expect("wordfreq /etc/motd 3", "different. the top 3")
        expect("slopstat", "memory", "uptime", nowant=("error",))
        expect("8ball will it ship", "the slop ball says")
        expect("slopify the code is good", "teh slop iz sloppy")
        expect("slopsum 1", "Slopsum dolor sit amet")
        expect("passgen -w", "-")
        expect("excuse 2", ", ")
        expect("life 3 glider", "generation 3, population 5", timeout=60)
        expect("slopomotive 0", "the slopomotive has left the station", timeout=60)
        expect("slopquarium 3", "the fish will be fine", timeout=60)
        expect("bigclock", "#")
        expect("sh -c 'printf \"s\\nl\\no\\np\\n\" | hangman slop'", "you got it")
        expect("sh -c 'printf \"1122\\n1234\\n\" | codebreak 1234'", "*o", "cracked in 2")
        expect("sh -c 'printf \"crane\\nslops\\n\" | slordle slops'", "got it in 2")
        expect("sh -c 'printf \"r\\np\\ns\\n\" | rps 3'", "final: you")
        expect("sh -c 'printf \"s\\nn\\n\" | slopjack'", "you leave with")
        expect("sh -c 'printf \"5\\n1\\n9\\n3\\n7\\n2\\n4\\n6\\n8\\nq\\n\" | tictactoe'", "the slop takes square")

        s.buf = ""; s.send("run examples/tour.slop\r"); s.wait_for("who are you\\? $", 10); s.send("slopper\r")
        check("website sample (tour.slop) runs", s.wait_for("bye, SLOPPER", 20) and " 7 13 slopslopslopslopslopslopslop" in s.buf
              and s.wait_for(PROMPT, 10), s.buf)

        print("your own port")
        expect("spm new myapp", "created port /home/ports/myapp")
        expect("spm build /home/ports/myapp", "Slopping (1 of 1) local/myapp-0.1::local", ">>> /usr/local/bin/myapp")
        expect("myapp", "## MYAPP ##", "Hello from my own package!")
        expect("spm use myapp -banner")
        expect("spm -f update", "local/myapp-0.1", "(USE changed)")
        expect("myapp", "Hello from my own package!", nowant=("## MYAPP ##",))
        s.cmd("write /home/ports/myapp/main.slop print (")
        expect("spm build /home/ports/myapp", "build failed", "nothing was slopped")
        expect("myapp", "Hello from my own package!")
        s.cmd("write /home/ports/myapp/main.slop use libnope")
        expect("spm build /home/ports/myapp", "library 'libnope' is not installed")

        print("linux")
        expect("uname -a", "Linux slopbox", "-slop", "i686")
        expect("cat /proc/version", "Linux version", "-slop")
        expect("cat /etc/os-release", 'PRETTY_NAME="SlopOS ' + VERSION)
        expect("linux ls /", "bin", "proc", "usr")
        expect("ps", "init", "/usr/bin/slopsh")
        expect("mount", "proc on /proc type proc", "devpts on /dev/pts", "on /tmp type tmpfs")
        expect("free -m", "Mem:")
        expect("df -h /tmp", "/tmp")
        expect("dmesg | grep -c 'Linux version'", "1")
        expect("ls /dev/input", "event")
        expect("slopscript /home/examples/fib.slop 10", "fib(10) = 55")
        expect("sh -c 'ip -4 addr show lo'", "127.0.0.1")
        s.cmd("sleep 1")
        expect("sh -c 'ip -4 addr show eth0; ip route'", "inet 10.0.2.15", "default via 10.0.2.2")   # DHCP from QEMU
        expect("echo slop | tr a-z A-Z", "SLOP")
        expect("sh -c 'for i in 1 2 3; do echo n$i; done'", "n1", "n2", "n3")
        expect("seq 10 | awk '{s+=$1} END {print s}'", "55")
        expect("echo $((6*7)) $(uname -m)", "42 i686")
        expect("echo made-by-linux > /tmp/l.txt", nowant=("error", "not found"))
        expect("cat /tmp/l.txt", "made-by-linux")                       # slopsh reads what Linux wrote
        s.cmd("write /tmp/s.txt made-by-slopsh")
        expect("wc -c < /tmp/s.txt", "15")                              # and the other way round
        expect("ls -la /home", "examples", "drwxr-xr-x")
        expect("find /home/examples -name 'f*' | sort | head -1", "/home/examples/fib.slop")
        expect("cd /tmp && tar czf e.tgz /home/examples && tar tzf e.tgz | wc -l", "4")
        import hashlib
        host = open(os.path.join(os.path.dirname(__file__), "..", "rootfs", "etc", "hostname"), "rb").read()
        expect("sha256sum /etc/hostname", hashlib.sha256(host).hexdigest())
        expect("sh -c 'false || echo or-ok; true && echo and-ok'", "or-ok", "and-ok")
        expect("unam\t -s", "Linux")                                   # tab-completes applets
        expect("grep -c root /etc/passwd", "1")
        s.buf = ""; s.send("vi /tmp/v.txt\r"); time.sleep(2)
        s.send("ihello vi\x1b"); time.sleep(0.5); s.send(":wq\r")
        check("vi: edits and saves a file", s.wait_for(PROMPT, 15), s.buf[-300:])
        expect("cat /tmp/v.txt", "hello vi")
        s.buf = ""; s.send("sleep 100\r"); time.sleep(2); s.send("\x03")
        check("Ctrl-C stops a Linux program", s.wait_for(PROMPT, 10), s.buf[-300:])
        # a hand-made 89-byte ELF that reads address 0x10: the kernel must survive it
        elf = (b"\x7fELF\x01\x01\x01" + b"\0" * 9 + bytes([2, 0, 3, 0, 1, 0, 0, 0, 0x54, 0x80, 0x04, 0x08, 52, 0, 0, 0]) + b"\0" * 8
               + bytes([52, 0, 32, 0, 1, 0, 0, 0, 0, 0, 0, 0]) + bytes([1, 0, 0, 0, 0, 0, 0, 0, 0, 0x80, 0x04, 0x08, 0, 0x80, 0x04, 0x08,
               89, 0, 0, 0, 89, 0, 0, 0, 5, 0, 0, 0, 0, 0x10, 0, 0]) + bytes([0xA1, 0x10, 0, 0, 0]))
        assert len(elf) == 89
        s.cmd("rm /tmp/crash")
        for i in range(0, len(elf), 16):
            s.cmd("printf '" + "".join(f"\\{b:03o}" for b in elf[i:i + 16]) + "' >> /tmp/crash")
        expect("wc -c < /tmp/crash", "89")
        expect("/tmp/crash", "Permission denied")                       # not executable yet: Linux says no
        s.cmd("chmod +x /tmp/crash")
        expect("/tmp/crash", "Segmentation fault")
        expect("echo still alive", "still alive")
        expect("uname", "Linux")
        expect("sh -c 'sleep 1 & echo started; wait; echo waited'", "started", "waited")    # SIGCHLD + sigsuspend
        expect("sh -c 'trap \"echo trapped\" INT; kill -INT $$; echo after'", "trapped", "after")
        expect("yes slop | head -2 | wc -l", "2")                                          # backpressure + SIGPIPE
        expect("sh -c '(exit 4); echo rc=$?'", "rc=4")
        expect("sh -c 'kill -9 $$; echo nope'", "Killed", nowant=("nope",))
        s.buf = ""; s.send("sh\r"); s.wait_for(r"# $", 10); s.send("sleep 20\r"); time.sleep(1.5); s.send("\x03")
        check("Ctrl-C in sh kills the job, not the shell", s.wait_for(r"\^C[\s\S]*# $", 10), s.buf[-200:])
        s.buf = ""; s.send("exit\r")
        check("exit leaves sh", s.wait_for(PROMPT, 10), s.buf[-200:])
        s.buf = ""; s.send("sh -c 'while :; do :; done'\r"); time.sleep(1.5); s.send("\x03")
        check("Ctrl-C stops a busy loop", s.wait_for(PROMPT, 10), s.buf[-200:])
        expect("sh -c 'while :; do :; done & sleep 1; echo slept; kill $!; wait; echo killed'", "slept", "killed")   # preemption
        expect("sh -c 'cat /proc/1/stat' | cut -d' ' -f3", "S")                 # init sleeps (no busy-looping PID 1)

        print("memory")
        before = re.search(r"heap:\s+(\d+)", s.cmd("mem"))
        for _ in range(3):
            s.cmd("primes 200"); s.cmd("spm reinstall slopsay")
        after = re.search(r"heap:\s+(\d+)", s.cmd("mem"))
        check("no heap leak across runs and rebuilds", before and after and int(after.group(1)) <= int(before.group(1)) + 4,
              f"before={before and before.group(1)} after={after and after.group(1)}")

        print("shutdown")
        expect("sync; echo synced", "synced")
        s.buf = ""; s.send("halt\r")
        try:
            s.p.wait(15)
            check("halt powers off", True)
        except subprocess.TimeoutExpired:
            check("halt powers off", False, s.buf)
    finally:
        if s.p.poll() is None:
            s.p.kill()
        with open(os.environ.get("SLOP_LOG", "/tmp/slopos-test.log"), "w") as f:
            f.write("".join(s.log))

    print("classic (the from-scratch slopkernel)")
    ck, ci = os.path.join(build, "classic", "slopos.elf"), os.path.join(build, "classic", "initrd.tar")
    if os.path.exists(ck):
        c = Slop(["qemu-system-i386", "-m", "128", "-kernel", ck, "-initrd", ci, "-display", "none",
                  "-serial", "stdio", "-monitor", "none", "-no-reboot"])
        try:
            check("classic boots to a prompt", c.wait_for(PROMPT, 60), c.buf[-1500:])
            try:
                out = c.cmd("slopfetch")
                check("classic: slopfetch says slopkernel", "slopkernel" in out, out)
                out = c.cmd("run examples/fib.slop 12")
                check("classic: SlopScript runs", "fib(12) = 144" in out, out)
            except TimeoutError as e:
                check("classic: shell works", False, str(e))
        finally:
            c.p.kill()
    else:
        check("classic kernel was built", False, ck)

    print(f"\n{passed} passed, {len(failed)} failed")
    if failed:
        print("failed: " + ", ".join(failed))
        sys.exit(1)


if __name__ == "__main__":
    main()
