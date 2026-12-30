#include "kernel.h"

#define DEBUG_MAX_TRANSFER 4096
#define RFLAGS_TF 0x100ULL
#define RFLAGS_USER_MASK 0xed5ULL

int debug_is_traced(struct task *task) {
    return task && task->tracer_pid != 0;
}

static void wake_tracer_and_parent(struct task *task) {
    struct task *parent = task_find(task->ppid);
    if (parent) signal_send(parent, SIGCHLD);
    if (task->tracer_pid && task->tracer_pid != task->ppid) {
        struct task *tracer = task_find(task->tracer_pid);
        if (tracer) task_wake(tracer);
    }
}

void debug_stop(regs_t *regs, int sig) {
    struct task *task = current_task;
    task->debug_regs = regs;
    task->stop_signal = sig;
    task->stop_reported = 0;
    task->state = TASK_STOPPED;
    wake_tracer_and_parent(task);
    schedule();
    if (task->debug_regs == regs) {
        task->debug_regs = NULL;
        task->stop_reported = 1;
    }
}

int debug_handle_trap(regs_t *regs) {
    if (regs->int_no != 1 && regs->int_no != 3) return 0;
    if (!debug_is_traced(current_task)) return 0;
    if (regs->int_no == 3 && regs->rip > USER_BASE) regs->rip -= 1;
    regs->rflags &= ~RFLAGS_TF;
    debug_stop(regs, SIGTRAP);
    signal_deliver(regs);
    return 1;
}

void debug_exec_stop(regs_t *regs) {
    if (!debug_is_traced(current_task)) return;
    debug_stop(regs, SIGTRAP);
}

static struct task *debug_target(int pid, int *error) {
    struct task *target = task_find(pid);
    if (!target || target->state == TASK_DEAD || target->state == TASK_ZOMBIE) {
        *error = -ESRCH;
        return NULL;
    }
    if (pid <= 1 || !target->is_user || target == current_task) {
        *error = -EPERM;
        return NULL;
    }
    if (target->tracer_pid != current_task->pid && current_task->euid != 0) {
        *error = -EPERM;
        return NULL;
    }
    *error = 0;
    return target;
}

static int debug_require_stopped(struct task *target) {
    if (target->state != TASK_STOPPED || !target->debug_regs) return -ESRCH;
    return 0;
}

static void debug_resume(struct task *target, int sig, int step) {
    regs_t *regs = target->debug_regs;
    if (regs) {
        if (step) regs->rflags |= RFLAGS_TF;
        else regs->rflags &= ~RFLAGS_TF;
    }
    target->debug_regs = NULL;
    target->stop_reported = 1;
    target->state = TASK_READY;
    if (sig) signal_send(target, sig);
}

static int break_cow_page(struct task *target, uint64_t addr, uint64_t pte) {
    uint64_t old_phys = pte & PAGE_MASK;
    uint64_t new_phys = pmm_alloc_page();
    if (!new_phys) return -ENOMEM;
    memcpy((void *)new_phys, (void *)old_phys, PAGE_SIZE);
    uint64_t flags = VMM_PRESENT | VMM_USER | (pte & VMM_NX);
    if (pte & VMM_WANT_WRITE) flags |= VMM_WRITE;
    if (vmm_unmap_no_free(target->as, addr & PAGE_MASK) != 0 ||
        vmm_map(target->as, addr & PAGE_MASK, new_phys, flags) != 0) {
        pmm_free_page(new_phys);
        return -ENOMEM;
    }
    pmm_free_page(old_phys);
    return 0;
}

static int64_t debug_mem_transfer(struct task *target, uint64_t addr,
                                  void *user_buf, uint64_t len, int write) {
    if (len == 0 || len > DEBUG_MAX_TRANSFER) return -EINVAL;
    if (addr < USER_BASE || addr + len < addr ||
        addr + len > USER_SIGTRAMP + PAGE_SIZE) return -EFAULT;
    uint8_t *bounce = kmalloc(DEBUG_MAX_TRANSFER);
    if (!bounce) return -ENOMEM;
    int64_t result = 0;
    if (write && copy_from_user(bounce, user_buf, len) != 0) {
        kfree(bounce);
        return -EFAULT;
    }
    uint64_t done = 0;
    while (done < len) {
        uint64_t cur = addr + done;
        uint64_t pte = vmm_get_pte(target->as, cur);
        if (!(pte & VMM_PRESENT) || !(pte & VMM_USER)) {
            result = done ? (int64_t)done : -EFAULT;
            break;
        }
        if (write && (pte & VMM_SHARED)) {
            result = done ? (int64_t)done : -EPERM;
            break;
        }
        if (write && (pte & VMM_COW) &&
            pmm_page_refcount(pte & PAGE_MASK) > 1) {
            int cow = break_cow_page(target, cur, pte);
            if (cow != 0) {
                result = done ? (int64_t)done : cow;
                break;
            }
        }
        uint64_t phys = vmm_translate(target->as, cur);
        if (!phys) {
            result = done ? (int64_t)done : -EFAULT;
            break;
        }
        uint64_t chunk = PAGE_SIZE - (cur & (PAGE_SIZE - 1));
        if (chunk > len - done) chunk = len - done;
        if (write) memcpy((void *)phys, bounce + done, chunk);
        else memcpy(bounce + done, (void *)phys, chunk);
        done += chunk;
    }
    if (!write && done > 0) {
        if (copy_to_user(user_buf, bounce, done) != 0) result = -EFAULT;
        else result = (int64_t)done;
    } else if (write && done > 0 && result == 0) {
        result = (int64_t)done;
    }
    kfree(bounce);
    return result;
}

