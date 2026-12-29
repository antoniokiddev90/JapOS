  .file 1 "/tmp/samples/hello.c"
  .file 2 "/home/hatch/workspace/japos/userland/libc/include/stdio.h"
  .file 3 "/tmp/chibicc-host/include/stddef.h"
  .file 4 "/tmp/chibicc-host/include/stdarg.h"
  .file 5 "/home/hatch/workspace/japos/userland/libc/include/sys/types.h"
  .file 6 "/home/hatch/workspace/japos/userland/libc/include/stdint.h"
  .local .L..8
  .data
  .type .L..8, @object
  .size .L..8, 17
  .align 16
.L..8:
  .byte 104
  .byte 101
  .byte 108
  .byte 108
  .byte 111
  .byte 44
  .byte 32
  .byte 74
  .byte 97
  .byte 112
  .byte 79
  .byte 83
  .byte 32
  .byte 37
  .byte 100
  .byte 10
  .byte 0
  .local .L..7
  .data
  .type .L..7, @object
  .size .L..7, 5
  .align 1
.L..7:
  .byte 109
  .byte 97
  .byte 105
  .byte 110
  .byte 0
  .local .L..6
  .data
  .type .L..6, @object
  .size .L..6, 5
  .align 1
.L..6:
  .byte 109
  .byte 97
  .byte 105
  .byte 110
  .byte 0
  .local .L..5
  .data
  .type .L..5, @object
  .size .L..5, 12
  .align 1
.L..5:
  .byte 95
  .byte 95
  .byte 118
  .byte 97
  .byte 95
  .byte 97
  .byte 114
  .byte 103
  .byte 95
  .byte 102
  .byte 112
  .byte 0
  .local .L..4
  .data
  .type .L..4, @object
  .size .L..4, 12
  .align 1
.L..4:
  .byte 95
  .byte 95
  .byte 118
  .byte 97
  .byte 95
  .byte 97
  .byte 114
  .byte 103
  .byte 95
  .byte 102
  .byte 112
  .byte 0
  .local .L..3
  .data
  .type .L..3, @object
  .size .L..3, 12
  .align 1
.L..3:
  .byte 95
  .byte 95
  .byte 118
  .byte 97
  .byte 95
  .byte 97
  .byte 114
  .byte 103
  .byte 95
  .byte 103
  .byte 112
  .byte 0
  .local .L..2
  .data
  .type .L..2, @object
  .size .L..2, 12
  .align 1
.L..2:
  .byte 95
  .byte 95
  .byte 118
  .byte 97
  .byte 95
  .byte 97
  .byte 114
  .byte 103
  .byte 95
  .byte 103
  .byte 112
  .byte 0
  .local .L..1
  .data
  .type .L..1, @object
  .size .L..1, 13
  .align 1
.L..1:
  .byte 95
  .byte 95
  .byte 118
  .byte 97
  .byte 95
  .byte 97
  .byte 114
  .byte 103
  .byte 95
  .byte 109
  .byte 101
  .byte 109
  .byte 0
  .local .L..0
  .data
  .type .L..0, @object
  .size .L..0, 13
  .align 1
.L..0:
  .byte 95
  .byte 95
  .byte 118
  .byte 97
  .byte 95
  .byte 97
  .byte 114
  .byte 103
  .byte 95
  .byte 109
  .byte 101
  .byte 109
  .byte 0
  .globl main
  .text
  .type main, @function
main:
  push %rbp
  mov %rsp, %rbp
  sub $16, %rsp
  mov %rsp, -8(%rbp)
  .loc 1 3
  .loc 1 3
  .loc 1 3
  .loc 1 3
  mov $42, %rax
  push %rax
  .loc 1 3
  .loc 1 3
  lea .L..8(%rip), %rax
  push %rax
  .loc 1 3
  mov printf@GOTPCREL(%rip), %rax
  pop %rdi
  pop %rsi
  mov %rax, %r10
  mov $0, %rax
  call *%r10
  add $0, %rsp
  .loc 1 4
  .loc 1 4
  .loc 1 4
  mov $0, %rax
  jmp .L.return.main
  mov $0, %rax
