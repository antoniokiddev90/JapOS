#include "kernel.h"
#include "net.h"

void syscall_init(void) {
    kprintf("syscall: int 0x80 interface ready, 121 calls implemented\n");
}
static struct file *get_file(int fd) {
    if (fd < 0 || fd >= MAX_FDS) return NULL;
    return current_task->fds[fd];
}
static int alloc_fd(struct file *f) {
    for (int i = 0; i < MAX_FDS; i++) {
        if (!current_task->fds[i]) {
            current_task->fds[i] = f;
            return i;
        }
    }
    return -EMFILE;
}
static int copy_path(char *dst, const char *src) {
    return strncpy_from_user(dst, src, 512);
}
static int touch_user_write(void *ptr, size_t length) {
    if (!user_ptr_valid(ptr, length, 1)) return -EFAULT;
    if (!length) return 0;
    uint64_t first = (uint64_t)ptr & PAGE_MASK;
    uint64_t last = ((uint64_t)ptr + length - 1) & PAGE_MASK;
    for (uint64_t page = first; page <= last; page += PAGE_SIZE) {
        uint64_t pte = vmm_get_pte(current_task->as, page);
        if ((pte & VMM_COW) && vmm_handle_cow(current_task->as, page) != 0) return -EFAULT;
        if (page == last) break;
    }
    return 0;
}
static int copy_sockaddr_from_user(struct sockaddr *dst, const void *src, uint32_t length) {
    if (!src) return -EFAULT;
    if (length > sizeof(*dst)) length = sizeof(*dst);
    memset(dst, 0, sizeof(*dst));
    return copy_from_user(dst, src, length);
}
static int copy_sockaddr_to_user(void *dst, void *length_ptr, struct sockaddr *addr,
                                 uint32_t addr_length) {
    if (!dst || !length_ptr) return 0;
    uint32_t capacity = 0;
    if (copy_from_user(&capacity, length_ptr, sizeof(capacity)) != 0) return -EFAULT;
    uint32_t copy_length = capacity < addr_length ? capacity : addr_length;
    if (copy_length && copy_to_user(dst, addr, copy_length) != 0) return -EFAULT;
    if (copy_to_user(length_ptr, &addr_length, sizeof(addr_length)) != 0) return -EFAULT;
    return 0;
}
static int64_t sys_read(regs_t *regs) {
    struct file *f = get_file((int)regs->rdi);
    if (!f) return -EBADF;
    if (S_ISDIR(f->inode->mode)) return -EISDIR;
    if ((f->flags & 3) == O_WRONLY) return -EBADF;
    if (!f->inode->ops || !f->inode->ops->read) return -EINVAL;
    if (touch_user_write((void *)regs->rsi, regs->rdx) != 0) return -EFAULT;
    return f->inode->ops->read(f, (void *)regs->rsi, regs->rdx);
}
static int64_t sys_write(regs_t *regs) {
    struct file *f = get_file((int)regs->rdi);
    if (!f) return -EBADF;
    if ((f->flags & 3) == O_RDONLY) return -EBADF;
    if (!f->inode->ops || !f->inode->ops->write) return -EINVAL;
    if (!user_ptr_valid((void *)regs->rsi, regs->rdx, 0)) return -EFAULT;
    return f->inode->ops->write(f, (void *)regs->rsi, regs->rdx);
}
static int64_t sys_open(regs_t *regs) {
    char path[512];
    if (copy_path(path, (const char *)regs->rdi) < 0) return -EFAULT;
    struct file *f = NULL;
    int result = vfs_open(path, (int)regs->rsi, (uint32_t)regs->rdx, &f);
    if (result != 0) return result;
    int fd = alloc_fd(f);
    if (fd < 0) file_put(f);
    return fd;
}
static int64_t sys_close(regs_t *regs) {
    int fd = (int)regs->rdi;
    struct file *f = get_file(fd);
    if (!f) return -EBADF;
    current_task->fds[fd] = NULL;
    file_put(f);
    return 0;
}
static int64_t sys_stat_common(const char *user_path, void *user_stat, int follow) {
    char path[512];
    if (copy_path(path, user_path) < 0) return -EFAULT;
    struct stat st;
    int result = vfs_stat_path(path, &st, follow);
    if (result != 0) return result;
    return copy_to_user(user_stat, &st, sizeof(st)) == 0 ? 0 : -EFAULT;
}
static int64_t sys_fstat(regs_t *regs) {
    struct file *f = get_file((int)regs->rdi);
    if (!f) return -EBADF;
    struct stat st;
    inode_to_stat(f->inode, &st);
    return copy_to_user((void *)regs->rsi, &st, sizeof(st)) == 0 ? 0 : -EFAULT;
}
static int64_t sys_lseek(regs_t *regs) {
    struct file *f = get_file((int)regs->rdi);
    if (!f) return -EBADF;
    if (S_ISFIFO(f->inode->mode) || S_ISSOCK(f->inode->mode) ||
        (S_ISCHR(f->inode->mode) && !devfs_is_fb(f)))
        return -ESPIPE;
    int64_t offset = (int64_t)regs->rsi;
    int64_t base = regs->rdx == SEEK_SET ? 0 : regs->rdx == SEEK_CUR ? (int64_t)f->offset :
                   regs->rdx == SEEK_END ? (int64_t)f->inode->size : -1;
    if (base < 0) return -EINVAL;
    if (offset > 0 && base > INT64_MAX - offset) return -EINVAL;
    int64_t next = base + offset;
    if (next < 0) return -EINVAL;
    f->offset = (uint64_t)next;
    return next;
}
#define PROT_READ_VALUE 1
#define PROT_WRITE_VALUE 2
#define PROT_EXEC_VALUE 4
#define MAP_SHARED_VALUE 1
#define MAP_PRIVATE_VALUE 2
#define MAP_FIXED_VALUE 16
#define MAP_ANONYMOUS_VALUE 32
static int mmap_range_free(struct address_space *as, uint64_t base, uint64_t pages,
                           uint64_t *occupied) {
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t page = base + i * PAGE_SIZE;
        if (vmm_get_pte(as, page) & VMM_PRESENT) {
            if (occupied) *occupied = page;
            return 0;
        }
    }
    return 1;
}
static uint64_t mmap_find_range(struct address_space *as, uint64_t pages) {
    uint64_t starts[2];
    starts[0] = as->mmap_next;
    starts[1] = USER_MMAP_BASE;
    for (int pass = 0; pass < 2; pass++) {
        uint64_t base = starts[pass];
        if (base < USER_MMAP_BASE) base = USER_MMAP_BASE;
        base = (base + PAGE_SIZE - 1) & PAGE_MASK;
        uint64_t limit = pass == 0 ? USER_STACK_LIMIT :
                         (starts[0] < USER_STACK_LIMIT ? starts[0] : USER_STACK_LIMIT);
        while (base <= limit && pages <= (limit - base) / PAGE_SIZE) {
            uint64_t occupied = 0;
            if (mmap_range_free(as, base, pages, &occupied)) return base;
            base = occupied + PAGE_SIZE;
        }
    }
    return 0;
}
static int64_t sys_mmap(regs_t *regs) {
    uint64_t addr = regs->rdi;
    uint64_t len = regs->rsi;
    int prot = (int)regs->rdx;
    int flags = (int)regs->r10;
    int fd = (int)regs->r8;
    uint64_t offset = regs->r9;
    if (len == 0) return -EINVAL;
    if (len > USER_STACK_LIMIT - USER_BASE) return -ENOMEM;
    if (prot & ~(PROT_READ_VALUE | PROT_WRITE_VALUE | PROT_EXEC_VALUE)) return -EINVAL;
    if ((flags & 3) != MAP_SHARED_VALUE && (flags & 3) != MAP_PRIVATE_VALUE)
        return -EINVAL;
    if (flags & ~(MAP_SHARED_VALUE | MAP_PRIVATE_VALUE | MAP_FIXED_VALUE |
                  MAP_ANONYMOUS_VALUE)) return -EINVAL;
    if (addr && (addr & (PAGE_SIZE - 1))) return -EINVAL;
    uint64_t pages = (len + PAGE_SIZE - 1) / PAGE_SIZE;
    struct address_space *as = current_task->as;
    struct file *f = NULL;
    if (!(flags & MAP_ANONYMOUS_VALUE)) {
        f = get_file(fd);
        if (!f) return -EBADF;
        if ((int64_t)offset < 0) return -EINVAL;
        if (memfd_is_file(f)) {
            int result = memfd_validate_mmap(f, len, prot, flags, offset);
            if (result != 0) return result;
        } else if (!S_ISREG(f->inode->mode) && !S_ISCHR(f->inode->mode) &&
                   !S_ISBLK(f->inode->mode)) {
            return -ENODEV;
        }
    }
    uint64_t base = 0;
    if (addr && (flags & MAP_FIXED_VALUE)) {
        base = addr;
        if (base < USER_BASE || base >= USER_STACK_LIMIT ||
            pages > (USER_STACK_LIMIT - base) / PAGE_SIZE)
            return -EINVAL;
        for (uint64_t i = 0; i < pages; i++)
            vmm_unmap(as, base + i * PAGE_SIZE);
    } else if (addr && addr >= USER_BASE && addr < USER_STACK_LIMIT &&
               pages <= (USER_STACK_LIMIT - addr) / PAGE_SIZE &&
               mmap_range_free(as, addr, pages, NULL)) {
        base = addr;
    } else {
        base = mmap_find_range(as, pages);
        if (!base) return -ENOMEM;
        uint64_t next = base + pages * PAGE_SIZE + PAGE_SIZE;
        if (next > as->mmap_next && next <= USER_STACK_LIMIT)
            as->mmap_next = next;
    }
    if (f && memfd_is_file(f)) {
        int result = memfd_map(f, as, base, len, prot, flags, offset);
        if (result != 0) return result;
        return (int64_t)base;
    }
    uint64_t page_flags = VMM_PRESENT | VMM_USER;
    if (prot & PROT_WRITE_VALUE) page_flags |= VMM_WRITE;
    if (!(prot & PROT_EXEC_VALUE)) page_flags |= VMM_NX;
    if ((flags & 3) == MAP_SHARED_VALUE) page_flags |= VMM_SHARED;
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t page = base + i * PAGE_SIZE;
        uint64_t phys = pmm_alloc_page();
        if (!phys) {
            for (uint64_t j = 0; j < i; j++) vmm_unmap(as, base + j * PAGE_SIZE);
            return -ENOMEM;
        }
        if (vmm_map(as, page, phys, page_flags) != 0) {
            pmm_free_page(phys);
            for (uint64_t j = 0; j < i; j++) vmm_unmap(as, base + j * PAGE_SIZE);
            return -ENOMEM;
        }
        if (f && f->inode->ops && f->inode->ops->read) {
            uint64_t saved = f->offset;
            f->offset = offset + i * PAGE_SIZE;
            f->inode->ops->read(f, (void *)phys, PAGE_SIZE);
            f->offset = saved;
        }
    }
    return (int64_t)base;
}
static int user_range_valid(uint64_t base, uint64_t len, uint64_t *pages_out) {
    if (len == 0 || (base & (PAGE_SIZE - 1))) return 0;
    if (base < USER_BASE || base >= USER_STACK_TOP) return 0;
    if (len > USER_STACK_TOP - base) return 0;
    *pages_out = (len + PAGE_SIZE - 1) / PAGE_SIZE;
    return 1;
}
static int64_t sys_munmap(regs_t *regs) {
    uint64_t pages = 0;
    if (!user_range_valid(regs->rdi, regs->rsi, &pages)) return -EINVAL;
    for (uint64_t i = 0; i < pages; i++)
        vmm_unmap(current_task->as, regs->rdi + i * PAGE_SIZE);
    return 0;
}
static int64_t sys_mprotect(regs_t *regs) {
    uint64_t pages = 0;
    int prot = (int)regs->rdx;
    if (!user_range_valid(regs->rdi, regs->rsi, &pages)) return -EINVAL;
    if (prot & ~(PROT_READ_VALUE | PROT_WRITE_VALUE | PROT_EXEC_VALUE)) return -EINVAL;
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t pte = vmm_get_pte(current_task->as, regs->rdi + i * PAGE_SIZE);
        if (!(pte & VMM_PRESENT)) return -ENOMEM;
        if ((prot & PROT_EXEC_VALUE) && (pte & VMM_NOEXEC)) return -EACCES;
    }
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t page = regs->rdi + i * PAGE_SIZE;
        uint64_t pte = vmm_get_pte(current_task->as, page);
        uint64_t flags = VMM_PRESENT | VMM_USER | (pte & (VMM_SHARED | VMM_NOEXEC));
        if (!(prot & PROT_EXEC_VALUE)) flags |= VMM_NX;
        if (prot & PROT_WRITE_VALUE) {
            flags |= VMM_WANT_WRITE;
            if ((pte & VMM_SHARED) || !(pte & VMM_COW)) flags |= VMM_WRITE;
            else flags |= VMM_COW;
        } else if (!(pte & VMM_SHARED) && (pte & VMM_COW)) {
            flags |= VMM_COW;
        }
        vmm_set_flags(current_task->as, page, flags);
    }
    return 0;
}
static int64_t sys_brk(regs_t *regs) {
    struct address_space *as = current_task->as;
    uint64_t addr = regs->rdi;
    if (addr == 0) return (int64_t)as->brk;
    if (addr < as->brk_start || addr > USER_MMAP_BASE) return (int64_t)as->brk;
    uint64_t old_end = (as->brk + PAGE_SIZE - 1) & PAGE_MASK;
    uint64_t new_end = (addr + PAGE_SIZE - 1) & PAGE_MASK;
    if (new_end > old_end) {
        for (uint64_t page = old_end; page < new_end; page += PAGE_SIZE) {
            if (vmm_translate(as, page)) continue;
            uint64_t phys = pmm_alloc_page();
            if (!phys) return (int64_t)as->brk;
            vmm_map(as, page, phys, VMM_PRESENT | VMM_WRITE | VMM_USER | VMM_NX);
        }
    } else if (new_end < old_end) {
        for (uint64_t page = new_end; page < old_end; page += PAGE_SIZE) vmm_unmap(as, page);
    }
    as->brk = addr;
    return (int64_t)as->brk;
}
static int64_t sys_ioctl(regs_t *regs) {
    struct file *f = get_file((int)regs->rdi);
    if (!f) return -EBADF;
    uint64_t request = regs->rsi;
    if (request >= FBIOGET_INFO && request <= FBIO_SET_GRAPHICS)
        return devfs_fb_ioctl(f, request, (void *)regs->rdx);
    if (request >= GPU_IOC_GET_INFO && request <= GPU_IOC_MOVE_CURSOR) {
        if (!devfs_is_gpu(f)) return -EINVAL;
        return gpu_ioctl(f, request, (void *)regs->rdx);
    }
    if (request >= 0x8910 && request <= 0x89ff) {
        struct ifreq data;
        if (copy_from_user(&data, (void *)regs->rdx, sizeof(data)) != 0) return -EFAULT;
        int result = net_ioctl(request, &data);
        if (result == 0 && copy_to_user((void *)regs->rdx, &data, sizeof(data)) != 0)
            return -EFAULT;
        return result;
    }
    if (request == 0x541b && net_is_socket(f)) {
        int available = net_socket_available(f);
        return copy_to_user((void *)regs->rdx, &available, sizeof(available)) == 0 ? 0 : -EFAULT;
    }
    if (request == TIOCGWINSZ) {
        struct winsize ws = { (uint16_t)console_rows(), (uint16_t)console_cols(), 0, 0 };
        return copy_to_user((void *)regs->rdx, &ws, sizeof(ws)) == 0 ? 0 : -EFAULT;
    }
    if (request == TCGETS) {
        struct termios term;
        memset(&term, 0, sizeof(term));
        term.c_lflag = (console_is_raw() ? 0 : ICANON) | (console_echo_enabled() ? ECHO : 0) | ISIG;
        return copy_to_user((void *)regs->rdx, &term, sizeof(term)) == 0 ? 0 : -EFAULT;
    }
    if (request == TCSETS) {
        struct termios term;
        if (copy_from_user(&term, (void *)regs->rdx, sizeof(term)) != 0) return -EFAULT;
        console_set_raw(!(term.c_lflag & ICANON));
        console_set_echo((term.c_lflag & ECHO) != 0);
        return 0;
    }
    if (request == TIOCSPGRP) {
        int pid = 0;
        if (copy_from_user(&pid, (void *)regs->rdx, sizeof(pid)) != 0) return -EFAULT;
        console_fg_pid = pid;
        return 0;
    }
    if (request == TIOCGPGRP) {
        int pid = console_fg_pid;
        return copy_to_user((void *)regs->rdx, &pid, sizeof(pid)) == 0 ? 0 : -EFAULT;
    }
    if (request == 0x541b) {
        int available = 0;
        return copy_to_user((void *)regs->rdx, &available, sizeof(available)) == 0 ? 0 : -EFAULT;
    }
    return -EINVAL;
}
static int64_t sys_pipe(regs_t *regs, int flags) {
    struct file *read_end = NULL, *write_end = NULL;
    int result = pipe_create(&read_end, &write_end);
    if (result != 0) return result;
    if (flags & O_CLOEXEC) {
        read_end->flags |= O_CLOEXEC;
        write_end->flags |= O_CLOEXEC;
    }
    int read_fd = alloc_fd(read_end);
    int write_fd = read_fd >= 0 ? alloc_fd(write_end) : -EMFILE;
    if (read_fd < 0 || write_fd < 0) {
        if (read_fd >= 0) {
            current_task->fds[read_fd] = NULL;
            file_put(read_end);
        }
        file_put(write_end);
        return -EMFILE;
    }
    int fds[2] = { read_fd, write_fd };
    if (copy_to_user((void *)regs->rdi, fds, sizeof(fds)) != 0) return -EFAULT;
    return 0;
}
static int64_t sys_dup_common(int old_fd, int new_fd) {
    struct file *f = get_file(old_fd);
    if (!f) return -EBADF;
    if (new_fd < 0) {
        file_get(f);
        int fd = alloc_fd(f);
        if (fd < 0) file_put(f);
        return fd;
    }
    if (new_fd >= MAX_FDS) return -EBADF;
    if (old_fd == new_fd) return new_fd;
    if (current_task->fds[new_fd]) file_put(current_task->fds[new_fd]);
    file_get(f);
    current_task->fds[new_fd] = f;
    return new_fd;
}
static int64_t sys_fcntl(regs_t *regs) {
    int fd = (int)regs->rdi;
    int cmd = (int)regs->rsi;
    struct file *f = get_file(fd);
    if (!f) return -EBADF;
    switch (cmd) {
    case 0: {
        int min_fd = (int)regs->rdx;
        for (int i = min_fd; i < MAX_FDS; i++) {
            if (!current_task->fds[i]) {
                file_get(f);
                current_task->fds[i] = f;
                return i;
            }
        }
        return -EMFILE;
    }
    case 1:
        return (f->flags & O_CLOEXEC) ? 1 : 0;
    case 2:
        if (regs->rdx & 1) f->flags |= O_CLOEXEC;
        else f->flags &= ~O_CLOEXEC;
        return 0;
    case 3:
        return f->flags & ~O_CLOEXEC;
    case 4:
        f->flags = (f->flags & 3) | ((int)regs->rdx & O_NONBLOCK);
        return 0;
    default:
        return -EINVAL;
    }
}
static void free_string_array(char **array, int count) {
    for (int i = 0; i < count; i++) kfree(array[i]);
    kfree(array);
}
static char **copy_string_array(const char *const *user_array, int *count_out) {
    char **array = kmalloc(sizeof(char *) * 65);
    int count = 0;
    if (user_array) {
        for (int i = 0; i < 64; i++) {
            uint64_t pointer = 0;
            if (copy_from_user(&pointer, (const uint8_t *)user_array + i * 8, 8) != 0) {
                free_string_array(array, count);
                return NULL;
            }
            if (!pointer) break;
            char *string = kmalloc(512);
            if (strncpy_from_user(string, (const char *)pointer, 512) < 0) {
                kfree(string);
                free_string_array(array, count);
                return NULL;
            }
            array[count++] = string;
        }
    }
    array[count] = NULL;
    *count_out = count;
    return array;
}
static int64_t sys_execve(regs_t *regs) {
    char path[512];
    if (copy_path(path, (const char *)regs->rdi) < 0) return -EFAULT;
    int argc = 0, envc = 0;
    char **argv = copy_string_array((const char *const *)regs->rsi, &argc);
    if (!argv) return -EFAULT;
    char **envp = copy_string_array((const char *const *)regs->rdx, &envc);
    if (!envp) {
        free_string_array(argv, argc);
        return -EFAULT;
    }
    if (argc == 0) {
        argv[0] = kmalloc(strlen(path) + 1);
        strcpy(argv[0], path);
        argv[1] = NULL;
        argc = 1;
    }
    int result = task_execve(path, argv, envp, regs);
    free_string_array(argv, argc);
    free_string_array(envp, envc);
    return result;
}
static int64_t sys_wait4(regs_t *regs) {
    int pid = (int)regs->rdi;
    int options = (int)regs->rdx;
    for (;;) {
        int has_child = 0;
        struct task *zombie = NULL;
        struct task *stopped = NULL;
        for (struct task *task = task_list; task; task = task->next) {
            if (task->ppid != current_task->pid || task->state == TASK_DEAD) continue;
            if (pid > 0 && task->pid != pid) continue;
            if (pid < -1 && task->pgid != -pid) continue;
            has_child = 1;
            if (task->state == TASK_ZOMBIE) zombie = task;
            if (task->state == TASK_STOPPED && !task->stop_reported) stopped = task;
        }
        if (!has_child) return -ECHILD;
        if (zombie) {
            int status;
            int code = zombie->exit_code;
            if (code > 128 && code <= 128 + 31) status = code - 128;
            else status = (code & 0xff) << 8;
            int child_pid = zombie->pid;
            if (regs->rsi && copy_to_user((void *)regs->rsi, &status, sizeof(status)) != 0)
                return -EFAULT;
            struct task **link = &task_list;
            while (*link && *link != zombie) link = &(*link)->next;
            if (*link) *link = zombie->next;
            kfree((void *)zombie->kernel_stack_base);
            kfree(zombie);
            return child_pid;
        }
        if ((options & 2) && stopped) {
            int stop_sig = stopped->stop_signal ? stopped->stop_signal : SIGSTOP;
            int status = (stop_sig << 8) | 0x7f;
            stopped->stop_reported = 1;
            if (regs->rsi) copy_to_user((void *)regs->rsi, &status, sizeof(status));
            return stopped->pid;
        }
        if (options & 1) return 0;
        if (signal_interrupt_pending(current_task) & ~(1ULL << SIGCHLD)) return -EINTR;
        current_task->state = TASK_BLOCKED;
        schedule();
    }
}
static int64_t sys_kill(regs_t *regs) {
    int pid = (int)regs->rdi;
    int sig = (int)regs->rsi;
    if (sig < 0 || sig >= SIG_COUNT) return -EINVAL;
    int found = 0;
    for (struct task *task = task_list; task; task = task->next) {
        int match = pid > 0 ? task->pid == pid :
                    pid == 0 ? task->pgid == current_task->pgid :
                    pid == -1 ? task->pid > 1 :
                    task->pgid == -pid;
        if (!match || task->state == TASK_DEAD || task->state == TASK_ZOMBIE) continue;
        if (current_task->euid != 0 && current_task->euid != task->uid && sig != 0) return -EPERM;
        found = 1;
        if (sig) signal_send(task, sig);
    }
    return found ? 0 : -ESRCH;
}
static int64_t sys_sigaction(regs_t *regs) {
    int sig = (int)regs->rdi;
    if (sig <= 0 || sig >= SIG_COUNT || sig == SIGKILL || sig == SIGSTOP) return -EINVAL;
    if (regs->rdx) {
        struct sigaction old;
        memset(&old, 0, sizeof(old));
        old.sa_handler = current_task->handlers[sig];
        if (copy_to_user((void *)regs->rdx, &old, sizeof(old)) != 0) return -EFAULT;
    }
    if (regs->rsi) {
        struct sigaction action;
        if (copy_from_user(&action, (void *)regs->rsi, sizeof(action)) != 0) return -EFAULT;
        current_task->handlers[sig] = action.sa_handler;
    }
    return 0;
}
static int64_t sys_sigprocmask(regs_t *regs) {
    int how = (int)regs->rdi;
    if (regs->rdx) {
        uint64_t old = current_task->blocked;
        if (copy_to_user((void *)regs->rdx, &old, sizeof(old)) != 0) return -EFAULT;
    }
    if (regs->rsi) {
        uint64_t mask = 0;
        if (copy_from_user(&mask, (void *)regs->rsi, sizeof(mask)) != 0) return -EFAULT;
        mask &= ~((1ULL << SIGKILL) | (1ULL << SIGSTOP));
        if (how == 0) current_task->blocked |= mask;
        else if (how == 1) current_task->blocked &= ~mask;
        else if (how == 2) current_task->blocked = mask;
        else return -EINVAL;
    }
    return 0;
}
static int64_t sys_sigreturn(regs_t *regs) {
    regs_t saved;
    if (copy_from_user(&saved, (void *)regs->user_rsp, sizeof(saved)) != 0) return -EFAULT;
    if ((saved.cs & 3) != 3 || saved.rip < USER_BASE) return -EINVAL;
    uint64_t rax = saved.rax;
    *regs = saved;
    return (int64_t)rax;
}
static int64_t sys_nanosleep(regs_t *regs) {
    struct timespec request;
    if (copy_from_user(&request, (void *)regs->rdi, sizeof(request)) != 0) return -EFAULT;
    uint64_t ticks = (uint64_t)request.tv_sec * 1000 + (uint64_t)request.tv_nsec / 1000000;
    if (ticks == 0) {
        schedule();
        return 0;
    }
    current_task->sleep_until = tick_count + ticks;
    current_task->state = TASK_BLOCKED;
    schedule();
    if (current_task->sleep_until && current_task->sleep_until > tick_count) {
        current_task->sleep_until = 0;
        return -EINTR;
    }
    current_task->sleep_until = 0;
    return 0;
}
static int64_t sys_clock_gettime(regs_t *regs) {
    struct timespec ts;
    if (regs->rdi == 0) {
        ts.tv_sec = wall_time_seconds();
        ts.tv_nsec = (int64_t)(tick_count % 1000) * 1000000;
    } else {
        ts.tv_sec = (int64_t)(tick_count / 1000);
        ts.tv_nsec = (int64_t)(tick_count % 1000) * 1000000;
    }
    return copy_to_user((void *)regs->rsi, &ts, sizeof(ts)) == 0 ? 0 : -EFAULT;
}
static int64_t sys_getdents64(regs_t *regs) {
    struct file *f = get_file((int)regs->rdi);
    if (!f) return -EBADF;
    if (!S_ISDIR(f->inode->mode)) return -ENOTDIR;
    if (!f->inode->ops || !f->inode->ops->readdir) return -EINVAL;
    uint8_t *user_buf = (uint8_t *)regs->rsi;
    size_t capacity = regs->rdx;
    size_t written = 0;
    while (written + sizeof(struct dirent64) <= capacity) {
        char name[256];
        uint64_t ino = 0;
        uint8_t type = 0;
        int result = f->inode->ops->readdir(f, f->offset, name, &ino, &type);
        if (result != 0) break;
        struct dirent64 entry;
        memset(&entry, 0, sizeof(entry));
        entry.d_ino = ino;
        entry.d_off = (int64_t)(f->offset + 1);
        entry.d_reclen = sizeof(entry);
        entry.d_type = type;
        strncpy(entry.d_name, name, sizeof(entry.d_name) - 1);
        if (copy_to_user(user_buf + written, &entry, sizeof(entry)) != 0) return -EFAULT;
        written += sizeof(entry);
        f->offset++;
    }
    return (int64_t)written;
}
static int64_t sys_mount(regs_t *regs) {
    if (current_task->euid != 0) return -EPERM;
    char source[512], target[512], type[64];
    if (copy_path(source, (const char *)regs->rdi) < 0) return -EFAULT;
    if (copy_path(target, (const char *)regs->rsi) < 0) return -EFAULT;
    if (strncpy_from_user(type, (const char *)regs->rdx, sizeof(type)) < 0) return -EFAULT;
    struct inode *root = NULL;
    if (strcmp(type, "proc") == 0 || strcmp(type, "procfs") == 0) root = procfs_create_root();
    else if (strcmp(type, "devfs") == 0) root = devfs_create_root();
    else if (strcmp(type, "tmpfs") == 0 || strcmp(type, "ramfs") == 0) {
        root = ramfs_create_root();
        if (root && strcmp(target, "/tmp") == 0) root->mode = S_IFDIR | 01777;
    }
    else if (strcmp(type, "ext2") == 0) {
        const char *base = strrchr(source, '/');
        struct blkdev *dev = NULL;
        uint64_t offset = 0;
        uint64_t size = 0;
        if (blkdev_resolve(base ? base + 1 : source, &dev, &offset, &size) != 0)
            return -ENODEV;
        root = ext2_mount_at(dev, offset, size);
        if (!root) return -EINVAL;
    } else return jmod_fs_mount(source, target, type);
    int result = vfs_mount(target, root, type, source);
    if (result != 0) inode_put(root);
    return result;
}
static int64_t sys_socket(regs_t *regs) {
    struct file *f = NULL;
    int result = net_socket_create((int)regs->rdi, (int)regs->rsi, (int)regs->rdx, &f);
    if (result != 0) return result;
    int fd = alloc_fd(f);
    if (fd < 0) file_put(f);
    return fd;
}
static int64_t sys_bind_connect(regs_t *regs, int connect_call) {
    struct file *f = get_file((int)regs->rdi);
    if (!f) return -EBADF;
    struct sockaddr addr;
    if (copy_sockaddr_from_user(&addr, (void *)regs->rsi, (uint32_t)regs->rdx) != 0)
        return -EFAULT;
    return connect_call ? net_socket_connect(f, &addr, (uint32_t)regs->rdx) :
                          net_socket_bind(f, &addr, (uint32_t)regs->rdx);
}
static int64_t sys_accept(regs_t *regs, int flags) {
    struct file *f = get_file((int)regs->rdi);
    if (!f) return -EBADF;
    struct sockaddr addr;
    uint32_t addr_len = sizeof(addr);
    struct file *accepted = NULL;
    int result = net_socket_accept(f, &addr, &addr_len, flags, &accepted);
    if (result != 0) return result;
    int fd = alloc_fd(accepted);
    if (fd < 0) {
        file_put(accepted);
        return fd;
    }
    if (regs->rsi && regs->rdx) {
        if (copy_sockaddr_to_user((void *)regs->rsi, (void *)regs->rdx, &addr, addr_len) != 0)
            return -EFAULT;
    }
    return fd;
}
static int64_t sys_sendto(regs_t *regs) {
    struct file *f = get_file((int)regs->rdi);
    if (!f) return -EBADF;
    if (!user_ptr_valid((void *)regs->rsi, regs->rdx, 0)) return -EFAULT;
    struct sockaddr addr;
    const struct sockaddr *addr_ptr = NULL;
    if (regs->r8) {
        if (copy_sockaddr_from_user(&addr, (void *)regs->r8, (uint32_t)regs->r9) != 0)
            return -EFAULT;
        addr_ptr = &addr;
    }
    return net_socket_sendto(f, (void *)regs->rsi, regs->rdx, (int)regs->r10,
                             addr_ptr, (uint32_t)regs->r9);
}
static int64_t sys_recvfrom(regs_t *regs) {
    struct file *f = get_file((int)regs->rdi);
    if (!f) return -EBADF;
    if (touch_user_write((void *)regs->rsi, regs->rdx) != 0) return -EFAULT;
    struct sockaddr addr;
    uint32_t addr_len = sizeof(addr);
    int result = net_socket_recvfrom(f, (void *)regs->rsi, regs->rdx, (int)regs->r10,
                                     &addr, &addr_len);
    if (result >= 0 && regs->r8 && regs->r9) {
        if (copy_sockaddr_to_user((void *)regs->r8, (void *)regs->r9, &addr, addr_len) != 0)
            return -EFAULT;
    }
    return result;
}
struct user_iovec {
    void *iov_base;
    size_t iov_len;
};
struct user_msghdr {
    void *msg_name;
    uint32_t msg_namelen;
    int msg_name_padding;
    struct user_iovec *msg_iov;
    size_t msg_iovlen;
    void *msg_control;
    size_t msg_controllen;
    int msg_flags;
};
static int64_t sys_sendmsg(regs_t *regs) {
    struct file *f = get_file((int)regs->rdi);
    if (!f) return -EBADF;
    struct user_msghdr message;
    if (copy_from_user(&message, (void *)regs->rsi, sizeof(message)) != 0) return -EFAULT;
    if (message.msg_iovlen > 64) return -EINVAL;
    size_t total = 0;
    for (size_t i = 0; i < message.msg_iovlen; i++) {
        struct user_iovec iov;
        if (copy_from_user(&iov, message.msg_iov + i, sizeof(iov)) != 0) return -EFAULT;
        total += iov.iov_len;
        if (total > 262144) return -EMSGSIZE;
    }
    uint8_t *buffer = kmalloc(total ? total : 1);
    if (!buffer) return -ENOMEM;
    size_t offset = 0;
    for (size_t i = 0; i < message.msg_iovlen; i++) {
        struct user_iovec iov;
        copy_from_user(&iov, message.msg_iov + i, sizeof(iov));
        if (copy_from_user(buffer + offset, iov.iov_base, iov.iov_len) != 0) {
            kfree(buffer);
            return -EFAULT;
        }
        offset += iov.iov_len;
    }
    struct sockaddr addr;
    const struct sockaddr *addr_ptr = NULL;
    if (message.msg_name) {
        if (copy_sockaddr_from_user(&addr, message.msg_name, message.msg_namelen) != 0) {
            kfree(buffer);
            return -EFAULT;
        }
        addr_ptr = &addr;
    }
    int result = net_socket_sendto(f, buffer, total, (int)regs->rdx, addr_ptr,
                                   message.msg_namelen);
    kfree(buffer);
    return result;
}
static int64_t sys_recvmsg(regs_t *regs) {
    struct file *f = get_file((int)regs->rdi);
    if (!f) return -EBADF;
    struct user_msghdr message;
    if (copy_from_user(&message, (void *)regs->rsi, sizeof(message)) != 0) return -EFAULT;
    if (message.msg_iovlen > 64) return -EINVAL;
    size_t total = 0;
    for (size_t i = 0; i < message.msg_iovlen; i++) {
        struct user_iovec iov;
        if (copy_from_user(&iov, message.msg_iov + i, sizeof(iov)) != 0) return -EFAULT;
        if (touch_user_write(iov.iov_base, iov.iov_len) != 0) return -EFAULT;
        total += iov.iov_len;
        if (total > 262144) return -EMSGSIZE;
    }
    uint8_t *buffer = kmalloc(total ? total : 1);
    if (!buffer) return -ENOMEM;
    struct sockaddr addr;
    uint32_t addr_len = sizeof(addr);
    int result = net_socket_recvfrom(f, buffer, total, (int)regs->rdx, &addr, &addr_len);
    if (result >= 0) {
        size_t remaining = (size_t)result;
        size_t offset = 0;
        for (size_t i = 0; i < message.msg_iovlen && remaining; i++) {
            struct user_iovec iov;
            copy_from_user(&iov, message.msg_iov + i, sizeof(iov));
            size_t chunk = remaining < iov.iov_len ? remaining : iov.iov_len;
            if (copy_to_user(iov.iov_base, buffer + offset, chunk) != 0) {
                kfree(buffer);
                return -EFAULT;
            }
            offset += chunk;
            remaining -= chunk;
        }
        if (message.msg_name) {
            uint32_t capacity = message.msg_namelen;
            uint32_t copy_length = capacity < addr_len ? capacity : addr_len;
            if (copy_length && copy_to_user(message.msg_name, &addr, copy_length) != 0) {
                kfree(buffer);
                return -EFAULT;
            }
            message.msg_namelen = addr_len;
        }
        message.msg_flags = 0;
        if (copy_to_user((void *)regs->rsi, &message, sizeof(message)) != 0) {
            kfree(buffer);
            return -EFAULT;
        }
    }
    kfree(buffer);
    return result;
}
static int64_t sys_setsockopt(regs_t *regs) {
    struct file *f = get_file((int)regs->rdi);
    if (!f) return -EBADF;
    uint32_t length = (uint32_t)regs->r8;
    if (length > 256) length = 256;
    uint8_t value[256];
    if (copy_from_user(value, (void *)regs->r10, length) != 0) return -EFAULT;
    return net_socket_setsockopt(f, (int)regs->rsi, (int)regs->rdx, value, (uint32_t)regs->r8);
}
static int64_t sys_getsockopt(regs_t *regs) {
    struct file *f = get_file((int)regs->rdi);
    if (!f) return -EBADF;
    uint32_t length = 0;
    if (copy_from_user(&length, (void *)regs->r8, sizeof(length)) != 0) return -EFAULT;
    uint8_t value[256];
    uint32_t value_len = length > sizeof(value) ? sizeof(value) : length;
    int result = net_socket_getsockopt(f, (int)regs->rsi, (int)regs->rdx, value, &value_len);
    if (result != 0) return result;
    uint32_t copy_length = length < value_len ? length : value_len;
    if (copy_length && copy_to_user((void *)regs->r10, value, copy_length) != 0) return -EFAULT;
    if (copy_to_user((void *)regs->r8, &value_len, sizeof(value_len)) != 0) return -EFAULT;
    return 0;
}
static int64_t sys_getsockname(regs_t *regs, int peer) {
    struct file *f = get_file((int)regs->rdi);
    if (!f) return -EBADF;
    struct sockaddr addr;
    uint32_t addr_len = sizeof(addr);
    int result = peer ? net_socket_getpeername(f, &addr, &addr_len) :
                        net_socket_getsockname(f, &addr, &addr_len);
    if (result != 0) return result;
    return copy_sockaddr_to_user((void *)regs->rsi, (void *)regs->rdx, &addr, addr_len);
}
static int file_poll_ready(struct file *f, int events) {
    if (!f) return POLLNVAL;
    if (net_is_socket(f)) return net_socket_poll(f, events);
    if (f->inode->ops && f->inode->ops->poll) return f->inode->ops->poll(f, events);
    int result = 0;
    if (events & POLLIN) result |= POLLIN;
    if (events & POLLOUT) result |= POLLOUT;
    return result;
}
static int64_t sys_poll(regs_t *regs) {
    uint64_t count = regs->rsi;
    int timeout_ms = (int)regs->rdx;
    if (count > 256) return -EINVAL;
    struct pollfd *fds = kmalloc(sizeof(*fds) * (count ? count : 1));
    if (!fds) return -ENOMEM;
    if (count && copy_from_user(fds, (void *)regs->rdi, sizeof(*fds) * count) != 0) {
        kfree(fds);
        return -EFAULT;
    }
    uint64_t deadline = timeout_ms >= 0 ? tick_count + (uint64_t)timeout_ms : 0;
    for (;;) {
        int ready = 0;
        for (uint64_t i = 0; i < count; i++) {
            struct file *f = get_file(fds[i].fd);
            fds[i].revents = (short)file_poll_ready(f, fds[i].events);
            if (fds[i].revents) ready++;
        }
        if (ready || timeout_ms == 0 || (timeout_ms > 0 && tick_count >= deadline)) {
            if (count && copy_to_user((void *)regs->rdi, fds, sizeof(*fds) * count) != 0) {
                kfree(fds);
                return -EFAULT;
            }
            kfree(fds);
            return ready;
        }
        if (signal_interrupt_pending(current_task)) {
            kfree(fds);
            return -EINTR;
        }
        uint64_t wake_at = tick_count + 10;
        if (deadline && deadline < wake_at) wake_at = deadline;
        current_task->sleep_until = wake_at;
        current_task->state = TASK_BLOCKED;
        schedule();
        current_task->sleep_until = 0;
    }
}
static int fd_set_test(const uint8_t *set, int fd) {
    return set && (set[fd / 8] & (1U << (fd % 8)));
}
static void fd_set_set(uint8_t *set, int fd) {
    if (set) set[fd / 8] |= 1U << (fd % 8);
}
static int64_t sys_select(regs_t *regs) {
    int nfds = (int)regs->rdi;
    if (nfds < 0 || nfds > 1024) return -EINVAL;
    size_t set_size = (size_t)((nfds + 7) / 8);
    uint8_t *read_set = kmalloc(set_size ? set_size : 1);
    uint8_t *write_set = kmalloc(set_size ? set_size : 1);
    uint8_t *except_set = kmalloc(set_size ? set_size : 1);
    if (!read_set || !write_set || !except_set) {
        kfree(read_set);
        kfree(write_set);
        kfree(except_set);
        return -ENOMEM;
    }
    memset(read_set, 0, set_size);
    memset(write_set, 0, set_size);
    memset(except_set, 0, set_size);
    if (regs->rsi && copy_from_user(read_set, (void *)regs->rsi, set_size) != 0) goto fault;
    if (regs->rdx && copy_from_user(write_set, (void *)regs->rdx, set_size) != 0) goto fault;
    if (regs->r10 && copy_from_user(except_set, (void *)regs->r10, set_size) != 0) goto fault;
    int timeout_ms = -1;
    if (regs->r8) {
        struct timeval timeout;
        if (copy_from_user(&timeout, (void *)regs->r8, sizeof(timeout)) != 0) goto fault;
        timeout_ms = (int)(timeout.tv_sec * 1000 + timeout.tv_usec / 1000);
    }
    {
        uint8_t *read_result = kmalloc(set_size ? set_size : 1);
        uint8_t *write_result = kmalloc(set_size ? set_size : 1);
        uint8_t *except_result = kmalloc(set_size ? set_size : 1);
        uint64_t deadline = timeout_ms >= 0 ? tick_count + (uint64_t)timeout_ms : 0;
        for (;;) {
            memset(read_result, 0, set_size);
            memset(write_result, 0, set_size);
            memset(except_result, 0, set_size);
            int ready = 0;
            for (int fd = 0; fd < nfds; fd++) {
                int events = 0;
                if (fd_set_test(read_set, fd)) events |= POLLIN;
                if (fd_set_test(write_set, fd)) events |= POLLOUT;
                if (fd_set_test(except_set, fd)) events |= POLLPRI;
                if (!events) continue;
                int revents = file_poll_ready(get_file(fd), events);
                if ((revents & POLLIN) && fd_set_test(read_set, fd)) {
                    fd_set_set(read_result, fd);
                    ready++;
                }
                if ((revents & POLLOUT) && fd_set_test(write_set, fd)) {
                    fd_set_set(write_result, fd);
                    ready++;
                }
                if ((revents & (POLLPRI | POLLERR | POLLHUP)) && fd_set_test(except_set, fd)) {
                    fd_set_set(except_result, fd);
                    ready++;
                }
            }
            if (ready || timeout_ms == 0 || (timeout_ms > 0 && tick_count >= deadline)) {
                int result = ready;
                if (regs->rsi && copy_to_user((void *)regs->rsi, read_result, set_size) != 0) result = -EFAULT;
                if (regs->rdx && copy_to_user((void *)regs->rdx, write_result, set_size) != 0) result = -EFAULT;
                if (regs->r10 && copy_to_user((void *)regs->r10, except_result, set_size) != 0) result = -EFAULT;
                kfree(read_result);
                kfree(write_result);
                kfree(except_result);
                kfree(read_set);
                kfree(write_set);
                kfree(except_set);
                return result;
            }
            if (signal_interrupt_pending(current_task)) {
                kfree(read_result);
                kfree(write_result);
                kfree(except_result);
                kfree(read_set);
                kfree(write_set);
                kfree(except_set);
                return -EINTR;
            }
            uint64_t wake_at = tick_count + 10;
            if (deadline && deadline < wake_at) wake_at = deadline;
            current_task->sleep_until = wake_at;
            current_task->state = TASK_BLOCKED;
            schedule();
            current_task->sleep_until = 0;
        }
    }
fault:
    kfree(read_set);
    kfree(write_set);
    kfree(except_set);
    return -EFAULT;
}

