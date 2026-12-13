; SlopOS boot stub: Multiboot 1 header, stack setup, jump to C.
MB_MAGIC    equ 0x1BADB002
MB_FLAGS    equ 0x00000003          ; align modules, provide memory info
MB_CHECKSUM equ -(MB_MAGIC + MB_FLAGS)

section .multiboot
align 4
    dd MB_MAGIC
    dd MB_FLAGS
    dd MB_CHECKSUM

section .bss
align 16
stack_bottom:
    resb 16384
stack_top:

section .text
global _start
extern kmain
_start:
    mov esp, stack_top
    push ebx                        ; multiboot info pointer
    push eax                        ; multiboot magic
    call kmain
.hang:
    cli
    hlt
    jmp .hang