.L.return.main:
  mov %rbp, %rsp
  pop %rbp
  ret
  .local __va_arg_fp
  .text
  .type __va_arg_fp, @function
__va_arg_fp:
  push %rbp
  mov %rsp, %rbp
  sub $48, %rsp
  mov %rsp, -24(%rbp)
  mov %rdi, -32(%rbp)
  mov %esi, -36(%rbp)
  mov %edx, -40(%rbp)
  .loc 4 36
  .loc 4 36
  .loc 4 36
  .loc 4 36
  .loc 4 36
  .loc 4 36
  lea -32(%rbp), %rax
  mov (%rax), %rax
  add $4, %rax
  movsxd (%rax), %rax
  push %rax
  .loc 4 36
  .loc 4 36
  mov $112, %rax
  pop %rdi
  cmp %edi, %eax
  setbe %al
  movzb %al, %rax
  cmp $0, %eax
  je  .L.else.1
  .loc 4 37
  .loc 4 37
  .loc 4 37
  .loc 4 37
  .loc 4 37
  lea -40(%rbp), %rax
  movsxd (%rax), %rax
  push %rax
  .loc 4 37
  .loc 4 37
  lea -36(%rbp), %rax
  movsxd (%rax), %rax
  push %rax
  .loc 4 37
  .loc 4 37
  lea -32(%rbp), %rax
  mov (%rax), %rax
  push %rax
  .loc 4 37
  lea __va_arg_mem(%rip), %rax
  pop %rdi
  pop %rsi
  pop %rdx
  mov %rax, %r10
  mov $0, %rax
  call *%r10
  add $0, %rsp
  jmp .L.return.__va_arg_fp
  jmp .L.end.1
.L.else.1:
.L.end.1:
  .loc 4 39
  .loc 4 39
  .loc 4 39
  .loc 4 39
  .loc 4 39
  .loc 4 39
  .loc 4 39
  .loc 4 39
  mov $8, %rcx
  lea -16(%rbp), %rdi
  mov $0, %al
  rep stosb
  .loc 4 39
  lea -16(%rbp), %rax
  push %rax
  .loc 4 39
  .loc 4 39
  .loc 4 39
  .loc 4 39
  .loc 4 39
  .loc 4 39
  mov $1, %rax
  push %rax
  .loc 4 39
  .loc 4 39
  .loc 4 39
  lea -32(%rbp), %rax
  mov (%rax), %rax
  add $4, %rax
  movsxd (%rax), %rax
  mov %eax, %eax
  pop %rdi
  imul %rdi, %rax
  push %rax
  .loc 4 39
  .loc 4 39
  .loc 4 39
  lea -32(%rbp), %rax
  mov (%rax), %rax
  add $16, %rax
  mov (%rax), %rax
  pop %rdi
  add %rdi, %rax
  pop %rdi
  mov %rax, (%rdi)
  .loc 4 40
  .loc 4 40
  .loc 4 40
  lea -8(%rbp), %rax
  push %rax
  .loc 4 40
  .loc 4 40
  .loc 4 40
  lea -32(%rbp), %rax
  mov (%rax), %rax
  pop %rdi
  mov %rax, (%rdi)
  .loc 4 40
  .loc 4 40
  lea -8(%rbp), %rax
  mov (%rax), %rax
  add $4, %rax
  push %rax
  .loc 4 40
  .loc 4 40
  .loc 4 40
  .loc 4 40
  mov $8, %rax
  push %rax
  .loc 4 40
  .loc 4 40
  .loc 4 40
  lea -8(%rbp), %rax
  mov (%rax), %rax
  add $4, %rax
  movsxd (%rax), %rax
  pop %rdi
  add %edi, %eax
  pop %rdi
  mov %eax, (%rdi)
  .loc 4 41
  .loc 4 41
  .loc 4 41
  lea -16(%rbp), %rax
  mov (%rax), %rax
  jmp .L.return.__va_arg_fp
