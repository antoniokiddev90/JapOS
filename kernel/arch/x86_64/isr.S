bits 64
section .text
extern interrupt_dispatch
global isr_restore
global return_to_user
global enter_user
global switch_context
global isr_stub_table

%macro ISR_NOERR 1
global isr%1
isr%1:
    push qword 0
    push qword %1
    jmp isr_common
%endmacro

%macro ISR_ERR 1
global isr%1
isr%1:
    push qword %1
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
ISR_ERR 8
ISR_NOERR 9
ISR_ERR 10
ISR_ERR 11
ISR_ERR 12
ISR_ERR 13
ISR_ERR 14
ISR_NOERR 15
ISR_NOERR 16
ISR_ERR 17
ISR_NOERR 18
ISR_NOERR 19
ISR_NOERR 20
ISR_ERR 21
ISR_NOERR 22
ISR_NOERR 23
ISR_NOERR 24
ISR_NOERR 25
ISR_NOERR 26
ISR_NOERR 27
ISR_NOERR 28
ISR_ERR 29
ISR_ERR 30
ISR_NOERR 31
%assign i 32
%rep 16
ISR_NOERR i
%assign i i + 1
%endrep
ISR_NOERR 128
ISR_NOERR 240
ISR_NOERR 241
ISR_NOERR 242
ISR_NOERR 243
global isr_spurious
isr_spurious:
    push qword 0
    push qword 255
    jmp isr_common

isr_common:
    test byte [rsp + 24], 3
    jz .no_swapgs_entry
    swapgs
.no_swapgs_entry:
    push rax
    push rbx
    push rcx
    push rdx
    push rsi
    push rdi
    push rbp
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15
    mov rdi, rsp
    call interrupt_dispatch
isr_restore:
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rbp
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rbx
    pop rax
    test byte [rsp + 24], 3
    jz .no_swapgs_exit
    swapgs
.no_swapgs_exit:
    add rsp, 16
    iretq

return_to_user:
    mov rsp, rdi
    jmp isr_restore

enter_user:
    swapgs
    mov ax, 0x23
    mov ds, ax
    mov es, ax
    push qword 0x23
    push rsi
    push qword 0x202
    push qword 0x1b
    push rdi
    xor rax, rax
    xor rbx, rbx
    xor rcx, rcx
    xor rdx, rdx
    xor rsi, rsi
    xor rdi, rdi
    xor rbp, rbp
    xor r8, r8
    xor r9, r9
    xor r10, r10
    xor r11, r11
    xor r12, r12
    xor r13, r13
    xor r14, r14
    xor r15, r15
    iretq

switch_context:
    pushfq
    push rbx
    push rbp
    push r12
    push r13
    push r14
    push r15
    mov [rdi], rsp
    mov rsp, rsi
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbp
    pop rbx
    pop rax
    and rax, 0xad5
    push rax
    popfq
    ret

section .rodata
align 8
isr_stub_table:
%assign i 0
%rep 48
    dq isr%[i]
%assign i i + 1
%endrep
%rep 80
    dq isr_spurious
%endrep
    dq isr128
%rep 111
    dq isr_spurious
%endrep
    dq isr240
    dq isr241
    dq isr242
    dq isr243
%rep 12
    dq isr_spurious
%endrep
