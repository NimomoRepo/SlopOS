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
      memory_size: 64 * 1024 * 1024,
      vga_memory_size: 2 * 1024 * 1024,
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
    emulator.add_listener("emulator-ready", function () {
      say("booting… GRUB, then slopkernel. click the screen to type.");
      const timer = setInterval(function () {
        if (screen.innerText.indexOf("slop:/") >= 0) { say("SlopOS is running. click the screen and type, or press a button below."); clearInterval(timer); }
      }, 500);
      keys.hidden = false;
      screen.focus();
    });
  });

  keys.addEventListener("click", function (e) {
    const cmd = e.target.getAttribute("data-cmd");
    if (!cmd || !emulator) return;
    emulator.keyboard_send_text(cmd + "\n");
    screen.focus();
  });
})();
