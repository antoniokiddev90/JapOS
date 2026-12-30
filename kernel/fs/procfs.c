#include "kernel.h"
#include "net.h"

struct proc_private {
    char *content;
    size_t length;
    int pid;
    int kind;
};
enum proc_kind { PROC_ROOT, PROC_STAT, PROC_MEMINFO, PROC_CPUINFO, PROC_MOUNTS, PROC_UPTIME, PROC_PID_DIR, PROC_CMDLINE, PROC_STATUS, PROC_FD_DIR, PROC_NET_DIR, PROC_NET_DEV, PROC_NET_ROUTE, PROC_NET_ARP, PROC_NET_TCP, PROC_NET_UDP, PROC_IPC, PROC_GPU, PROC_MODULES, PROC_BOOT_CMDLINE, PROC_SMP };
static const struct inode_ops procfs_ops;
static struct inode *proc_inode(uint32_t mode, int kind, int pid, const char *content) {
    struct inode *inode = inode_alloc(mode, &procfs_ops);
    struct proc_private *priv = kmalloc(sizeof(*priv));
    memset(priv, 0, sizeof(*priv));
    priv->kind = kind;
    priv->pid = pid;
    if (content) {
        priv->length = strlen(content);
        priv->content = kmalloc(priv->length + 1);
        memcpy(priv->content, content, priv->length + 1);
        inode->size = priv->length;
    }
    inode->private = priv;
    inode->ino = 100000 + (uint64_t)kind * 1000 + (uint64_t)(pid > 0 ? pid : 0);
    inode->mode = mode;
    inode->uid = 0;
    inode->gid = 0;
    inode->dev_id = 2;
    return inode;
}
static char *generate_content(int kind, int pid) {
    char *buf = kmalloc(8192);
    memset(buf, 0, 8192);
    if (kind == PROC_STAT) {
        int tasks = 0, running = 0, blocked = 0;
        for (struct task *task = task_list; task; task = task->next) {
            tasks++;
            if (task->state == TASK_RUNNING || task->state == TASK_READY) running++;
            if (task->state == TASK_BLOCKED) blocked++;
        }
        uint64_t user = 0, kernel = 0, idle = 0;
        for (int i = 0; i < cpu_count; i++) {
            user += cpus[i].user_ticks;
            kernel += cpus[i].kernel_ticks;
            idle += cpus[i].idle_ticks;
        }
        size_t used = (size_t)ksnprintf(buf, 8192, "cpu  %lu 0 %lu %lu 0 0 0 0 0 0\n",
                                        user / 10, kernel / 10, idle / 10);
        for (int i = 0; i < cpu_count && used + 128 < 8192; i++) {
            used += (size_t)ksnprintf(buf + used, 8192 - used,
                                      "cpu%d %lu 0 %lu %lu 0 0 0 0 0 0\n", i,
                                      cpus[i].user_ticks / 10,
                                      cpus[i].kernel_ticks / 10,
                                      cpus[i].idle_ticks / 10);
        }
        ksnprintf(buf + used, 8192 - used,
                  "processes %d\nprocs_running %d\nprocs_blocked %d\nbtime %ld\n",
                  tasks, running, blocked,
                  wall_time_seconds() - (int64_t)(tick_count / 1000));
    } else if (kind == PROC_MEMINFO) {
        ksnprintf(buf, 8192,
                  "MemTotal:       %lu kB\nMemFree:        %lu kB\nMemAvailable:   %lu kB\nBuffers:        0 kB\nCached:         0 kB\nSwapTotal:      0 kB\nSwapFree:       0 kB\nHeapUsed:       %lu kB\nHeapTotal:      %lu kB\n",
                  pmm_total_pages() * 4, pmm_free_pages() * 4, pmm_free_pages() * 4,
                  heap_used_bytes() / 1024, heap_total_bytes() / 1024);
    } else if (kind == PROC_CPUINFO) {
        size_t used = 0;
        for (int i = 0; i < cpu_count && used + 320 < 8192; i++) {
            used += (size_t)ksnprintf(buf + used, 8192 - used,
                      "processor\t: %d\nvendor_id\t: JapOS\nmodel name\t: x86_64 Virtual CPU\napic id\t\t: %u\nonline\t\t: %d\ncpu MHz\t\t: 2000.000\ncache size\t: 4096 KB\nflags\t\t: fpu vme de pse pae msr cx8 apic sep mtrr pge cmov pat pse36 clflush mmx fxsr sse sse2 lm nx\nbogomips\t: 4000.00\n\n",
                      i, cpus[i].apic_id, cpus[i].online);
        }
    } else if (kind == PROC_SMP) {
        smp_format_proc(buf, 8192);
    } else if (kind == PROC_MOUNTS) {
        vfs_list_mounts(buf, 8192);
    } else if (kind == PROC_UPTIME) {
        uint64_t idle = 0;
        for (int i = 0; i < cpu_count; i++) idle += cpus[i].idle_ticks;
        ksnprintf(buf, 8192, "%lu.%02lu %lu.%02lu\n", tick_count / 1000, (tick_count % 1000) / 10,
                  idle / 1000, (idle % 1000) / 10);
    } else if (kind == PROC_IPC) {
        ipc_format_proc(buf, 8192);
    } else if (kind == PROC_GPU) {
        gpu_format_proc(buf, 8192);
    } else if (kind == PROC_MODULES) {
        jmod_format_proc(buf, 8192);
    } else if (kind >= PROC_NET_DEV && kind <= PROC_NET_UDP) {
        net_format_proc(kind - PROC_NET_DEV + 1, buf, 8192);
    } else if (kind == PROC_BOOT_CMDLINE) {
        ksnprintf(buf, 8192, "%s\n", boot_info.cmdline);
    } else if (kind == PROC_CMDLINE) {
        struct task *task = task_find(pid);
        if (task) ksnprintf(buf, 8192, "%s", task->name);
    } else if (kind == PROC_STATUS) {
        struct task *task = task_find(pid);
        if (task) {
            const char *state = task->state == TASK_RUNNING ? "R (running)" :
                                task->state == TASK_READY ? "R (ready)" :
                                task->state == TASK_BLOCKED ? "S (sleeping)" :
                                task->state == TASK_STOPPED ? "T (stopped)" : "Z (zombie)";
            ksnprintf(buf, 8192,
                      "Name:\t%s\nState:\t%s\nPid:\t%d\nPPid:\t%d\nUid:\t%u\t%u\t%u\t%u\nGid:\t%u\t%u\t%u\t%u\nPriority:\t%d\nProcessor:\t%d\nCpuTicks:\t%lu\n",
                      task->name, state, task->pid, task->ppid,
                      task->uid, task->euid, task->euid, task->euid,
                      task->gid, task->egid, task->egid, task->egid, task->priority,
                      task->last_cpu, task->cpu_ticks);
        }
    }
    return buf;
}
struct inode *procfs_create_root(void) {
    return proc_inode(S_IFDIR | 0555, PROC_ROOT, 0, NULL);
}
static int proc_read(struct file *f, void *buf, size_t len) {
    struct proc_private *priv = f->inode->private;
    if (!priv->content) return 0;
    if (f->offset >= priv->length) return 0;
    size_t available = priv->length - (size_t)f->offset;
    if (len > available) len = available;
    memcpy(buf, priv->content + f->offset, len);
    f->offset += len;
    return (int)len;
}
static const struct { const char *name; int kind; } proc_files[] = {
    { "stat", PROC_STAT }, { "meminfo", PROC_MEMINFO }, { "cpuinfo", PROC_CPUINFO },
    { "mounts", PROC_MOUNTS }, { "uptime", PROC_UPTIME }, { "ipc", PROC_IPC },
    { "gpu", PROC_GPU }, { "modules", PROC_MODULES }, { "cmdline", PROC_BOOT_CMDLINE },
    { "smp", PROC_SMP },
    { "net", PROC_NET_DIR }
};
static const struct { const char *name; int kind; } proc_net_files[] = {
    { "dev", PROC_NET_DEV }, { "route", PROC_NET_ROUTE }, { "arp", PROC_NET_ARP },
    { "tcp", PROC_NET_TCP }, { "udp", PROC_NET_UDP }
};
static int proc_readdir(struct file *f, uint64_t index, char *name, uint64_t *ino, uint8_t *type) {
    struct proc_private *priv = f->inode->private;
    if (index == 0 || index == 1) {
        strcpy(name, index == 0 ? "." : "..");
        *ino = f->inode->ino;
        *type = 4;
        return 0;
    }
    uint64_t current = 2;
    if (priv->kind == PROC_ROOT) {
        for (size_t i = 0; i < sizeof(proc_files) / sizeof(proc_files[0]); i++) {
            if (current == index) {
                strcpy(name, proc_files[i].name);
                *ino = 100000 + (uint64_t)proc_files[i].kind * 1000;
                *type = proc_files[i].kind == PROC_NET_DIR ? 4 : 8;
                return 0;
            }
            current++;
        }
        for (struct task *task = task_list; task; task = task->next) {
            if (task->state == TASK_DEAD) continue;
            if (current == index) {
                ksnprintf(name, 256, "%d", task->pid);
                *ino = 100000 + (uint64_t)PROC_PID_DIR * 1000 + (uint64_t)task->pid;
                *type = 4;
                return 0;
            }
            current++;
        }
        return -1;
    }
    if (priv->kind == PROC_NET_DIR) {
        if (index - 2 < sizeof(proc_net_files) / sizeof(proc_net_files[0])) {
            strcpy(name, proc_net_files[index - 2].name);
            *ino = 100000 + (uint64_t)proc_net_files[index - 2].kind * 1000;
            *type = 8;
            return 0;
        }
        return -1;
    }
    if (priv->kind == PROC_PID_DIR) {
        const char *entries[] = { "cmdline", "status", "fd" };
        if (index - 2 < 3) {
            strcpy(name, entries[index - 2]);
            *ino = f->inode->ino + index;
            *type = index == 4 ? 4 : 8;
            return 0;
        }
        return -1;
    }
    if (priv->kind == PROC_FD_DIR) {
        struct task *task = task_find(priv->pid);
        if (!task) return -1;
        for (int fd = 0; fd < MAX_FDS; fd++) {
            if (!task->fds[fd]) continue;
            if (current == index) {
                ksnprintf(name, 256, "%d", fd);
                *ino = f->inode->ino + (uint64_t)fd;
                *type = 10;
                return 0;
            }
            current++;
        }
        return -1;
    }
    return -1;
}
static struct inode *proc_lookup(struct inode *dir, const char *name) {
    struct proc_private *priv = dir->private;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        inode_get(dir);
        return dir;
    }
    if (priv->kind == PROC_ROOT) {
        for (size_t i = 0; i < sizeof(proc_files) / sizeof(proc_files[0]); i++) {
            if (strcmp(name, proc_files[i].name) == 0) {
                if (proc_files[i].kind == PROC_NET_DIR)
                    return proc_inode(S_IFDIR | 0555, PROC_NET_DIR, 0, NULL);
                char *content = generate_content(proc_files[i].kind, 0);
                struct inode *inode = proc_inode(S_IFREG | 0444, proc_files[i].kind, 0, content);
                kfree(content);
                return inode;
            }
        }
        int pid = atoi(name);
        if (pid > 0 || strcmp(name, "0") == 0) {
            if (task_find(pid)) return proc_inode(S_IFDIR | 0555, PROC_PID_DIR, pid, NULL);
        }
        return NULL;
    }
    if (priv->kind == PROC_NET_DIR) {
        for (size_t i = 0; i < sizeof(proc_net_files) / sizeof(proc_net_files[0]); i++) {
            if (strcmp(name, proc_net_files[i].name) == 0) {
                char *content = generate_content(proc_net_files[i].kind, 0);
                struct inode *inode = proc_inode(S_IFREG | 0444, proc_net_files[i].kind, 0, content);
                kfree(content);
                return inode;
            }
        }
        return NULL;
    }
    if (priv->kind == PROC_PID_DIR) {
        if (strcmp(name, "cmdline") == 0 || strcmp(name, "status") == 0) {
            int kind = strcmp(name, "cmdline") == 0 ? PROC_CMDLINE : PROC_STATUS;
            char *content = generate_content(kind, priv->pid);
            struct inode *inode = proc_inode(S_IFREG | 0444, kind, priv->pid, content);
            kfree(content);
            return inode;
        }
        if (strcmp(name, "fd") == 0) return proc_inode(S_IFDIR | 0555, PROC_FD_DIR, priv->pid, NULL);
    }
    return NULL;
}
static void proc_release(struct inode *inode) {
    struct proc_private *priv = inode->private;
    if (priv) {
        if (priv->content) kfree(priv->content);
        kfree(priv);
    }
    kfree(inode);
}
static const struct inode_ops procfs_ops = {
    .read = proc_read,
    .readdir = proc_readdir,
    .lookup = proc_lookup,
    .release = proc_release
};