static int64_t sys_ipc_create(regs_t *regs) {
    char name[64];
    if (strncpy_from_user(name, (const char *)regs->rdi, sizeof(name)) < 0) return -EFAULT;
    struct file *f = NULL;
    int result = ipc_create_service(name, (int)regs->rsi, &f);
    if (result != 0) return result;
    int fd = alloc_fd(f);
    if (fd < 0) file_put(f);
    return fd;
}
static int64_t sys_ipc_connect(regs_t *regs) {
    char name[64];
    if (strncpy_from_user(name, (const char *)regs->rdi, sizeof(name)) < 0) return -EFAULT;
    struct file *f = NULL;
    int result = ipc_connect_service(name, (int)regs->rsi, &f);
    if (result != 0) return result;
    int fd = alloc_fd(f);
    if (fd < 0) file_put(f);
    return fd;
}
static int64_t sys_ipc_accept(regs_t *regs) {
    struct file *listen_file = get_file((int)regs->rdi);
    if (!listen_file) return -EBADF;
    struct file *f = NULL;
    int result = ipc_accept_connection(listen_file, (int)regs->rsi, &f);
    if (result != 0) return result;
    int fd = alloc_fd(f);
    if (fd < 0) file_put(f);
    return fd;
}
static int64_t sys_ipc_pair(regs_t *regs) {
    struct file *first = NULL, *second = NULL;
    int result = ipc_create_pair((int)regs->rsi, &first, &second);
    if (result != 0) return result;
    int first_fd = alloc_fd(first);
    int second_fd = first_fd >= 0 ? alloc_fd(second) : -EMFILE;
    if (first_fd < 0 || second_fd < 0) {
        if (first_fd >= 0) {
            current_task->fds[first_fd] = NULL;
            file_put(first);
        }
        file_put(second);
        return -EMFILE;
    }
    int fds[2] = { first_fd, second_fd };
    if (copy_to_user((void *)regs->rdi, fds, sizeof(fds)) != 0) return -EFAULT;
    return 0;
}
static int64_t sys_ipc_send_common(regs_t *regs, int with_fd) {
    struct file *f = get_file((int)regs->rdi);
    if (!f) return -EBADF;
    if (!ipc_is_endpoint(f)) return -EINVAL;
    struct file *passed = NULL;
    if (with_fd) {
        passed = get_file((int)regs->r8);
        if (!passed) return -EBADF;
        if (!memfd_is_file(passed)) return -EINVAL;
    }
    if (regs->rdx > 16384) return -EMSGSIZE;
    uint8_t *buffer = kmalloc(regs->rdx ? regs->rdx : 1);
    if (!buffer) return -ENOMEM;
    if (regs->rdx && copy_from_user(buffer, (void *)regs->rsi, regs->rdx) != 0) {
        kfree(buffer);
        return -EFAULT;
    }
    int result = ipc_send_message_fd(f, buffer, regs->rdx, (int)regs->r10, passed);
    kfree(buffer);
    return result;
}
static int64_t sys_ipc_send(regs_t *regs) {
    return sys_ipc_send_common(regs, 0);
}
static int64_t sys_ipc_send_fd(regs_t *regs) {
    return sys_ipc_send_common(regs, 1);
}
static int64_t sys_ipc_recv_common(regs_t *regs, int with_fd) {
    struct file *f = get_file((int)regs->rdi);
    if (!f) return -EBADF;
    if (!ipc_is_endpoint(f)) return -EINVAL;
    void *out_fd_ptr = with_fd ? (void *)regs->r8 : NULL;
    void *sender_ptr = with_fd ? (void *)regs->r9 : (void *)regs->r8;
    if (touch_user_write((void *)regs->rsi, regs->rdx) != 0) return -EFAULT;
    if (out_fd_ptr && touch_user_write(out_fd_ptr, sizeof(int)) != 0) return -EFAULT;
    if (sender_ptr && touch_user_write(sender_ptr, sizeof(int)) != 0) return -EFAULT;
    uint64_t capacity = regs->rdx > 16384 ? 16384 : regs->rdx;
    uint8_t *buffer = kmalloc(capacity ? capacity : 1);
    if (!buffer) return -ENOMEM;
    int sender_pid = 0;
    struct file *passed = NULL;
    int result = ipc_recv_message_fd(f, buffer, regs->rdx, (int)regs->r10, &sender_pid,
                                     &passed, with_fd && out_fd_ptr != NULL);
    if (result < 0) {
        if (passed) file_put(passed);
        kfree(buffer);
        return result;
    }
    int installed_fd = -1;
    if (passed) {
        installed_fd = alloc_fd(passed);
        if (installed_fd < 0) {
            file_put(passed);
            kfree(buffer);
            return -EMFILE;
        }
    }
    int failed = 0;
    if (result > 0 && copy_to_user((void *)regs->rsi, buffer, (size_t)result) != 0)
        failed = 1;
    if (!failed && out_fd_ptr &&
        copy_to_user(out_fd_ptr, &installed_fd, sizeof(installed_fd)) != 0)
        failed = 1;
    if (!failed && sender_ptr &&
        copy_to_user(sender_ptr, &sender_pid, sizeof(sender_pid)) != 0)
        failed = 1;
    kfree(buffer);
    if (failed) {
        if (installed_fd >= 0) {
            current_task->fds[installed_fd] = NULL;
            file_put(passed);
        }
        return -EFAULT;
    }
    return result;
}
static int64_t sys_ipc_recv(regs_t *regs) {
    return sys_ipc_recv_common(regs, 0);
}
static int64_t sys_ipc_recv_fd(regs_t *regs) {
    return sys_ipc_recv_common(regs, 1);
}
static int64_t sys_memfd_create(regs_t *regs) {
    char name[64];
    int copied = strncpy_from_user(name, (const char *)regs->rdi, sizeof(name));
    if (copied < 0) return copied;
    struct file *f = NULL;
    int result = memfd_create_file(name, (int)regs->rsi, &f);
    if (result != 0) return result;
    int fd = alloc_fd(f);
    if (fd < 0) file_put(f);
    return fd;
}
static int64_t sys_getgroups(regs_t *regs) {
    int capacity = (int)regs->rdi;
    if (capacity < 0) return -EINVAL;
    if (capacity == 0) return current_task->ngroups;
    int count = capacity < current_task->ngroups ? capacity : current_task->ngroups;
    if (count && copy_to_user((void *)regs->rsi, current_task->groups,
                              (size_t)count * sizeof(uint32_t)) != 0) return -EFAULT;
    return count;
}
static int64_t sys_setgroups(regs_t *regs) {
    if (current_task->euid != 0) return -EPERM;
    int count = (int)regs->rdi;
    if (count < 0 || count > MAX_GROUPS) return -EINVAL;
    uint32_t groups[MAX_GROUPS];
    memset(groups, 0, sizeof(groups));
    if (count && copy_from_user(groups, (void *)regs->rsi,
                                (size_t)count * sizeof(uint32_t)) != 0) return -EFAULT;
    memcpy(current_task->groups, groups, sizeof(groups));
    current_task->ngroups = count;
    return 0;
}
void syscall_dispatch(regs_t *regs) {
    int64_t result;
    char path[512];
    char path2[512];
    switch (regs->rax) {
    case 0: result = sys_read(regs); break;
    case 1: result = sys_write(regs); break;
    case 2: result = sys_open(regs); break;
    case 3: result = sys_close(regs); break;
    case 4: result = sys_stat_common((const char *)regs->rdi, (void *)regs->rsi, 1); break;
    case 5: result = sys_fstat(regs); break;
    case 6: result = sys_stat_common((const char *)regs->rdi, (void *)regs->rsi, 0); break;
    case 8: result = sys_lseek(regs); break;
    case 9: result = sys_mmap(regs); break;
    case 10: result = sys_mprotect(regs); break;
    case 11: result = sys_munmap(regs); break;
    case 12: result = sys_brk(regs); break;
    case 13: result = sys_sigaction(regs); break;
    case 14: result = sys_sigprocmask(regs); break;
    case 15: result = sys_sigreturn(regs); break;
    case 7: result = sys_poll(regs); break;
    case 16: result = sys_ioctl(regs); break;
    case 21: {
        if (copy_path(path, (const char *)regs->rdi) < 0) { result = -EFAULT; break; }
        struct inode *inode = vfs_resolve(path, 1);
        if (!inode) { result = -ENOENT; break; }
        int want = 0;
        if (regs->rsi & 4) want |= 4;
        if (regs->rsi & 2) want |= 2;
        if (regs->rsi & 1) want |= 1;
        result = vfs_access_check(inode, want);
        inode_put(inode);
        break;
    }
    case 22: result = sys_pipe(regs, 0); break;
    case 23: result = sys_select(regs); break;
    case 24: schedule(); result = 0; break;
    case 32: result = sys_dup_common((int)regs->rdi, -1); break;
    case 33: result = sys_dup_common((int)regs->rdi, (int)regs->rsi); break;
    case 35: result = sys_nanosleep(regs); break;
    case 37:
        current_task->alarm_tick_set = regs->rdi != 0;
        current_task->alarm_at = tick_count + regs->rdi * 1000;
        result = 0;
        break;
    case 39: result = current_task->pid; break;
    case 41: result = sys_socket(regs); break;
    case 42: result = sys_bind_connect(regs, 1); break;
    case 43: result = sys_accept(regs, 0); break;
    case 44: result = sys_sendto(regs); break;
    case 45: result = sys_recvfrom(regs); break;
    case 46: result = sys_sendmsg(regs); break;
    case 47: result = sys_recvmsg(regs); break;
    case 48: {
        struct file *f = get_file((int)regs->rdi);
        result = f ? net_socket_shutdown(f, (int)regs->rsi) : -EBADF;
        break;
    }
    case 49: result = sys_bind_connect(regs, 0); break;
    case 50: {
        struct file *f = get_file((int)regs->rdi);
        result = f ? net_socket_listen(f, (int)regs->rsi) : -EBADF;
        break;
    }
    case 51: result = sys_getsockname(regs, 0); break;
    case 52: result = sys_getsockname(regs, 1); break;
    case 53: result = -EAFNOSUPPORT; break;
    case 54: result = sys_setsockopt(regs); break;
    case 55: result = sys_getsockopt(regs); break;
    case 57: result = task_fork(regs); break;
    case 59: result = sys_execve(regs); break;
    case 60:
    case 231: task_exit((int)regs->rdi); result = 0; break;
    case 61: result = sys_wait4(regs); break;
    case 62: result = sys_kill(regs); break;
    case 63: {
        struct utsname uts;
        memset(&uts, 0, sizeof(uts));
        strcpy(uts.sysname, "JapOS");
        strcpy(uts.nodename, "japos");
        strcpy(uts.release, "1.5.0");
        strcpy(uts.version, "JapOS 1.5 x86_64");
        strcpy(uts.machine, "x86_64");
        result = copy_to_user((void *)regs->rdi, &uts, sizeof(uts)) == 0 ? 0 : -EFAULT;
        break;
    }
    case 72: result = sys_fcntl(regs); break;
    case 76: {
        if (copy_path(path, (const char *)regs->rdi) < 0) { result = -EFAULT; break; }
        struct inode *inode = vfs_resolve(path, 1);
        if (!inode) { result = -ENOENT; break; }
        result = inode->ops && inode->ops->truncate ? inode->ops->truncate(inode, regs->rsi) : -EINVAL;
        inode_put(inode);
        break;
    }
    case 77: {
        struct file *f = get_file((int)regs->rdi);
        if (!f) { result = -EBADF; break; }
        result = f->inode->ops && f->inode->ops->truncate ? f->inode->ops->truncate(f->inode, regs->rsi) : -EINVAL;
        break;
    }
    case 78: result = sys_getdents64(regs); break;
    case 79: {
        size_t len = strlen(current_task->cwd) + 1;
        if (regs->rsi < len) { result = -EINVAL; break; }
        result = copy_to_user((void *)regs->rdi, current_task->cwd, len) == 0 ? (int64_t)regs->rdi : -EFAULT;
        break;
    }
    case 80: {
        if (copy_path(path, (const char *)regs->rdi) < 0) { result = -EFAULT; break; }
        char normalized[512];
        if (vfs_normalize(path, current_task->cwd, normalized, sizeof(normalized)) != 0) {
            result = -ENAMETOOLONG;
            break;
        }
        struct inode *inode = vfs_resolve(normalized, 1);
        if (!inode) { result = -ENOENT; break; }
        if (!S_ISDIR(inode->mode)) result = -ENOTDIR;
        else if (vfs_access_check(inode, 1) != 0) result = -EACCES;
        else {
            strncpy(current_task->cwd, normalized, sizeof(current_task->cwd) - 1);
            result = 0;
        }
        inode_put(inode);
        break;
    }
    case 82:
        if (copy_path(path, (const char *)regs->rdi) < 0 || copy_path(path2, (const char *)regs->rsi) < 0)
            result = -EFAULT;
        else result = vfs_rename(path, path2);
        break;
    case 83:
        result = copy_path(path, (const char *)regs->rdi) < 0 ? -EFAULT : vfs_mkdir(path, (uint32_t)regs->rsi);
        break;
    case 84:
        result = copy_path(path, (const char *)regs->rdi) < 0 ? -EFAULT : vfs_rmdir(path);
        break;
    case 86:
        if (copy_path(path, (const char *)regs->rdi) < 0 || copy_path(path2, (const char *)regs->rsi) < 0)
            result = -EFAULT;
        else result = vfs_link(path, path2);
        break;
    case 87:
        result = copy_path(path, (const char *)regs->rdi) < 0 ? -EFAULT : vfs_unlink(path);
        break;
    case 88:
        if (copy_path(path, (const char *)regs->rdi) < 0 || copy_path(path2, (const char *)regs->rsi) < 0)
            result = -EFAULT;
        else result = vfs_symlink(path, path2);
        break;
    case 89: {
        if (copy_path(path, (const char *)regs->rdi) < 0) { result = -EFAULT; break; }
        char target[512];
        result = vfs_readlink(path, target, sizeof(target));
        if (result >= 0) {
            size_t len = strlen(target);
            if (len > regs->rdx) len = regs->rdx;
            if (copy_to_user((void *)regs->rsi, target, len) != 0) result = -EFAULT;
            else result = (int64_t)len;
        }
        break;
    }
    case 90:
        result = copy_path(path, (const char *)regs->rdi) < 0 ? -EFAULT : vfs_chmod(path, (uint32_t)regs->rsi);
        break;
    case 91: {
        struct file *f = get_file((int)regs->rdi);
        if (!f) { result = -EBADF; break; }
        result = f->inode->ops && f->inode->ops->chmod ? f->inode->ops->chmod(f->inode, (uint32_t)regs->rsi) : -EINVAL;
        break;
    }
    case 92:
        result = copy_path(path, (const char *)regs->rdi) < 0 ? -EFAULT :
                 vfs_chown(path, (uint32_t)regs->rsi, (uint32_t)regs->rdx);
        break;
    case 93: {
        struct file *f = get_file((int)regs->rdi);
        if (!f) { result = -EBADF; break; }
        result = f->inode->ops && f->inode->ops->chown ?
                 f->inode->ops->chown(f->inode, (uint32_t)regs->rsi, (uint32_t)regs->rdx) : -EINVAL;
        break;
    }
    case 100: {
        int64_t tms[4] = { (int64_t)(tick_count / 10), 0, 0, 0 };
        if (regs->rdi) copy_to_user((void *)regs->rdi, tms, sizeof(tms));
        result = (int64_t)(tick_count / 10);
        break;
    }
    case 102: result = current_task->uid; break;
    case 104: result = current_task->gid; break;
    case 105:
        if (current_task->euid == 0 || (uint32_t)regs->rdi == current_task->uid ||
            (uint32_t)regs->rdi == current_task->euid) {
            current_task->uid = (uint32_t)regs->rdi;
            current_task->euid = (uint32_t)regs->rdi;
            result = 0;
        } else result = -EPERM;
        break;
    case 106:
        if (current_task->euid == 0 || (uint32_t)regs->rdi == current_task->gid ||
            (uint32_t)regs->rdi == current_task->egid) {
            current_task->gid = (uint32_t)regs->rdi;
            current_task->egid = (uint32_t)regs->rdi;
            result = 0;
        } else result = -EPERM;
        break;
    case 107: result = current_task->euid; break;
    case 108: result = current_task->egid; break;
    case 109: {
        int pid = regs->rdi ? (int)regs->rdi : current_task->pid;
        int pgid = regs->rsi ? (int)regs->rsi : pid;
        struct task *task = task_find(pid);
        if (!task) result = -ESRCH;
        else {
            task->pgid = pgid;
            result = 0;
        }
        break;
    }
    case 110: result = current_task->ppid; break;
    case 115: result = sys_getgroups(regs); break;
    case 116: result = sys_setgroups(regs); break;
    case 112:
        current_task->pgid = current_task->pid;
        result = current_task->pgid;
        break;
    case 121: {
        struct task *task = regs->rdi ? task_find((int)regs->rdi) : current_task;
        result = task ? task->pgid : -ESRCH;
        break;
    }
    case 137: {
        uint64_t statfs_data[16];
        memset(statfs_data, 0, sizeof(statfs_data));
        statfs_data[0] = 0x4a41504f53ULL;
        statfs_data[1] = 4096;
        statfs_data[2] = pmm_total_pages();
        statfs_data[3] = pmm_free_pages();
        statfs_data[4] = pmm_free_pages();
        statfs_data[5] = 65536;
        statfs_data[6] = 65000;
        statfs_data[8] = 255;
        statfs_data[9] = 4096;
        result = copy_to_user((void *)regs->rsi, statfs_data, sizeof(statfs_data)) == 0 ? 0 : -EFAULT;
        break;
    }
    case 162: power_sync_filesystems(); result = 0; break;
    case 155:
        if (current_task->euid != 0) result = -EPERM;
        else if (copy_path(path, (const char *)regs->rdi) < 0) result = -EFAULT;
        else result = vfs_switch_root(path);
        break;
    case 165: result = sys_mount(regs); break;
    case 166:
        result = copy_path(path, (const char *)regs->rdi) < 0 ? -EFAULT : vfs_umount(path);
        break;
    case 169:
        if (current_task->euid != 0 && current_task->egid != VIDEO_GID) result = -EPERM;
        else power_reboot_system();
        break;
    case 541:
        if (regs->rdi == 0) result = power_capabilities();
        else if (regs->rdi > 3) result = -EINVAL;
        else if (current_task->euid != 0 && current_task->egid != VIDEO_GID)
            result = -EPERM;
        else if (regs->rdi == 1) power_off_system();
        else if (regs->rdi == 2) power_halt_system();
        else power_reboot_system();
        break;
    case 186: result = current_task->pid; break;
    case 228: result = sys_clock_gettime(regs); break;
    case 257:
        if ((int)regs->rdi == AT_FDCWD || ((const char *)regs->rsi)[0] == '/') {
            regs->rdi = regs->rsi;
            regs->rsi = regs->rdx;
            regs->rdx = regs->r10;
            result = sys_open(regs);
        } else result = -ENOSYS;
        break;
    case 262:
        result = sys_stat_common((const char *)regs->rsi, (void *)regs->rdx, !(regs->r10 & 0x100));
        break;
    case 288: result = sys_accept(regs, (int)regs->r10); break;
    case 293: result = sys_pipe(regs, (int)regs->rsi); break;
    case 318: {
        if (regs->rdx & ~3ULL) { result = -EINVAL; break; }
        if (regs->rsi > 1048576) { result = -EINVAL; break; }
        if (touch_user_write((void *)regs->rdi, regs->rsi) != 0) { result = -EFAULT; break; }
        random_bytes((void *)regs->rdi, regs->rsi);
        result = (int64_t)regs->rsi;
        break;
    }
    case 319: result = sys_memfd_create(regs); break;
    case 540: result = debug_syscall(regs); break;
    case 400: {
        uint64_t old_brk = current_task->as->brk;
        regs->rdi = old_brk + regs->rdi;
        sys_brk(regs);
        result = (int64_t)old_brk;
        break;
    }
    case 500: result = sys_ipc_create(regs); break;
    case 501: result = sys_ipc_connect(regs); break;
    case 502: result = sys_ipc_accept(regs); break;
    case 503: result = sys_ipc_pair(regs); break;
    case 504: result = sys_ipc_send(regs); break;
    case 505: result = sys_ipc_recv(regs); break;
    case 506: result = sys_ipc_send_fd(regs); break;
    case 507: result = sys_ipc_recv_fd(regs); break;
    case 510: case 511: case 512: case 513: case 514: case 515: case 516:
    case 517: case 518: case 519: case 520: case 521: case 522: case 523:
    case 524: case 525: case 526: case 527: case 528: case 529: case 530:
    case 531: result = jmod_syscall(regs->rax, regs); break;
    default:
        kprintf("unknown syscall %lu from pid %d\n", regs->rax, current_task->pid);
        result = -ENOSYS;
        break;
    }
    regs->rax = (uint64_t)result;
}
