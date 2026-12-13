CC      := gcc
AS      := nasm
LD      := ld
CFLAGS  := -m32 -ffreestanding -fno-pic -fno-pie -fno-stack-protector -fno-builtin \
           -nostdlib -O2 -Wall -Wextra -std=gnu11
LDFLAGS := -m elf_i386 -z noexecstack -T src/linker.ld -nostdlib
BUILD   := build
KERNEL  := $(BUILD)/slopos.elf
OBJS    := $(BUILD)/boot.o $(BUILD)/kernel.o

.PHONY: all run run-serial clean

all: $(KERNEL)

$(BUILD):
	mkdir -p $@

$(BUILD)/boot.o: src/boot.asm | $(BUILD)
	$(AS) -f elf32 $< -o $@

$(BUILD)/kernel.o: src/kernel.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(KERNEL): $(OBJS) src/linker.ld
	$(LD) $(LDFLAGS) $(OBJS) -o $@

# VGA window + PS/2 keyboard
run: $(KERNEL)
	qemu-system-i386 -kernel $(KERNEL)

# Headless: console on your terminal via COM1 (Ctrl-A X to quit)
run-serial: $(KERNEL)
	qemu-system-i386 -kernel $(KERNEL) -nographic

clean:
	rm -rf $(BUILD)
