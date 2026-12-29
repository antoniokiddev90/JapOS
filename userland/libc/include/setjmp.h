#ifndef SETJMP_H
#define SETJMP_H
typedef struct {
    long __regs[8];
} jmp_buf[1];
typedef struct {
    long __regs[8];
} sigjmp_buf[1];
int setjmp(jmp_buf env);
_Noreturn void longjmp(jmp_buf env, int val);
int _setjmp(jmp_buf env);
_Noreturn void _longjmp(jmp_buf env, int val);
int sigsetjmp(sigjmp_buf env, int savesigs);
_Noreturn void siglongjmp(sigjmp_buf env, int val);
#endif
