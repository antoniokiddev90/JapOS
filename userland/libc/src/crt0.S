bits 64
section .text
global _start
extern __libc_start
_start:
    xor rbp, rbp
    mov rdi, [rsp]
    lea rsi, [rsp + 8]
    lea rdx, [rsi + rdi * 8 + 8]
    and rsp, -16
    call __libc_start
    mov rdi, rax
    mov rax, 60
    int 0x80
.hang:
    jmp .hang
