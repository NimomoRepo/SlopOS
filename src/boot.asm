; SlopOS boot stub: Multiboot 1 header, stack setup, jump to C.
MB_MAGIC    equ 0x1BADB002
MB_FLAGS    equ 0x00000007          ; page-align modules, memory info, video mode
MB_CHECKSUM equ -(MB_MAGIC + MB_FLAGS)

section .multiboot
align 4
    dd MB_MAGIC
    dd MB_FLAGS
    dd MB_CHECKSUM
    dd 0, 0, 0, 0, 0                ; address fields (unused: we're ELF)
    dd 0                            ; mode_type 0 = linear framebuffer
    dd 1024, 768, 32                ; width, height, depth

section .bss
align 16
global stack_bottom
stack_bottom:
    resb 1024 * 1024                ; 1 MiB: SlopScript recurses
stack_top:

section .text
global _start
extern kmain
_start:
    cli
    mov esp, stack_top
    fninit                          ; SlopDE does a little float maths
    push ebx                        ; multiboot info pointer
    push eax                        ; multiboot magic
    call kmain
.hang:
    cli
    hlt
    jmp .hang

section .note.GNU-stack noalloc noexec nowrite progbits
