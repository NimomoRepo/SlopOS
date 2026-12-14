; SlopOS trap entry: exception stubs, the Linux int 0x80 gate, and the
; switches into and out of ring 3.
bits 32
section .text

extern isr_dispatch
extern tss

%macro ISR_NOERR 1
global isr%1
isr%1:
    push dword 0
    push dword %1
    jmp isr_common
%endmacro
%macro ISR_ERR 1
global isr%1
isr%1:
    push dword %1
    jmp isr_common
%endmacro

ISR_NOERR 0
ISR_NOERR 1
ISR_NOERR 2
ISR_NOERR 3
ISR_NOERR 4
ISR_NOERR 5
ISR_NOERR 6
ISR_NOERR 7
ISR_ERR   8
ISR_NOERR 9
ISR_ERR   10
ISR_ERR   11
ISR_ERR   12
ISR_ERR   13
ISR_ERR   14
ISR_NOERR 15
ISR_NOERR 16
ISR_ERR   17
ISR_NOERR 18
ISR_NOERR 19
ISR_NOERR 20
ISR_NOERR 32
ISR_NOERR 39
ISR_NOERR 47
ISR_NOERR 128

; stack on entry to isr_common (struct regs, low to high):
;   gs fs es ds | edi esi ebp esp ebx edx ecx eax | int_no err | eip cs eflags [useresp ss]
isr_common:
    pusha
    push ds
    push es
    push fs
    push gs
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    cld
    push esp
    call isr_dispatch
    add esp, 4
global isr_return
isr_return:
    pop gs
    pop fs
    pop es
    pop ds
    popa
    add esp, 8
    iret

; void kswitch(uint32_t *save_esp, uint32_t new_esp)
; Cooperative kernel context switch: callee-saved registers live on each stack.
global kswitch
kswitch:
    push ebp
    push ebx
    push esi
    push edi
    mov eax, [esp + 20]
    mov [eax], esp
    mov esp, [esp + 24]
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret

; A new process's kernel stack starts with kswitch's four registers, then a
; return into proc_entry, then the user trap frame it will iret through.
extern proc_bootstrap
global proc_entry
proc_entry:
    call proc_bootstrap
    jmp isr_return

; void gdt_load(void *gdtr, uint16_t tss_sel)
global gdt_load
gdt_load:
    mov eax, [esp + 4]
    lgdt [eax]
    jmp 0x08:.reload
.reload:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov ax, [esp + 8]
    ltr ax
    ret

section .note.GNU-stack noalloc noexec nowrite progbits
