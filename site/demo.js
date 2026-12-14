// Boot the real SlopOS ISO in the browser with v86.
(function () {
  const status = document.getElementById("demo-status");
  const screen = document.getElementById("screen");
  const bootBtn = document.getElementById("boot");
  const keys = document.getElementById("demo-keys");
  let emulator = null;

  function say(msg) { status.textContent = msg; }

  bootBtn.addEventListener("click", function () {
    if (emulator) return;
    if (typeof V86 === "undefined") { say("couldn't load the emulator. the slop is too thick."); return; }
    bootBtn.remove();
    say("downloading slop…");
    emulator = new V86({
      wasm_path: "v86/v86.wasm",
      memory_size: 256 * 1024 * 1024,   // a real Linux kernel + BusyBox + SlopDE
      vga_memory_size: 8 * 1024 * 1024,   // SlopDE runs at 1024x768x32
      screen_container: screen,
      bios: { url: "v86/seabios.bin" },
      vga_bios: { url: "v86/vgabios.bin" },
      cdrom: { url: "slopos.iso" },
      autostart: true,
    });
    window.slopEmulator = emulator;
    emulator.add_listener("download-progress", function (e) {
      if (e.total) say("downloading " + (e.file_name || "slop").split("/").pop() + ": " + Math.round(100 * e.loaded / e.total) + "%");
    });
    // Linux's console is mirrored to COM1, so watch the serial port to know how far boot got
    let serial = "", up = false, linux = false;
    emulator.add_listener("serial0-output-byte", function (b) {
      if (up) return;
      serial = (serial + String.fromCharCode(b)).slice(-300);
      if (!linux && serial.indexOf("on Linux") >= 0) { linux = true; say("Linux is up. starting SlopDE…"); }
      if (serial.indexOf("SlopDE: desktop is up") >= 0) {
        up = true;
        window.slopBooted = true;
        say("SlopOS is up. click the screen to grab the mouse (Esc lets go), or press a button to type into the terminal.");
      }
    });
    emulator.add_listener("emulator-ready", function () {
      say("booting… GRUB, then Linux 6.17, then BusyBox init, then SlopDE. give it a minute.");
      keys.hidden = false;
      screen.focus();
    });
  });

  // SlopDE wants relative mouse movement: lock the pointer into the canvas on click
  screen.addEventListener("click", function () {
    if (emulator && window.slopBooted && !document.pointerLockElement && emulator.lock_mouse) emulator.lock_mouse();
  });

  keys.addEventListener("click", function (e) {
    const cmd = e.target.getAttribute("data-cmd");
    if (!cmd || !emulator) return;
    // Linux reads the emulated PS/2 controller one byte per interrupt: type at human speed or keys get lost
    emulator.keyboard_send_text(cmd + "\n", 30);
    screen.focus();
  });
})();