.L.return.__va_arg_fp:
  mov %rbp, %rsp
  pop %rbp
  ret
  .local __va_arg_gp
  .text
  .type __va_arg_gp, @function
__va_arg_gp:
  push %rbp
  mov %rsp, %rbp
  sub $48, %rsp
  mov %rsp, -24(%rbp)
  mov %rdi, -32(%rbp)
  mov %esi, -36(%rbp)
  mov %edx, -40(%rbp)
  .loc 4 27
  .loc 4 27
  .loc 4 27
  .loc 4 27
  .loc 4 27
  .loc 4 27
  lea -32(%rbp), %rax
  mov (%rax), %rax
  add $0, %rax
  movsxd (%rax), %rax
  push %rax
  .loc 4 27
  .loc 4 27
  mov $48, %rax
  pop %rdi
  cmp %edi, %eax
  setbe %al
  movzb %al, %rax
  cmp $0, %eax
  je  .L.else.2
  .loc 4 28
  .loc 4 28
  .loc 4 28
  .loc 4 28
  .loc 4 28
  lea -40(%rbp), %rax
  movsxd (%rax), %rax
  push %rax
  .loc 4 28
  .loc 4 28
  lea -36(%rbp), %rax
  movsxd (%rax), %rax
  push %rax
  .loc 4 28
  .loc 4 28
  lea -32(%rbp), %rax
  mov (%rax), %rax
  push %rax
  .loc 4 28
  lea __va_arg_mem(%rip), %rax
  pop %rdi
  pop %rsi
  pop %rdx
  mov %rax, %r10
  mov $0, %rax
  call *%r10
  add $0, %rsp
  jmp .L.return.__va_arg_gp
  jmp .L.end.2
.L.else.2:
.L.end.2:
  .loc 4 30
  .loc 4 30
  .loc 4 30
  .loc 4 30
  .loc 4 30
  .loc 4 30
  .loc 4 30
  .loc 4 30
  mov $8, %rcx
  lea -16(%rbp), %rdi
  mov $0, %al
  rep stosb
  .loc 4 30
  lea -16(%rbp), %rax
  push %rax
  .loc 4 30
  .loc 4 30
  .loc 4 30
  .loc 4 30
  .loc 4 30
  .loc 4 30
  mov $1, %rax
  push %rax
  .loc 4 30
  .loc 4 30
  .loc 4 30
  lea -32(%rbp), %rax
  mov (%rax), %rax
  add $0, %rax
  movsxd (%rax), %rax
  mov %eax, %eax
  pop %rdi
  imul %rdi, %rax
  push %rax
  .loc 4 30
  .loc 4 30
  .loc 4 30
  lea -32(%rbp), %rax
  mov (%rax), %rax
  add $16, %rax
  mov (%rax), %rax
  pop %rdi
  add %rdi, %rax
  pop %rdi
  mov %rax, (%rdi)
  .loc 4 31
  .loc 4 31
  .loc 4 31
  lea -8(%rbp), %rax
  push %rax
  .loc 4 31
  .loc 4 31
  .loc 4 31
  lea -32(%rbp), %rax
  mov (%rax), %rax
  pop %rdi
  mov %rax, (%rdi)
  .loc 4 31
  .loc 4 31
  lea -8(%rbp), %rax
  mov (%rax), %rax
  add $0, %rax
  push %rax
  .loc 4 31
  .loc 4 31
  .loc 4 31
  .loc 4 31
  mov $8, %rax
  push %rax
  .loc 4 31
  .loc 4 31
  .loc 4 31
  lea -8(%rbp), %rax
  mov (%rax), %rax
  add $0, %rax
  movsxd (%rax), %rax
  pop %rdi
  add %edi, %eax
  pop %rdi
  mov %eax, (%rdi)
  .loc 4 32
  .loc 4 32
  .loc 4 32
  lea -16(%rbp), %rax
  mov (%rax), %rax
  jmp .L.return.__va_arg_gp
.L.return.__va_arg_gp:
  mov %rbp, %rsp
  pop %rbp
  ret
  .local __va_arg_mem
  .text
  .type __va_arg_mem, @function
__va_arg_mem:
  push %rbp
  mov %rsp, %rbp
  sub $32, %rsp
  mov %rsp, -16(%rbp)
  mov %rdi, -24(%rbp)
  mov %esi, -28(%rbp)
  mov %edx, -32(%rbp)
  .loc 4 19
  .loc 4 19
  .loc 4 19
  .loc 4 19
  .loc 4 19
  .loc 4 19
  .loc 4 19
  .loc 4 19
  .loc 4 19
  mov $8, %rcx
  lea -8(%rbp), %rdi
  mov $0, %al
  rep stosb
  .loc 4 19
  lea -8(%rbp), %rax
  push %rax
  .loc 4 19
  .loc 4 19
  .loc 4 19
  lea -24(%rbp), %rax
  mov (%rax), %rax
  add $8, %rax
  mov (%rax), %rax
  pop %rdi
  mov %rax, (%rdi)
  .loc 4 20
  .loc 4 20
  .loc 4 20
  .loc 4 20
  lea -32(%rbp), %rax
  movsxd (%rax), %rax
  push %rax
  .loc 4 20
  .loc 4 20
  mov $8, %rax
  pop %rdi
  cmp %edi, %eax
  setl %al
  movzb %al, %rax
  cmp $0, %eax
  je  .L.else.3
  .loc 4 21
  .loc 4 21
  lea -8(%rbp), %rax
  push %rax
  .loc 4 21
  .loc 4 21
  .loc 4 21
  .loc 4 21
  mov $16, %rax
  movsxd %eax, %rax
  push %rax
  .loc 4 21
  .loc 4 21
  .loc 4 21
  .loc 4 21
  mov $16, %rax
  movsxd %eax, %rax
  push %rax
  .loc 4 21
  .loc 4 21
  .loc 4 21
  .loc 4 21
  .loc 4 21
  .loc 4 21
  mov $1, %rax
  push %rax
  .loc 4 21
  .loc 4 21
  mov $15, %rax
  movsxd %eax, %rax
  pop %rdi
  imul %rdi, %rax
  push %rax
  .loc 4 21
  .loc 4 21
  lea -8(%rbp), %rax
  mov (%rax), %rax
  pop %rdi
  add %rdi, %rax
  pop %rdi
  mov $0, %rdx
  div %rdi
  pop %rdi
  imul %rdi, %rax
  pop %rdi
  mov %rax, (%rdi)
  jmp .L.end.3
.L.else.3:
.L.end.3:
  .loc 4 22
  .loc 4 22
  .loc 4 22
  lea -24(%rbp), %rax
  mov (%rax), %rax
  add $8, %rax
  push %rax
  .loc 4 22
  .loc 4 22
  .loc 4 22
  .loc 4 22
  mov $8, %rax
  movsxd %eax, %rax
  push %rax
  .loc 4 22
  .loc 4 22
  .loc 4 22
  .loc 4 22
  mov $8, %rax
  movsxd %eax, %rax
  push %rax
  .loc 4 22
  .loc 4 22
  .loc 4 22
  .loc 4 22
  mov $7, %rax
  movsxd %eax, %rax
  push %rax
  .loc 4 22
  .loc 4 22
  .loc 4 22
  .loc 4 22
  lea -28(%rbp), %rax
  movsxd (%rax), %rax
  movsxd %eax, %rax
  push %rax
  .loc 4 22
  .loc 4 22
  .loc 4 22
  lea -8(%rbp), %rax
  mov (%rax), %rax
  pop %rdi
  add %rdi, %rax
  pop %rdi
  add %rdi, %rax
  pop %rdi
  mov $0, %rdx
  div %rdi
  pop %rdi
  imul %rdi, %rax
  pop %rdi
  mov %rax, (%rdi)
  .loc 4 23
  .loc 4 23
  .loc 4 23
  lea -8(%rbp), %rax
  mov (%rax), %rax
  jmp .L.return.__va_arg_mem
.L.return.__va_arg_mem:
  mov %rbp, %rsp
  pop %rbp
  ret