static void fill_user_regs(struct jdbg_regs *out, regs_t *regs) {
    memset(out, 0, sizeof(*out));
    out->rax = regs->rax;
    out->rbx = regs->rbx;
    out->rcx = regs->rcx;
    out->rdx = regs->rdx;
    out->rsi = regs->rsi;
    out->rdi = regs->rdi;
    out->rbp = regs->rbp;
    out->rsp = regs->user_rsp;
    out->r8 = regs->r8;
    out->r9 = regs->r9;
    out->r10 = regs->r10;
    out->r11 = regs->r11;
    out->r12 = regs->r12;
    out->r13 = regs->r13;
    out->r14 = regs->r14;
    out->r15 = regs->r15;
    out->rip = regs->rip;
    out->rflags = regs->rflags;
}

static int apply_user_regs(regs_t *regs, struct jdbg_regs *in) {
    if (in->rip < USER_BASE || in->rip >= USER_SIGTRAMP + PAGE_SIZE) return -EINVAL;
    if (in->rsp < USER_BASE || in->rsp > USER_SIGTRAMP + PAGE_SIZE) return -EINVAL;
    regs->rax = in->rax;
    regs->rbx = in->rbx;
    regs->rcx = in->rcx;
    regs->rdx = in->rdx;
    regs->rsi = in->rsi;
    regs->rdi = in->rdi;
    regs->rbp = in->rbp;
    regs->user_rsp = in->rsp;
    regs->r8 = in->r8;
    regs->r9 = in->r9;
    regs->r10 = in->r10;
    regs->r11 = in->r11;
    regs->r12 = in->r12;
    regs->r13 = in->r13;
    regs->r14 = in->r14;
    regs->r15 = in->r15;
    regs->rip = in->rip;
    regs->rflags = (in->rflags & RFLAGS_USER_MASK) | 0x202ULL;
    return 0;
}

int64_t debug_syscall(regs_t *regs) {
    int request = (int)regs->rdi;
    int pid = (int)regs->rsi;
    uint64_t addr = regs->rdx;
    void *user_buf = (void *)regs->r10;
    uint64_t len = regs->r8;
    if (request == JDBG_TRACEME) {
        if (current_task->tracer_pid &&
            current_task->tracer_pid != current_task->ppid) return -EPERM;
        if (current_task->ppid <= 0 || !task_find(current_task->ppid)) return -EPERM;
        current_task->tracer_pid = current_task->ppid;
        return 0;
    }
    if (request == JDBG_ATTACH) {
        if (current_task->euid != 0) return -EPERM;
        struct task *target = task_find(pid);
        if (!target || target->state == TASK_ZOMBIE || target->state == TASK_DEAD)
            return -ESRCH;
        if (pid <= 1 || !target->is_user || target == current_task) return -EPERM;
        if (target->tracer_pid) return -EBUSY;
        if (target->state == TASK_STOPPED) return -EBUSY;
        target->tracer_pid = current_task->pid;
        signal_send(target, SIGSTOP);
        return 0;
    }
    int error = 0;
    struct task *target = debug_target(pid, &error);
    if (!target) {
        if (request == JDBG_WAIT) {
            struct task *any = task_find(pid);
            if (any && any->state == TASK_ZOMBIE &&
                (any->tracer_pid == current_task->pid || current_task->euid == 0))
                return 0;
        }
        return error;
    }
    switch (request) {
    case JDBG_DETACH:
        if (target->state == TASK_STOPPED && target->debug_regs)
            debug_resume(target, 0, 0);
        target->tracer_pid = 0;
        return 0;
    case JDBG_CONT:
    case JDBG_STEP: {
        int sig = (int)addr;
        if (sig < 0 || sig >= SIG_COUNT || sig == SIGSTOP) return -EINVAL;
        error = debug_require_stopped(target);
        if (error) return error;
        debug_resume(target, sig, request == JDBG_STEP);
        return 0;
    }
    case JDBG_GETREGS: {
        error = debug_require_stopped(target);
        if (error) return error;
        struct jdbg_regs out;
        fill_user_regs(&out, target->debug_regs);
        return copy_to_user(user_buf, &out, sizeof(out)) == 0 ? 0 : -EFAULT;
    }
    case JDBG_SETREGS: {
        error = debug_require_stopped(target);
        if (error) return error;
        struct jdbg_regs in;
        if (copy_from_user(&in, user_buf, sizeof(in)) != 0) return -EFAULT;
        return apply_user_regs(target->debug_regs, &in);
    }
    case JDBG_PEEK:
    case JDBG_POKE:
        error = debug_require_stopped(target);
        if (error) return error;
        return debug_mem_transfer(target, addr, user_buf, len,
                                  request == JDBG_POKE);
    case JDBG_KILL:
        target->debug_regs = NULL;
        target->stop_reported = 1;
        signal_send(target, SIGKILL);
        if (target->state == TASK_STOPPED) target->state = TASK_READY;
        return 0;
    case JDBG_WAIT:
        for (;;) {
            if (target->state == TASK_ZOMBIE || target->state == TASK_DEAD)
                return 0;
            if (target->state == TASK_STOPPED && target->debug_regs &&
                !target->stop_reported) {
                target->stop_reported = 1;
                return target->stop_signal ? target->stop_signal : SIGSTOP;
            }
            if (signal_interrupt_pending(current_task) & ~(1ULL << SIGCHLD))
                return -EINTR;
            current_task->state = TASK_BLOCKED;
            schedule();
            target = task_find(pid);
            if (!target) return 0;
            if (target->tracer_pid != current_task->pid &&
                current_task->euid != 0) return -EPERM;
        }
    default:
        return -EINVAL;
    }
}
