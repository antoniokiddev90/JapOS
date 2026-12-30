bits 16
section .text
global ap_trampoline_start
global ap_trampoline_end
global ap_trampoline_cr3
global ap_trampoline_stack
global ap_trampoline_entry
global ap_trampoline_cpu_id
ap_trampoline_start:
    cli
    cld
    mov ax, 0x800
    mov ds, ax
    xor ax, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7c00
    lgdt [ap_gdt_descriptor - ap_trampoline_start]
    mov eax, cr0
    or eax, 1
    mov cr0, eax
    jmp dword 0x18:(0x8000 + (ap_protected - ap_trampoline_start))
bits 32
ap_protected:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov eax, cr4
    or eax, (1 << 5) | (1 << 9) | (1 << 10)
    mov cr4, eax
    mov eax, [0x8000 + (ap_trampoline_cr3 - ap_trampoline_start)]
    mov cr3, eax
    mov ecx, 0xc0000080
    rdmsr
    or eax, 0x900
    wrmsr
    mov eax, cr0
    or eax, 0x80010023
    mov cr0, eax
    jmp dword 0x08:(0x8000 + (ap_long - ap_trampoline_start))
bits 64
ap_long:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov rsp, [0x8000 + (ap_trampoline_stack - ap_trampoline_start)]
    xor rbp, rbp
    mov edi, [0x8000 + (ap_trampoline_cpu_id - ap_trampoline_start)]
    mov rax, [0x8000 + (ap_trampoline_entry - ap_trampoline_start)]
    call rax
.hang:
    cli
    hlt
    jmp .hang
align 8
ap_gdt:
    dq 0
    dq 0x00af9a000000ffff
    dq 0x00cf92000000ffff
    dq 0x00cf9a000000ffff
ap_gdt_descriptor:
    dw ap_gdt_descriptor - ap_gdt - 1
    dd 0x8000 + (ap_gdt - ap_trampoline_start)
align 8
ap_trampoline_cr3: dd 0
    dd 0
ap_trampoline_stack: dq 0
ap_trampoline_entry: dq 0
ap_trampoline_cpu_id: dd 0
    dd 0
ap_trampoline_end:
