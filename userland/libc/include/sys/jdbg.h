#ifndef SYS_JDBG_H
#define SYS_JDBG_H
#include <stddef.h>
#include <sys/types.h>

#define JDBG_TRACEME 0
#define JDBG_ATTACH 1
#define JDBG_DETACH 2
#define JDBG_CONT 3
#define JDBG_STEP 4
#define JDBG_GETREGS 5
#define JDBG_SETREGS 6
#define JDBG_PEEK 7
#define JDBG_POKE 8
#define JDBG_KILL 9
#define JDBG_WAIT 10

struct jdbg_regs {
    unsigned long rax, rbx, rcx, rdx, rsi, rdi, rbp, rsp;
    unsigned long r8, r9, r10, r11, r12, r13, r14, r15;
    unsigned long rip, rflags;
};

long jdbg(int request, pid_t pid, unsigned long addr, void *buf, size_t len);
#endif
