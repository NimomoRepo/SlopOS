This is your home directory. SlopFS lives in RAM, so anything you create
disappears on reboot. That's not data loss, it's a fresh start.

Try:
  run examples/hello.slop
  spm new myapp
  edit /home/ports/myapp/main.slop
  spm build /home/ports/myapp
  myapp
