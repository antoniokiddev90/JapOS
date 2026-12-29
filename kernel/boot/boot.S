bits 32
section .multiboot
align 8
header_start:
    dd 0xe85250d6
    dd 0
    dd header_end - header_start
    dd -(0xe85250d6 + 0 + (header_end - header_start))
    align 8
    dw 5
    dw 0
    dd 20
    dd 1024
    dd 768
    dd 32
    align 8
    dw 0
    dw 0
    dd 8
header_end:

section .data
align 8
saved_magic: dd 0
saved_info: dd 0
gdt64:
    dq 0
    dq 0x00af9a000000ffff
    dq 0x00cf92000000ffff
gdt64_descriptor:
    dw gdt64_descriptor - gdt64 - 1
    dd gdt64

section .bss
align 4096
global boot_pml4
boot_pml4: resb 4096
boot_pdpt: resb 4096
boot_pd: resb 16384
align 16
global boot_stack_top
boot_stack: resb 65536
boot_stack_top:

section .text
global _start
extern kmain
extern __bss_start
extern __bss_end
_start:
    cli
    mov [saved_magic], eax
    mov [saved_info], ebx
    mov edi, __bss_start
    mov ecx, __bss_end
    sub ecx, edi
    xor eax, eax
    rep stosb
    mov esp, boot_stack_top
    mov eax, 0x80000000
    cpuid
    cmp eax, 0x80000001
    jb .no_long_mode
    mov eax, 0x80000001
    cpuid
    test edx, 1 << 29
    jz .no_long_mode
    mov dword [boot_pml4], boot_pdpt
    or dword [boot_pml4], 0x03
    mov ecx, 0
.pdpt_loop:
    mov eax, ecx
    shl eax, 12
    add eax, boot_pd
    or eax, 0x03
    mov [boot_pdpt + ecx * 8], eax
    inc ecx
    cmp ecx, 4
    jne .pdpt_loop
    mov ecx, 0
.pd_loop:
    mov eax, ecx
    shl eax, 21
    or eax, 0x83
    mov [boot_pd + ecx * 8], eax
    inc ecx
    cmp ecx, 2048
    jne .pd_loop
    mov eax, cr4
    or eax, (1 << 5) | (1 << 9) | (1 << 10)
    mov cr4, eax
    mov eax, boot_pml4
    mov cr3, eax
    mov ecx, 0xc0000080
    rdmsr
    or eax, 0x900
    wrmsr
    mov eax, cr0
    or eax, 0x80010023
    mov cr0, eax
    lgdt [gdt64_descriptor]
    push dword 0x08
    push dword long_mode_entry
    retf
.no_long_mode:
    cli
    hlt
    jmp .no_long_mode

bits 64
long_mode_entry:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov rsp, boot_stack_top
    xor rbp, rbp
    mov edi, [saved_magic]
    mov esi, [saved_info]
    call kmain
.hang:
    cli
    hlt
    jmp .hang
