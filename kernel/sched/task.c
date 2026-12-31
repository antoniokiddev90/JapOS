#include "kernel.h"

struct task *task_list;
static int next_pid = 1;
static __attribute__((aligned(16))) uint8_t default_fxstate[512];
extern char boot_stack_top;

static int timeslice_for(int priority) {
    if (priority < 1) priority = 1;
    if (priority > 10) priority = 10;
    return (11 - priority) * 2;
}
static void kernel_thread_entry(void) {
    sti();
    struct task *task = current_task;
    task->entry_func(task->entry_arg);
    task_exit(0);
}
static void user_task_entry(void) {
    struct task *task = current_task;
    uint64_t rip = task->user_rip;
    uint64_t rsp = task->user_rsp;
    bkl_release();
    enter_user(rip, rsp);
}
static void fork_child_entry(void) {
    struct task *task = current_task;
    if (task->pending & ~task->blocked) signal_deliver(&task->fork_regs);
    bkl_release();
    return_to_user(&task->fork_regs);
}
static void setup_task_stack(struct task *task, void (*entry)(void)) {
    uint64_t *stack = (uint64_t *)(task->kernel_stack_top - 8 * sizeof(uint64_t));
    for (int i = 0; i < 6; i++) stack[i] = 0;
    stack[6] = 0x202;
    stack[7] = (uint64_t)entry;
    task->kernel_rsp = (uint64_t)stack;
}
static struct task *task_alloc(const char *name, int priority) {
    struct task *task = kmalloc(sizeof(*task));
    if (!task) return NULL;
    memset(task, 0, sizeof(*task));
    task->pid = next_pid++;
    task->ppid = current_task ? current_task->pid : 0;
    task->pgid = current_task ? current_task->pgid : task->pid;
    task->state = TASK_READY;
    task->cpu = -1;
    task->last_cpu = current_task ? current_task->last_cpu : 0;
    task->bkl_depth = 1;
    task->priority = priority >= 1 && priority <= 10 ? priority : 5;
    task->timeslice = timeslice_for(task->priority);
    task->ticks_left = task->timeslice;
    task->kernel_stack_base = (uint64_t)kmalloc(32768);
    task->kernel_stack_top = task->kernel_stack_base + 32768;
    strcpy(task->cwd, current_task ? current_task->cwd : "/");
    if (current_task) {
        task->uid = current_task->uid;
        task->gid = current_task->gid;
        task->euid = current_task->euid;
        task->egid = current_task->egid;
        task->ngroups = current_task->ngroups;
        memcpy(task->groups, current_task->groups, sizeof(task->groups));
    }
    strncpy(task->name, name, sizeof(task->name) - 1);
    memcpy(task->fxstate, default_fxstate, sizeof(task->fxstate));
    task->next = task_list;
    task_list = task;
    return task;
}
void sched_init(void) {
    __asm__ volatile("fninit");
    uint32_t mxcsr = 0x1f80;
    __asm__ volatile("ldmxcsr %0" : : "m"(mxcsr));
    __asm__ volatile("fxsave %0" : "=m"(default_fxstate));
    struct task *idle = kmalloc(sizeof(*idle));
    memset(idle, 0, sizeof(*idle));
    idle->pid = 0;
    idle->ppid = 0;
    idle->pgid = 0;
    idle->state = TASK_RUNNING;
    idle->priority = 10;
    idle->timeslice = 2;
    idle->ticks_left = 2;
    idle->kernel_stack_base = (uint64_t)&boot_stack_top - 65536;
    idle->kernel_stack_top = (uint64_t)&boot_stack_top;
    idle->as = &kernel_as;
    strcpy(idle->cwd, "/");
    strcpy(idle->name, "idle");
    idle->next = NULL;
    idle->cpu = 0;
    idle->last_cpu = 0;
    task_list = idle;
    cpus[0].idle = idle;
    current_task = idle;
    kprintf("sched: preemptive priority scheduler ready\n");
}
struct task *task_create_kernel(const char *name, void (*func)(void *), void *arg, int priority) {
    struct task *task = task_alloc(name, priority);
    if (!task) return NULL;
    task->as = &kernel_as;
    task->entry_func = func;
    task->entry_arg = arg;
    setup_task_stack(task, kernel_thread_entry);
    return task;
}
struct task *task_create_user(const char *name, struct address_space *as, uint64_t rip, uint64_t rsp) {
    struct task *task = task_alloc(name, 5);
    if (!task) return NULL;
    task->as = as;
    task->user_rip = rip;
    task->user_rsp = rsp;
    task->is_user = 1;
    setup_task_stack(task, user_task_entry);
    return task;
}
struct task *task_find(int pid) {
    for (struct task *task = task_list; task; task = task->next) {
        if (task->pid == pid && task->state != TASK_DEAD) return task;
    }
    return NULL;
}
int sched_ready_count(void) {
    int count = 0;
    for (struct task *task = task_list; task; task = task->next) {
        if (task->state == TASK_READY && task->pid != 0) count++;
    }
    return count;
}
void schedule(void) {
    cli();
    if (!current_task) return;
    struct cpu_info *cpu = smp_this_cpu();
    need_resched = 0;
    struct task *best = NULL;
    int best_effective = 100;
    int best_affinity = 0;
    for (struct task *task = task_list; task; task = task->next) {
        if (task->state != TASK_READY) continue;
        if (task->pid == 0) continue;
        int aging = (int)(task->wait_ticks / 200);
        if (aging > 5) aging = 5;
        int effective = task->priority - aging;
        int affinity = task->last_cpu == cpu->cpu_id ? 1 : 0;
        if (!best || effective < best_effective ||
            (effective == best_effective && affinity > best_affinity) ||
            (effective == best_effective && affinity == best_affinity &&
             task->wait_ticks > best->wait_ticks)) {
            best = task;
            best_effective = effective;
            best_affinity = affinity;
        }
    }
    struct task *prev = current_task;
    if (!best) {
        if (prev->state == TASK_RUNNING || prev->state == TASK_READY) {
            prev->state = TASK_RUNNING;
            prev->cpu = cpu->cpu_id;
            prev->last_cpu = cpu->cpu_id;
            prev->ticks_left = timeslice_for(prev->priority);
            return;
        }
        best = cpu->idle;
        if (!best || best == prev) return;
    }
    if (best == prev) {
        prev->state = TASK_RUNNING;
        return;
    }
    if (prev->state == TASK_RUNNING) prev->state = TASK_READY;
    prev->cpu = -1;
    best->state = TASK_RUNNING;
    best->cpu = cpu->cpu_id;
    best->last_cpu = cpu->cpu_id;
    best->wait_ticks = 0;
    best->ticks_left = timeslice_for(best->priority);
    cpu->idle_waiting = 0;
    smp_lapic_timer_set_masked(best == cpu->idle);
    __asm__ volatile("fxsave %0" : "=m"(prev->fxstate));
    __asm__ volatile("fxrstor %0" : : "m"(best->fxstate));
    current_task = best;
    tss_set_rsp0(best->kernel_stack_top);
    if (best->as) vmm_switch(best->as);
    bkl_transfer(best);
    smp_kick_idle_if_needed();
    switch_context(&prev->kernel_rsp, best->kernel_rsp);
}
void idle_loop(void) {
    struct cpu_info *cpu = smp_this_cpu();
    for (;;) {
        cli();
        bkl_acquire();
        schedule();
        cpu->idle_waiting = 1;
        int ready = sched_ready_count();
        bkl_release();
        if (ready > 0) continue;
        cli();
        if (need_resched) {
            need_resched = 0;
            sti();
            continue;
        }
        smp_lapic_timer_set_masked(1);
        __asm__ volatile("sti; hlt" ::: "memory");
        smp_lapic_timer_set_masked(0);
        cpu->idle_waiting = 0;
    }
}
void task_yield(void) {
    schedule();
}
void task_block(void) {
    current_task->state = TASK_BLOCKED;
    schedule();
}
void task_wake(struct task *task) {
    if (task && task->state == TASK_BLOCKED) {
        task->state = TASK_READY;
        smp_kick_idle_if_needed();
    }
}
void timer_tick(void) {
    tick_count++;
    i8042_poll();
    jmod_irq_tick();
    for (struct task *task = task_list; task; task = task->next) {
        if (task->state == TASK_READY) task->wait_ticks++;
        if (task->state == TASK_BLOCKED && task->sleep_until && task->sleep_until <= tick_count) {
            task->sleep_until = 0;
            task->state = TASK_READY;
        }
        if (task->alarm_tick_set && task->alarm_at <= tick_count) {
            task->alarm_tick_set = 0;
            signal_send(task, SIGALRM);
        }
    }
    if (current_task && current_task != smp_this_cpu()->idle) {
        if (--current_task->ticks_left <= 0) need_resched = 1;
    } else if (sched_ready_count() > 0) {
        need_resched = 1;
    }
    smp_kick_idle_if_needed();
}
void task_exit(int code) {
    struct task *task = current_task;
    jmod_task_exit(task);
    cli();
    for (int i = 0; i < MAX_FDS; i++) {
        if (task->fds[i]) {
            file_put(task->fds[i]);
            task->fds[i] = NULL;
        }
    }
    if (console_fg_pid == task->pid) console_fg_pid = task->ppid;
    task->exit_code = code;
    task->state = TASK_ZOMBIE;
    for (struct task *child = task_list; child; child = child->next) {
        if (child->ppid == task->pid && child->state != TASK_DEAD) child->ppid = 1;
        if (child->tracer_pid == task->pid && child->state != TASK_DEAD) {
            child->tracer_pid = 0;
            if (child->state == TASK_STOPPED && child->debug_regs) {
                child->debug_regs = NULL;
                child->stop_reported = 1;
                child->state = TASK_READY;
            }
        }
    }
    if (task->tracer_pid && task->tracer_pid != task->ppid) {
        struct task *tracer = task_find(task->tracer_pid);
        if (tracer) task_wake(tracer);
    }
    task->debug_regs = NULL;
    struct task *parent = task_find(task->ppid);
    if (parent) {
        signal_send(parent, SIGCHLD);
        if (parent->state == TASK_BLOCKED) parent->state = TASK_READY;
    }
    if (task->pid == 1) panic("init exited");
    if (task->as && task->as != &kernel_as) {
        struct address_space *as = task->as;
        task->as = &kernel_as;
        vmm_switch(&kernel_as);
        vmm_destroy_address_space(as);
    }
    schedule();
    for (;;) {
        cli();
        cpu_halt();
    }
}
int task_fork(regs_t *regs) {
    struct task *parent = current_task;
    struct address_space *as = vmm_clone_address_space(parent->as);
    if (!as) return -ENOMEM;
    struct task *child = task_alloc(parent->name, parent->priority);
    if (!child) {
        vmm_destroy_address_space(as);
        return -ENOMEM;
    }
    child->as = as;
    child->is_user = 1;
    strcpy(child->cwd, parent->cwd);
    child->uid = parent->uid;
    child->gid = parent->gid;
    child->euid = parent->euid;
    child->egid = parent->egid;
    child->ngroups = parent->ngroups;
    memcpy(child->groups, parent->groups, sizeof(child->groups));
    child->pgid = parent->pgid;
    child->jmod = NULL;
    child->blocked = parent->blocked;
    memcpy(child->handlers, parent->handlers, sizeof(child->handlers));
    for (int i = 0; i < MAX_FDS; i++) {
        child->fds[i] = parent->fds[i];
        if (child->fds[i]) file_get(child->fds[i]);
    }
    __asm__ volatile("fxsave %0" : "=m"(child->fxstate));
    child->fork_regs = *regs;
    child->fork_regs.rax = 0;
    child->user_rip = regs->rip;
    child->user_rsp = regs->user_rsp;
    setup_task_stack(child, fork_child_entry);
    child->state = TASK_READY;
    smp_kick_idle_if_needed();
    return child->pid;
}
void signal_send(struct task *task, int sig) {
    if (!task || sig <= 0 || sig >= SIG_COUNT) return;
    if (sig == SIGCONT) {
        task->pending &= ~(1ULL << SIGSTOP);
        if (task->state == TASK_STOPPED) task->state = TASK_READY;
    }
    if (sig == SIGKILL && task->state == TASK_STOPPED) task->state = TASK_READY;
    task->pending |= 1ULL << sig;
    if (task->state == TASK_BLOCKED) {
        task->state = TASK_READY;
        smp_kick_idle_if_needed();
    }
}
int signal_interrupt_pending(struct task *task) {
    if (!task) return 0;
    uint64_t pending = task->pending & ~task->blocked;
    if (task->handlers[SIGCHLD] <= 1) pending &= ~(1ULL << SIGCHLD);
    if (task->handlers[SIGCONT] <= 1) pending &= ~(1ULL << SIGCONT);
    return pending != 0;
}
void signal_deliver(regs_t *regs) {
    struct task *task = current_task;
    if (!task || task->pid == 0) return;
    for (;;) {
        uint64_t deliverable = task->pending & ~task->blocked;
        if (!deliverable) return;
        int sig = 0;
        for (int i = 1; i < SIG_COUNT; i++) {
            if (deliverable & (1ULL << i)) { sig = i; break; }
        }
        if (!sig) return;
        task->pending &= ~(1ULL << sig);
        uint64_t handler = task->handlers[sig];
        if (sig != SIGKILL && sig != SIGSTOP && handler == 1) continue;
        if (sig == SIGCHLD && handler == 0) continue;
        if (sig == SIGCONT && handler == 0) continue;
        if (sig == SIGSTOP) {
            task->state = TASK_STOPPED;
            task->stop_signal = SIGSTOP;
            task->stop_reported = 0;
            if (task->tracer_pid) task->debug_regs = regs;
            struct task *parent = task_find(task->ppid);
            if (parent && parent->state == TASK_BLOCKED) parent->state = TASK_READY;
            if (task->tracer_pid && task->tracer_pid != task->ppid) {
                struct task *tracer = task_find(task->tracer_pid);
                if (tracer) task_wake(tracer);
            }
            schedule();
            if (task->debug_regs == regs) {
                task->debug_regs = NULL;
                task->stop_reported = 1;
            }
            continue;
        }
        if (sig != SIGKILL && handler > 1 && (regs->cs & 3) == 3) {
            uint64_t frame_rsp = (regs->user_rsp - 8 - sizeof(regs_t)) & ~15ULL;
            *(uint64_t *)frame_rsp = USER_SIGTRAMP;
            memcpy((void *)(frame_rsp + 8), regs, sizeof(regs_t));
            regs->user_rsp = frame_rsp;
            regs->rip = handler;
            regs->rdi = (uint64_t)sig;
            regs->rax = 0;
            return;
        }
        kprintf("task %d (%s) terminated by signal %d\n", task->pid, task->name, sig);
        task_exit(128 + sig);
    }
}
int user_ptr_valid(const void *ptr, size_t n, int write) {
    uint64_t addr = (uint64_t)ptr;
    if (!current_task || !current_task->as) return 0;
    if (addr < USER_BASE || addr + n < addr || addr + n > USER_SIGTRAMP + PAGE_SIZE) return 0;
    if (n == 0) return 1;
    uint64_t first = addr & PAGE_MASK;
    uint64_t last = (addr + n - 1) & PAGE_MASK;
    for (uint64_t page = first; page <= last; page += PAGE_SIZE) {
        uint64_t pte = vmm_get_pte(current_task->as, page);
        if (!(pte & VMM_PRESENT) || !(pte & VMM_USER)) {
            if (page >= USER_STACK_LIMIT && page < USER_STACK_TOP && !write) continue;
            if (page >= USER_STACK_LIMIT && page < USER_STACK_TOP) {
                uint64_t phys = pmm_alloc_page();
                if (!phys) return 0;
                if (vmm_map(current_task->as, page, phys,
                            VMM_PRESENT | VMM_WRITE | VMM_USER | VMM_NX) != 0) {
                    pmm_free_page(phys);
                    return 0;
                }
                continue;
            }
            return 0;
        }
        if (write && !(pte & VMM_WRITE) && !(pte & VMM_COW)) return 0;
    }
    return 1;
}
int copy_from_user(void *dst, const void *src, size_t n) {
    if (!user_ptr_valid(src, n, 0)) return -EFAULT;
    memcpy(dst, src, n);
    return 0;
}
int copy_to_user(void *dst, const void *src, size_t n) {
    if (!user_ptr_valid(dst, n, 1)) return -EFAULT;
    uint64_t first = (uint64_t)dst & PAGE_MASK;
    uint64_t last = n ? ((uint64_t)dst + n - 1) & PAGE_MASK : first;
    for (uint64_t page = first; page <= last; page += PAGE_SIZE) {
        uint64_t pte = vmm_get_pte(current_task->as, page);
        if ((pte & VMM_COW) && vmm_handle_cow(current_task->as, page) != 0) return -EFAULT;
        if (page == last) break;
    }
    memcpy(dst, src, n);
    return 0;
}
int strncpy_from_user(char *dst, const char *src, size_t max) {
    for (size_t i = 0; i < max; i++) {
        if (!user_ptr_valid(src + i, 1, 0)) return -EFAULT;
        dst[i] = src[i];
        if (dst[i] == 0) return (int)i;
    }
    dst[max - 1] = 0;
    return -ENAMETOOLONG;
}

int task_in_group(struct task *task, uint32_t gid) {
    if (!task) return 0;
    if (task->egid == gid || task->gid == gid) return 1;
    for (int i = 0; i < task->ngroups && i < MAX_GROUPS; i++) {
        if (task->groups[i] == gid) return 1;
    }
    return 0;
}
