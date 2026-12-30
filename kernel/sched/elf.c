#include "kernel.h"

struct elf64_header {
    uint8_t ident[16];
    uint16_t type;
    uint16_t machine;
    uint32_t version;
    uint64_t entry;
    uint64_t phoff;
    uint64_t shoff;
    uint32_t flags;
    uint16_t ehsize;
    uint16_t phentsize;
    uint16_t phnum;
    uint16_t shentsize;
    uint16_t shnum;
    uint16_t shstrndx;
};
struct elf64_phdr {
    uint32_t type;
    uint32_t flags;
    uint64_t offset;
    uint64_t vaddr;
    uint64_t paddr;
    uint64_t filesz;
    uint64_t memsz;
    uint64_t align;
};
static int file_read_at(struct file *f, uint64_t offset, void *buf, size_t len) {
    f->offset = offset;
    size_t done = 0;
    while (done < len) {
        int result = f->inode->ops->read(f, (uint8_t *)buf + done, len - done);
        if (result <= 0) return -ENOEXEC;
        done += (size_t)result;
    }
    return 0;
}
int elf_load(struct address_space *as, struct file *f, uint64_t *entry_out, uint64_t *brk_out) {
    struct elf64_header header;
    if (file_read_at(f, 0, &header, sizeof(header)) != 0) return -ENOEXEC;
    if (header.ident[0] != 0x7f || header.ident[1] != 'E' || header.ident[2] != 'L' ||
        header.ident[3] != 'F' || header.ident[4] != 2 || header.ident[5] != 1) return -ENOEXEC;
    if (header.machine != 0x3e || (header.type != 2 && header.type != 3)) return -ENOEXEC;
    if (header.phnum == 0 || header.phnum > 64) return -ENOEXEC;
    struct elf64_phdr phdrs[64];
    for (int i = 0; i < header.phnum; i++) {
        if (file_read_at(f, header.phoff + (uint64_t)i * header.phentsize, &phdrs[i], sizeof(phdrs[i])) != 0)
            return -ENOEXEC;
    }
    uint64_t brk = USER_BASE;
    for (int i = 0; i < header.phnum; i++) {
        struct elf64_phdr *phdr = &phdrs[i];
        if (phdr->type != 1 || phdr->memsz == 0) continue;
        if (phdr->filesz > phdr->memsz) return -ENOEXEC;
        if (phdr->vaddr + phdr->memsz < phdr->vaddr) return -ENOEXEC;
        if (phdr->vaddr < USER_BASE || phdr->vaddr + phdr->memsz > USER_MMAP_BASE) return -ENOEXEC;
        uint64_t start = phdr->vaddr & PAGE_MASK;
        uint64_t end = (phdr->vaddr + phdr->memsz + PAGE_SIZE - 1) & PAGE_MASK;
        for (uint64_t page = start; page < end; page += PAGE_SIZE) {
            if (vmm_translate(as, page)) continue;
            uint64_t phys = pmm_alloc_page();
            if (!phys) return -ENOMEM;
            if (vmm_map(as, page, phys, VMM_PRESENT | VMM_WRITE | VMM_USER | VMM_NX) != 0) {
                pmm_free_page(phys);
                return -ENOMEM;
            }
        }
        uint64_t copied = 0;
        while (copied < phdr->filesz) {
            uint64_t virt = phdr->vaddr + copied;
            uint64_t phys = vmm_translate(as, virt);
            if (!phys) return -ENOEXEC;
            size_t chunk = PAGE_SIZE - (virt & (PAGE_SIZE - 1));
            if (chunk > phdr->filesz - copied) chunk = (size_t)(phdr->filesz - copied);
            if (file_read_at(f, phdr->offset + copied, (void *)phys, chunk) != 0) return -ENOEXEC;
            copied += chunk;
        }
        if (end > brk) brk = end;
    }
    for (int i = 0; i < header.phnum; i++) {
        struct elf64_phdr *phdr = &phdrs[i];
        if (phdr->type != 1 || phdr->memsz == 0) continue;
        uint64_t start = phdr->vaddr & PAGE_MASK;
        uint64_t end = (phdr->vaddr + phdr->memsz + PAGE_SIZE - 1) & PAGE_MASK;
        for (uint64_t page = start; page < end; page += PAGE_SIZE) {
            int writable = 0;
            int executable = 0;
            for (int j = 0; j < header.phnum; j++) {
                struct elf64_phdr *other = &phdrs[j];
                if (other->type != 1 || other->memsz == 0) continue;
                uint64_t other_start = other->vaddr & PAGE_MASK;
                uint64_t other_end = (other->vaddr + other->memsz + PAGE_SIZE - 1) & PAGE_MASK;
                if (page >= other_start && page < other_end) {
                    if (other->flags & 2) writable = 1;
                    if (other->flags & 1) executable = 1;
                }
            }
            uint64_t flags = VMM_PRESENT | VMM_USER;
            if (writable) flags |= VMM_WRITE;
            if (!executable) flags |= VMM_NX;
            vmm_set_flags(as, page, flags);
        }
    }
    uint64_t tramp_phys = pmm_alloc_page();
    if (!tramp_phys) return -ENOMEM;
    uint8_t *tramp = (uint8_t *)tramp_phys;
    tramp[0] = 0x48;
    tramp[1] = 0xc7;
    tramp[2] = 0xc0;
    tramp[3] = 15;
    tramp[4] = 0;
    tramp[5] = 0;
    tramp[6] = 0;
    tramp[7] = 0xcd;
    tramp[8] = 0x80;
    tramp[9] = 0xcc;
    if (vmm_map(as, USER_SIGTRAMP, tramp_phys, VMM_PRESENT | VMM_USER) != 0) {
        pmm_free_page(tramp_phys);
        return -ENOMEM;
    }
    *entry_out = header.entry;
    *brk_out = brk;
    return 0;
}
static int write_as(struct address_space *as, uint64_t virt, const void *data, size_t len) {
    const uint8_t *in = data;
    size_t done = 0;
    while (done < len) {
        uint64_t phys = vmm_translate(as, virt + done);
        if (!phys) return -EFAULT;
        size_t chunk = PAGE_SIZE - ((virt + done) & (PAGE_SIZE - 1));
        if (chunk > len - done) chunk = len - done;
        memcpy((void *)phys, in + done, chunk);
        done += chunk;
    }
    return 0;
}
static int build_stack(struct address_space *as, char *const argv[], char *const envp[], uint64_t entry,
                       uint64_t *rsp_out) {
    for (uint64_t page = USER_STACK_TOP - 16 * PAGE_SIZE; page < USER_STACK_TOP; page += PAGE_SIZE) {
        uint64_t phys = pmm_alloc_page();
        if (!phys) return -ENOMEM;
        if (vmm_map(as, page, phys, VMM_PRESENT | VMM_WRITE | VMM_USER | VMM_NX) != 0) {
            pmm_free_page(phys);
            return -ENOMEM;
        }
    }
    int argc = 0, envc = 0;
    while (argv && argv[argc]) argc++;
    while (envp && envp[envc]) envc++;
    uint64_t sp = USER_STACK_TOP;
    uint64_t argv_ptrs[128];
    uint64_t envp_ptrs[128];
    if (argc > 127 || envc > 127) return -EINVAL;
    for (int i = envc - 1; i >= 0; i--) {
        size_t len = strlen(envp[i]) + 1;
        sp -= len;
        write_as(as, sp, envp[i], len);
        envp_ptrs[i] = sp;
    }
    for (int i = argc - 1; i >= 0; i--) {
        size_t len = strlen(argv[i]) + 1;
        sp -= len;
        write_as(as, sp, argv[i], len);
        argv_ptrs[i] = sp;
    }
    sp &= ~15ULL;
    uint64_t random_addr = sp - 16;
    uint8_t at_random[16];
    random_bytes(at_random, sizeof(at_random));
    write_as(as, random_addr, at_random, 16);
    sp = random_addr;
    uint64_t words[300];
    int word_count = 0;
    words[word_count++] = (uint64_t)argc;
    for (int i = 0; i < argc; i++) words[word_count++] = argv_ptrs[i];
    words[word_count++] = 0;
    for (int i = 0; i < envc; i++) words[word_count++] = envp_ptrs[i];
    words[word_count++] = 0;
    words[word_count++] = 6;
    words[word_count++] = PAGE_SIZE;
    words[word_count++] = 9;
    words[word_count++] = entry;
    words[word_count++] = 25;
    words[word_count++] = random_addr;
    words[word_count++] = 0;
    words[word_count++] = 0;
    sp -= (uint64_t)word_count * 8;
    sp &= ~15ULL;
    if ((sp & 15) != 0) sp -= 8;
    write_as(as, sp, words, (size_t)word_count * 8);
    *rsp_out = sp;
    return 0;
}
int task_execve(const char *path, char *const argv[], char *const envp[], regs_t *regs) {
    struct file *f = NULL;
    int result = vfs_open(path, O_RDONLY, 0, &f);
    if (result != 0) return result;
    if (vfs_access_check(f->inode, 1) != 0) {
        file_put(f);
        return -EACCES;
    }
    char magic[256];
    memset(magic, 0, sizeof(magic));
    f->offset = 0;
    int read_count = f->inode->ops->read ? f->inode->ops->read(f, magic, sizeof(magic) - 1) : -1;
    if (read_count >= 2 && magic[0] == '#' && magic[1] == '!') {
        char *line_end = strchr(magic, '\n');
        if (line_end) *line_end = 0;
        char *p = magic + 2;
        while (*p == ' ' || *p == '\t') p++;
        char *interp = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        char *interp_arg = NULL;
        if (*p) {
            *p++ = 0;
            while (*p == ' ' || *p == '\t') p++;
            if (*p) interp_arg = p;
        }
        char interp_path[256];
        char arg_copy[128];
        strncpy(interp_path, interp, sizeof(interp_path) - 1);
        interp_path[sizeof(interp_path) - 1] = 0;
        if (interp_arg) {
            strncpy(arg_copy, interp_arg, sizeof(arg_copy) - 1);
            arg_copy[sizeof(arg_copy) - 1] = 0;
            interp_arg = arg_copy;
        }
        file_put(f);
        char *new_argv[130];
        int count = 0;
        new_argv[count++] = interp_path;
        if (interp_arg) new_argv[count++] = interp_arg;
        new_argv[count++] = (char *)path;
        for (int i = 1; argv && argv[i] && count < 128; i++) new_argv[count++] = argv[i];
        new_argv[count] = NULL;
        return task_execve(interp_path, new_argv, envp, regs);
    }
    uint32_t exec_uid = f->inode->uid;
    uint32_t exec_gid = f->inode->gid;
    uint32_t exec_mode = f->inode->mode;
    struct address_space *as = vmm_create_address_space();
    if (!as) {
        file_put(f);
        return -ENOMEM;
    }
    uint64_t entry = 0, brk = 0;
    result = elf_load(as, f, &entry, &brk);
    file_put(f);
    if (result != 0) {
        vmm_destroy_address_space(as);
        return result;
    }
    as->brk_start = brk;
    as->brk = brk;
    uint64_t rsp = 0;
    result = build_stack(as, argv, envp, entry, &rsp);
    if (result != 0) {
        vmm_destroy_address_space(as);
        return result;
    }
    struct task *task = current_task;
    for (int i = 0; i < MAX_FDS; i++) {
        if (task->fds[i] && (task->fds[i]->flags & O_CLOEXEC)) {
            file_put(task->fds[i]);
            task->fds[i] = NULL;
        }
    }
    struct address_space *old_as = task->as;
    task->as = as;
    vmm_switch(as);
    if (old_as && old_as != &kernel_as) vmm_destroy_address_space(old_as);
    for (int i = 1; i < SIG_COUNT; i++) {
        if (task->handlers[i] != 1) task->handlers[i] = 0;
    }
    if ((exec_mode & 06000) && task->tracer_pid) {
        struct task *tracer = task_find(task->tracer_pid);
        if (!tracer || tracer->euid != 0) task->tracer_pid = 0;
    }
    if (exec_mode & 04000) task->euid = exec_uid;
    if (exec_mode & 02000) task->egid = exec_gid;
    const char *base = strrchr(path, '/');
    strncpy(task->name, base ? base + 1 : path, sizeof(task->name) - 1);
    task->name[sizeof(task->name) - 1] = 0;
    task->user_rip = entry;
    task->user_rsp = rsp;
    if (regs) {
        memset(regs, 0, sizeof(*regs));
        regs->rip = entry;
        regs->cs = 0x1b;
        regs->ss = 0x23;
        regs->rflags = 0x202;
        regs->user_rsp = rsp;
    }
    if (regs) debug_exec_stop(regs);
    return 0;
}
