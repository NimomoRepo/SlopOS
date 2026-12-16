# SlopOS: a Linux distribution. The Linux kernel and BusyBox are built from
# upstream source; everything slop (slopsh, SlopDE, spm, SlopScript) is ours,
# in src/. classic/ is the original from-scratch kernel, frozen at v0.4 and
# shipped as a second boot entry.
CC      := gcc
BUILD   := build
CFLAGS  := -D_GNU_SOURCE -m32 -march=i686 -O2 -std=gnu11 -Wall -Wextra -Werror
LDFLAGS := -m32 -static -s
SRCS    := $(wildcard src/*.c)
OBJS    := $(patsubst src/%.c,$(BUILD)/slop/%.o,$(SRCS))
SLOPSH  := $(BUILD)/slop/slopsh
KERNEL  := $(BUILD)/kernel/bzImage
BUSYBOX := $(BUILD)/linux/busybox
INITRAMFS := $(BUILD)/initramfs.gz
ISO     := $(BUILD)/slopos.iso
ROOTFS  := $(shell find rootfs ports -type f 2>/dev/null)
QEMU    := qemu-system-i386 -m 256
# the names slopsh answers to (it's a multi-call binary, like BusyBox)
SLOP_NAMES := slopde startx spm slopscript slopfetch

# the same userland for other distros (Linux Mint / Cinnamon): native, with an X11 window backend
HOST_CFLAGS := -D_GNU_SOURCE -DSLOP_HOST -DSLOP_X11 -O2 -std=gnu11 -Wall -Wextra -Werror \
               -fstack-protector-strong -D_FORTIFY_SOURCE=2 -fPIE
HOST_LDFLAGS := -pie -Wl,-z,relro,-z,now -s
HOST_OBJS := $(patsubst src/%.c,$(BUILD)/host/%.o,$(SRCS))
HOST_BIN  := $(BUILD)/host/slopsh
DEB_VERSION := $(patsubst v%,%,$(shell sed -n 's/.*SLOPOS_VERSION "\(.*\)".*/\1/p' src/shell.h)).0
DEB       := $(BUILD)/slopos_$(DEB_VERSION)_amd64.deb
# SlopOS, Cinnamon edition: x86_64, Ubuntu 24.04 underneath, Cinnamon on top (needs root to build)
CIN_ISO   := $(BUILD)/slopos-$(patsubst %.0,%,$(DEB_VERSION))-cinnamon-amd64.iso

# classic: the from-scratch kernel (v0.4), built as before
C_CFLAGS  := -m32 -march=i686 -ffreestanding -fno-pic -fno-pie -fno-stack-protector -fno-builtin \
             -fno-tree-loop-distribute-patterns -fwrapv -nostdlib -O2 -std=gnu11 -Wall -Wextra -Werror
C_LDFLAGS := -m elf_i386 -z noexecstack -T classic/src/linker.ld -nostdlib
C_SRCS    := $(wildcard classic/src/*.c)
C_OBJS    := $(BUILD)/classic/boot.o $(BUILD)/classic/isr.o $(patsubst classic/src/%.c,$(BUILD)/classic/%.o,$(C_SRCS))
C_KERNEL  := $(BUILD)/classic/slopos.elf
C_INITRD  := $(BUILD)/classic/initrd.tar

.PHONY: all iso userland kernel classic host deb cinnamon-iso run run-serial run-iso run-classic run-cinnamon test test-host test-cinnamon-iso clean site serve

all: iso
userland: $(SLOPSH)
kernel: $(KERNEL)
classic: $(C_KERNEL) $(C_INITRD)
iso: $(ISO)

# ---- the slop userland: one static i386 binary ----
$(BUILD)/slop/%.o: src/%.c $(wildcard src/*.h)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c $< -o $@

$(SLOPSH): $(OBJS)
	$(CC) $(LDFLAGS) $(OBJS) -o $@

# ---- the hosted build + .deb (for Cinnamon) ----
host: $(HOST_BIN)
deb: $(DEB)
cinnamon-iso: $(CIN_ISO)
$(BUILD)/host/%.o: src/%.c $(wildcard src/*.h)
	@mkdir -p $(@D)
	$(CC) $(HOST_CFLAGS) -c $< -o $@
$(HOST_BIN): $(HOST_OBJS)
	$(CC) $(HOST_LDFLAGS) $(HOST_OBJS) -lX11 -o $@
$(DEB): $(HOST_BIN) scripts/build-deb.sh tools/pam2png.py $(shell find cinnamon ports -type f) rootfs/usr/share/doc/slopscript.txt
	scripts/build-deb.sh $(HOST_BIN) $(DEB_VERSION) $@

# ---- upstream source, built here ----
$(KERNEL): scripts/build-linux.sh scripts/linux.config-fragment
	scripts/build-linux.sh $(BUILD)/kernel

$(BUSYBOX): scripts/build-busybox.sh scripts/busybox.config-fragment
	scripts/build-busybox.sh $(BUILD)/linux

# ---- the root filesystem, as an initramfs ----
$(INITRAMFS): $(SLOPSH) $(BUSYBOX) $(ROOTFS) Makefile
	rm -rf $(BUILD)/root && mkdir -p $(BUILD)/root
	cd $(BUILD)/root && mkdir -p bin sbin usr/bin usr/sbin usr/local/bin lib proc sys dev tmp run var/spm var/lib/spm var/log root usr/ports
	cp -r rootfs/. $(BUILD)/root/
	cp -r ports/. $(BUILD)/root/usr/ports/
	cp $(BUSYBOX) $(BUILD)/root/bin/busybox
	for p in $$($(BUSYBOX) --list-full); do [ -e $(BUILD)/root/$$p ] || ln -s /bin/busybox $(BUILD)/root/$$p; done
	cp $(SLOPSH) $(BUILD)/root/usr/bin/slopsh
	for n in $(SLOP_NAMES); do ln -sf slopsh $(BUILD)/root/usr/bin/$$n; done
	ln -sf bin/busybox $(BUILD)/root/init
	chmod 1777 $(BUILD)/root/tmp
	cd $(BUILD)/root && find . -exec touch -h -d @1 {} + && find . | LC_ALL=C sort | cpio -o -H newc -R 0:0 --quiet | gzip -9n > ../initramfs.gz

# ---- classic (frozen) ----
$(BUILD)/classic/boot.o: classic/src/boot.asm
	@mkdir -p $(@D)
	nasm -f elf32 $< -o $@
$(BUILD)/classic/isr.o: classic/src/isr.asm
	@mkdir -p $(@D)
	nasm -f elf32 $< -o $@
$(BUILD)/classic/%.o: classic/src/%.c $(wildcard classic/src/*.h)
	@mkdir -p $(@D)
	$(CC) $(C_CFLAGS) -c $< -o $@
$(C_KERNEL): $(C_OBJS) classic/src/linker.ld
	ld $(C_LDFLAGS) $(C_OBJS) -o $@
$(C_INITRD): $(ROOTFS) $(BUSYBOX)
	rm -rf $(BUILD)/classic/root && mkdir -p $(BUILD)/classic/root/usr/ports $(BUILD)/classic/root/bin $(BUILD)/classic/root/usr/share/busybox
	cp -r rootfs/home rootfs/usr $(BUILD)/classic/root/
	mkdir -p $(BUILD)/classic/root/etc && cp rootfs/etc/hostname rootfs/etc/passwd rootfs/etc/group rootfs/etc/shrc $(BUILD)/classic/root/etc/
	cp classic/motd $(BUILD)/classic/root/etc/motd
	cp -r ports/. $(BUILD)/classic/root/usr/ports/
	cp $(BUSYBOX) $(BUILD)/classic/root/bin/busybox && $(BUSYBOX) --list > $(BUILD)/classic/root/usr/share/busybox/applets
	tar --format=ustar --owner=0 --group=0 --sort=name --mtime=@0 -cf $@ -C $(BUILD)/classic/root .

# ---- the ISO: GRUB, Linux + initramfs, and classic ----
$(ISO): $(KERNEL) $(INITRAMFS) $(C_KERNEL) $(C_INITRD) grub.cfg
	rm -rf $(BUILD)/isodir && mkdir -p $(BUILD)/isodir/boot/grub $(BUILD)/isodir/boot/classic
	cp $(KERNEL) $(BUILD)/isodir/boot/vmlinuz
	cp $(INITRAMFS) $(BUILD)/isodir/boot/initramfs.gz
	cp $(C_KERNEL) $(C_INITRD) $(BUILD)/isodir/boot/classic/
	cp grub.cfg $(BUILD)/isodir/boot/grub/grub.cfg
	grub-mkrescue -o $@ $(BUILD)/isodir 2>/dev/null

# serial console on your terminal (Ctrl-A X quits)
run-serial: $(KERNEL) $(INITRAMFS)
	$(QEMU) -kernel $(KERNEL) -initrd $(INITRAMFS) -append "console=tty1 console=ttyS0 quiet" -nographic

# the desktop in a window
run: run-iso
run-iso: iso
	$(QEMU) -cdrom $(ISO)

run-classic: classic
	$(QEMU) -kernel $(C_KERNEL) -initrd $(C_INITRD)

test: iso
	python3 tests/run_tests.py $(ISO)
	python3 tests/gui_test.py $(ISO)

# the .deb on this machine's X server stand-in (Xvfb), with Cinnamon if it's installed
# the Cinnamon edition: debootstrap + apt from the Ubuntu archive, casper live boot, Calamares installer
$(CIN_ISO): $(DEB) $(ISO) scripts/build-cinnamon-iso.sh $(shell find edition -type f)
	scripts/build-cinnamon-iso.sh $@ $(DEB) $(BUILD)/isodir

run-cinnamon: $(CIN_ISO)
	qemu-system-x86_64 -accel kvm -cpu host -m 4096 -smp 2 -vga virtio -cdrom $(CIN_ISO)

test-cinnamon-iso: $(CIN_ISO)
	python3 tests/cinnamon_iso_test.py $(CIN_ISO) $(BUILD)/cinnamon-shot.png

test-host: deb
	python3 tests/host_test.py $(DEB)

clean:
	rm -rf $(BUILD)/slop $(BUILD)/host $(BUILD)/deb-root $(DEB) $(BUILD)/root $(BUILD)/classic $(BUILD)/isodir $(INITRAMFS) $(ISO) $(BUILD)/site $(BUILD)/cin/rootfs $(BUILD)/cin/iso $(CIN_ISO)

# The website: index + ISO + in-browser demo (v86), into build/site
site: iso deb
	scripts/fetch-v86.sh $(BUILD)/v86
	python3 site/build.py $(ISO) $(BUILD)/v86 $(BUILD)/site $(DEB)

serve: site
	cd $(BUILD)/site && python3 -m http.server 8000
