CC      := gcc
AS      := nasm
LD      := ld
CFLAGS  := -m32 -march=i686 -ffreestanding -fno-pic -fno-pie -fno-stack-protector -fno-builtin \
           -fno-tree-loop-distribute-patterns -fwrapv -nostdlib -O2 -std=gnu11 \
           -Wall -Wextra -Werror
LDFLAGS := -m elf_i386 -z noexecstack -T src/linker.ld -nostdlib
BUILD   := build
KERNEL  := $(BUILD)/slopos.elf
INITRD  := $(BUILD)/initrd.tar
ISO     := $(BUILD)/slopos.iso
SRCS    := $(wildcard src/*.c)
OBJS    := $(BUILD)/boot.o $(BUILD)/isr.o $(patsubst src/%.c,$(BUILD)/%.o,$(SRCS))
ROOTFS  := $(shell find rootfs ports -type f 2>/dev/null)
QEMU    := qemu-system-i386 -m 128
# real Linux programs: a static i386 BusyBox, built from source (make NO_BUSYBOX=1 to skip)
BUSYBOX := $(if $(NO_BUSYBOX),,$(BUILD)/linux/busybox)

.PHONY: all iso run run-serial run-iso test clean site serve

all: $(KERNEL) $(INITRD)

iso: $(ISO)

$(BUILD):
	mkdir -p $@

$(BUILD)/boot.o: src/boot.asm | $(BUILD)
	$(AS) -f elf32 $< -o $@

$(BUILD)/isr.o: src/isr.asm | $(BUILD)
	$(AS) -f elf32 $< -o $@

$(BUILD)/linux/busybox: scripts/build-busybox.sh scripts/busybox.config-fragment
	scripts/build-busybox.sh $(BUILD)/linux

$(BUILD)/%.o: src/%.c $(wildcard src/*.h) | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(KERNEL): $(OBJS) src/linker.ld
	$(LD) $(LDFLAGS) $(OBJS) -o $@

# The initrd is a plain ustar archive: rootfs/ plus the ports tree (plus BusyBox).
$(INITRD): $(ROOTFS) $(BUSYBOX) | $(BUILD)
	rm -rf $(BUILD)/root && mkdir -p $(BUILD)/root/usr/ports
	cp -r rootfs/. $(BUILD)/root/
	cp -r ports/. $(BUILD)/root/usr/ports/
	$(if $(BUSYBOX),mkdir -p $(BUILD)/root/bin $(BUILD)/root/usr/share/busybox && cp $(BUSYBOX) $(BUILD)/root/bin/busybox && $(BUSYBOX) --list > $(BUILD)/root/usr/share/busybox/applets)
	tar --format=ustar --owner=0 --group=0 --sort=name --mtime=@0 -cf $@ -C $(BUILD)/root .

$(ISO): $(KERNEL) $(INITRD) grub.cfg
	rm -rf $(BUILD)/isodir && mkdir -p $(BUILD)/isodir/boot/grub
	cp $(KERNEL) $(INITRD) $(BUILD)/isodir/boot/
	cp grub.cfg $(BUILD)/isodir/boot/grub/grub.cfg
	grub-mkrescue -o $@ $(BUILD)/isodir 2>/dev/null

# VGA window + PS/2 keyboard
run: all
	$(QEMU) -kernel $(KERNEL) -initrd $(INITRD)

# Headless: the shell on your terminal over COM1 (Ctrl-A X to quit)
run-serial: all
	$(QEMU) -kernel $(KERNEL) -initrd $(INITRD) -nographic

run-iso: iso
	$(QEMU) -cdrom $(ISO)

test: iso
	python3 tests/run_tests.py $(ISO)
	python3 tests/gui_test.py $(ISO)

clean:
	rm -rf $(BUILD)

# The website: index + ISO + in-browser demo (v86), into build/site
site: iso
	scripts/fetch-v86.sh $(BUILD)/v86
	python3 site/build.py $(ISO) $(BUILD)/v86 $(BUILD)/site

serve: site
	cd $(BUILD)/site && python3 -m http.server 8000
