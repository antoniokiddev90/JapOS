#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/jdbg.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_BREAKPOINTS 64
#define MAX_SYMBOLS 8192
#define MAX_ARGS 64

struct symbol {
    char *name;
    unsigned long value;
    unsigned long size;
};

struct breakpoint {
    int id;
    unsigned long addr;
    unsigned char original;
    int patched;
    int enabled;
    char label[96];
};

static char program_path[512];
static char *program_args[MAX_ARGS];
static int program_argc;
static pid_t child_pid;
static int child_stopped;
static int child_exited;
static int child_is_ours;
static int last_stop_signal;
static struct symbol symbols[MAX_SYMBOLS];
static int symbol_count;
static struct breakpoint breakpoints[MAX_BREAKPOINTS];
static int breakpoint_count;
static int next_breakpoint_id = 1;
static FILE *command_input;
static int batch_mode;
static int suppress_stop_report;

static void *xmalloc(size_t size) {
    void *ptr = malloc(size ? size : 1);
    if (!ptr) {
        fprintf(stderr, "jdb: out of memory\n");
        exit(1);
    }
    return ptr;
}

static unsigned short read16(const unsigned char *p) {
    return (unsigned short)(p[0] | (p[1] << 8));
}

static unsigned int read32(const unsigned char *p) {
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8) |
           ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
}

static unsigned long read64(const unsigned char *p) {
    unsigned long value = 0;
    for (int i = 7; i >= 0; i--) value = (value << 8) | p[i];
    return value;
}

static int symbol_compare(const void *a, const void *b) {
    const struct symbol *sa = a;
    const struct symbol *sb = b;
    if (sa->value < sb->value) return -1;
    if (sa->value > sb->value) return 1;
    return strcmp(sa->name, sb->name);
}

static void load_symbols(const char *path) {
    for (int i = 0; i < symbol_count; i++) free(symbols[i].name);
    symbol_count = 0;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > 64 * 1024 * 1024) {
        close(fd);
        return;
    }
    size_t size = (size_t)st.st_size;
    unsigned char *data = xmalloc(size);
    size_t done = 0;
    while (done < size) {
        ssize_t count = read(fd, data + done, size - done);
        if (count <= 0) break;
        done += (size_t)count;
    }
    close(fd);
    if (done < 64 || memcmp(data, "\177ELF", 4) != 0 || data[4] != 2 || data[5] != 1) {
        free(data);
        return;
    }
    unsigned long shoff = read64(data + 40);
    unsigned int shentsize = read16(data + 58);
    unsigned int shnum = read16(data + 60);
    if (shoff == 0 || shentsize < 64 || shnum == 0 || shnum > 512) {
        free(data);
        return;
    }
    for (unsigned int i = 0; i < shnum; i++) {
        unsigned long off = shoff + (unsigned long)i * shentsize;
        if (off + 64 > size) break;
        const unsigned char *sh = data + off;
        if (read32(sh + 4) != 2) continue;
        unsigned long sym_off = read64(sh + 24);
        unsigned long sym_size = read64(sh + 32);
        unsigned int link = read32(sh + 40);
        unsigned long entsize = read64(sh + 56);
        if (entsize < 24 || link >= shnum) continue;
        unsigned long str_sh_off = shoff + (unsigned long)link * shentsize;
        if (str_sh_off + 64 > size) continue;
        const unsigned char *str_sh = data + str_sh_off;
        unsigned long str_off = read64(str_sh + 24);
        unsigned long str_size = read64(str_sh + 32);
        if (sym_off + sym_size > size || str_off + str_size > size) continue;
        unsigned long count = sym_size / entsize;
        for (unsigned long j = 0; j < count && symbol_count < MAX_SYMBOLS; j++) {
            const unsigned char *sym = data + sym_off + j * entsize;
            unsigned int name_off = read32(sym);
            unsigned short shndx = read16(sym + 6);
            unsigned long value = read64(sym + 8);
            unsigned long sym_bytes = read64(sym + 16);
            if (shndx == 0 || value == 0 || name_off >= str_size) continue;
            const char *name = (const char *)data + str_off + name_off;
            size_t max_len = (size_t)(str_size - name_off);
            size_t len = 0;
            while (len < max_len && name[len]) len++;
            if (len == 0 || len >= max_len) continue;
            char *copy = xmalloc(len + 1);
            memcpy(copy, name, len);
            copy[len] = 0;
            int duplicate = 0;
            for (int k = 0; k < symbol_count; k++) {
                if (symbols[k].value == value && strcmp(symbols[k].name, copy) == 0) {
                    duplicate = 1;
                    break;
                }
            }
            if (duplicate) {
                free(copy);
                continue;
            }
            symbols[symbol_count].name = copy;
            symbols[symbol_count].value = value;
            symbols[symbol_count].size = sym_bytes;
            symbol_count++;
        }
    }
    free(data);
    qsort(symbols, (size_t)symbol_count, sizeof(struct symbol), symbol_compare);
}

static const struct symbol *find_symbol(const char *name) {
    for (int i = 0; i < symbol_count; i++) {
        if (strcmp(symbols[i].name, name) == 0) return &symbols[i];
    }
    return NULL;
}

static const struct symbol *nearest_symbol(unsigned long addr) {
    const struct symbol *best = NULL;
    for (int i = 0; i < symbol_count; i++) {
        if (symbols[i].value <= addr) best = &symbols[i];
        else break;
    }
    if (best && addr - best->value > 0x100000UL) return NULL;
    return best;
}

static void format_addr(unsigned long addr, char *buf, size_t size) {
    const struct symbol *sym = nearest_symbol(addr);
    if (sym && sym->value == addr)
        snprintf(buf, size, "%s (0x%lx)", sym->name, addr);
    else if (sym)
        snprintf(buf, size, "%s+0x%lx (0x%lx)", sym->name, addr - sym->value, addr);
    else
        snprintf(buf, size, "0x%lx", addr);
}

static int parse_address(const char *text, unsigned long *out) {
    if (!text || !text[0]) return -1;
    const char *p = text;
    if (*p == '*') p++;
    char *end = NULL;
    unsigned long value;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        value = strtoul(p, &end, 16);
        if (end == p) return -1;
    } else if (isdigit((unsigned char)p[0])) {
        value = strtoul(p, &end, 0);
        if (end == p) return -1;
    } else {
        char name[128];
        size_t i = 0;
        while (p[i] && p[i] != '+' && p[i] != '-' && i + 1 < sizeof(name)) {
            name[i] = p[i];
            i++;
        }
        name[i] = 0;
        const struct symbol *sym = find_symbol(name);
        if (!sym) return -1;
        value = sym->value;
        end = (char *)p + i;
    }
    if (end && (*end == '+' || *end == '-')) {
        int sign = *end == '+' ? 1 : -1;
        char *offset_end = NULL;
        unsigned long offset = strtoul(end + 1, &offset_end, 0);
        if (offset_end == end + 1) return -1;
        value = sign > 0 ? value + offset : value - offset;
        end = offset_end;
    }
    if (end && *end) return -1;
    *out = value;
    return 0;
}

static int peek_mem(unsigned long addr, void *buf, size_t len) {
    long result = jdbg(JDBG_PEEK, child_pid, addr, buf, len);
    return result == (long)len ? 0 : -1;
}

static int poke_mem(unsigned long addr, const void *buf, size_t len) {
    long result = jdbg(JDBG_POKE, child_pid, addr, (void *)buf, len);
    return result == (long)len ? 0 : -1;
}

static int get_regs(struct jdbg_regs *regs) {
    return jdbg(JDBG_GETREGS, child_pid, 0, regs, sizeof(*regs)) == 0 ? 0 : -1;
}

static struct breakpoint *breakpoint_at(unsigned long addr) {
    for (int i = 0; i < breakpoint_count; i++) {
        if (breakpoints[i].enabled && breakpoints[i].addr == addr)
            return &breakpoints[i];
    }
    return NULL;
}

static int patch_breakpoint(struct breakpoint *bp) {
    if (bp->patched || !child_pid || !child_stopped) return 0;
    unsigned char byte = 0;
    if (peek_mem(bp->addr, &byte, 1) != 0) return -1;
    if (byte != 0xcc) bp->original = byte;
    unsigned char trap = 0xcc;
    if (poke_mem(bp->addr, &trap, 1) != 0) return -1;
    bp->patched = 1;
    return 0;
}

static int unpatch_breakpoint(struct breakpoint *bp) {
    if (!bp->patched || !child_pid || !child_stopped) {
        bp->patched = 0;
        return 0;
    }
    if (poke_mem(bp->addr, &bp->original, 1) != 0) return -1;
    bp->patched = 0;
    return 0;
}

static void patch_all_breakpoints(void) {
    for (int i = 0; i < breakpoint_count; i++) {
        if (!breakpoints[i].enabled) continue;
        if (patch_breakpoint(&breakpoints[i]) != 0) {
            char where[192];
            format_addr(breakpoints[i].addr, where, sizeof(where));
            printf("jdb: cannot patch breakpoint %d at %s: %s\n",
                   breakpoints[i].id, where, strerror(errno));
        }
    }
}

static void refresh_breakpoint_patches(void) {
    for (int i = 0; i < breakpoint_count; i++) {
        if (!breakpoints[i].enabled || !breakpoints[i].patched) continue;
        unsigned char byte = 0;
        if (peek_mem(breakpoints[i].addr, &byte, 1) != 0 || byte != 0xcc) {
            breakpoints[i].patched = 0;
            patch_breakpoint(&breakpoints[i]);
        }
    }
}

static void report_stop(void) {
    if (suppress_stop_report) {
        suppress_stop_report = 0;
        return;
    }
    struct jdbg_regs regs;
    char where[192];
    if (get_regs(&regs) == 0) {
        format_addr(regs.rip, where, sizeof(where));
        struct breakpoint *bp = breakpoint_at(regs.rip);
        if (bp && last_stop_signal == SIGTRAP)
            printf("Breakpoint %d hit at %s\n", bp->id, where);
        else
            printf("Stopped by signal %d at %s\n", last_stop_signal, where);
    } else {
        printf("Stopped by signal %d\n", last_stop_signal);
    }
    fflush(stdout);
}

static int wait_for_child(void) {
    if (!child_is_ours) {
        long sig = jdbg(JDBG_WAIT, child_pid, 0, NULL, 0);
        if (sig > 0) {
            child_stopped = 1;
            child_exited = 0;
            last_stop_signal = (int)sig;
            refresh_breakpoint_patches();
            report_stop();
            return 1;
        }
        if (sig == 0) {
            child_stopped = 0;
            child_exited = 1;
            for (int i = 0; i < breakpoint_count; i++) breakpoints[i].patched = 0;
            printf("Program exited\n");
            fflush(stdout);
            return 0;
        }
        printf("jdb: wait failed: %s\n", strerror(errno));
        child_stopped = 0;
        return -1;
    }
    int status = 0;
    pid_t result;
    do {
        result = waitpid(child_pid, &status, WUNTRACED);
    } while (result < 0 && errno == EINTR);
    if (result < 0) {
        printf("jdb: waitpid failed: %s\n", strerror(errno));
        child_stopped = 0;
        return -1;
    }
    if (WIFSTOPPED(status)) {
        child_stopped = 1;
        child_exited = 0;
        last_stop_signal = WSTOPSIG(status);
        refresh_breakpoint_patches();
        report_stop();
        return 1;
    }
    child_stopped = 0;
    child_exited = 1;
    for (int i = 0; i < breakpoint_count; i++) breakpoints[i].patched = 0;
    if (WIFEXITED(status))
        printf("Program exited with code %d\n", WEXITSTATUS(status));
    else if (WIFSIGNALED(status))
        printf("Program terminated by signal %d\n", WTERMSIG(status));
    else
        printf("Program finished (status 0x%x)\n", status);
    fflush(stdout);
    return 0;
}

static int step_over_breakpoint(int quiet) {
    struct jdbg_regs regs;
    if (!child_pid || !child_stopped || get_regs(&regs) != 0) return 0;
    struct breakpoint *bp = breakpoint_at(regs.rip);
    if (!bp || !bp->patched) return 0;
    if (unpatch_breakpoint(bp) != 0) return -1;
    if (jdbg(JDBG_STEP, child_pid, 0, NULL, 0) != 0) {
        printf("jdb: step failed: %s\n", strerror(errno));
        return -1;
    }
    child_stopped = 0;
    suppress_stop_report = quiet;
    int result = wait_for_child();
    suppress_stop_report = 0;
    if (result == 1 && patch_breakpoint(bp) != 0)
        printf("jdb: cannot re-patch breakpoint %d: %s\n", bp->id, strerror(errno));
    return result;
}

static int resume_child(int step, int sig) {
    if (!child_pid || child_exited) {
        printf("jdb: no running program; use run first\n");
        return -1;
    }
    if (!child_stopped) {
        printf("jdb: program is not stopped\n");
        return -1;
    }
    struct jdbg_regs regs;
    struct breakpoint *bp = NULL;
    if (get_regs(&regs) == 0) bp = breakpoint_at(regs.rip);
    if (bp && bp->patched) {
        int stepped = step_over_breakpoint(!step);
        if (stepped <= 0) return stepped;
        if (step) return 1;
        if (sig) {
            if (jdbg(JDBG_CONT, child_pid, (unsigned long)sig, NULL, 0) != 0) {
                printf("jdb: continue failed: %s\n", strerror(errno));
                return -1;
            }
            child_stopped = 0;
            return wait_for_child();
        }
    }
    if (jdbg(step ? JDBG_STEP : JDBG_CONT, child_pid, (unsigned long)sig,
             NULL, 0) != 0) {
        printf("jdb: %s failed: %s\n", step ? "step" : "continue", strerror(errno));
        return -1;
    }
    child_stopped = 0;
    return wait_for_child();
}

static void kill_child(int quiet) {
    if (!child_pid || child_exited) return;
    if (jdbg(JDBG_KILL, child_pid, 0, NULL, 0) != 0) kill(child_pid, SIGKILL);
    int status = 0;
    pid_t result = -1;
    if (child_is_ours) {
        do {
            result = waitpid(child_pid, &status, 0);
        } while (result < 0 && errno == EINTR);
    }
    if (!quiet && result > 0) {
        if (WIFEXITED(status)) printf("Program exited with code %d\n", WEXITSTATUS(status));
        else if (WIFSIGNALED(status))
            printf("Program terminated by signal %d\n", WTERMSIG(status));
    }
    child_pid = 0;
    child_stopped = 0;
    child_exited = 1;
    for (int i = 0; i < breakpoint_count; i++) breakpoints[i].patched = 0;
}

static int run_program(char **extra_args, int extra_count) {
    if (!program_path[0]) {
        printf("jdb: no program; start jdb with a program path\n");
        return -1;
    }
    if (child_pid && !child_exited) kill_child(1);
    load_symbols(program_path);
    char *argv[MAX_ARGS];
    int argc = 0;
    argv[argc++] = program_path;
    if (extra_count > 0) {
        for (int i = 0; i < extra_count && argc < MAX_ARGS - 1; i++)
            argv[argc++] = extra_args[i];
    } else {
        for (int i = 1; i < program_argc && argc < MAX_ARGS - 1; i++)
            argv[argc++] = program_args[i];
    }
    argv[argc] = NULL;
    pid_t pid = fork();
    if (pid < 0) {
        printf("jdb: fork failed: %s\n", strerror(errno));
        return -1;
    }
    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        if (jdbg(JDBG_TRACEME, 0, 0, NULL, 0) != 0) {
            fprintf(stderr, "jdb: traceme failed: %s\n", strerror(errno));
            _exit(127);
        }
        execvp(program_path, argv);
        fprintf(stderr, "jdb: cannot run %s: %s\n", program_path, strerror(errno));
        _exit(127);
    }
    child_pid = pid;
    child_is_ours = 1;
    child_stopped = 0;
    child_exited = 0;
    printf("Starting program: %s (pid %d)\n", program_path, (int)pid);
    fflush(stdout);
    int result = wait_for_child();
    if (result == 1) patch_all_breakpoints();
    return result;
}

static void print_regs(void) {
    if (!child_pid || !child_stopped) {
        printf("jdb: program is not stopped\n");
        return;
    }
    struct jdbg_regs regs;
    if (get_regs(&regs) != 0) {
        printf("jdb: getregs failed: %s\n", strerror(errno));
        return;
    }
    char where[192];
    format_addr(regs.rip, where, sizeof(where));
    printf("rip 0x%016lx  %s\n", regs.rip, where);
    printf("rsp 0x%016lx  rbp 0x%016lx  rflags 0x%lx\n", regs.rsp, regs.rbp, regs.rflags);
    printf("rax 0x%016lx  rbx 0x%016lx  rcx 0x%016lx  rdx 0x%016lx\n",
           regs.rax, regs.rbx, regs.rcx, regs.rdx);
    printf("rsi 0x%016lx  rdi 0x%016lx\n", regs.rsi, regs.rdi);
    printf("r8  0x%016lx  r9  0x%016lx  r10 0x%016lx  r11 0x%016lx\n",
           regs.r8, regs.r9, regs.r10, regs.r11);
    printf("r12 0x%016lx  r13 0x%016lx  r14 0x%016lx  r15 0x%016lx\n",
           regs.r12, regs.r13, regs.r14, regs.r15);
}

static void print_mem(const char *addr_text, const char *len_text) {
    if (!child_pid || !child_stopped) {
        printf("jdb: program is not stopped\n");
        return;
    }
    unsigned long addr = 0;
    if (parse_address(addr_text, &addr) != 0) {
        printf("jdb: unknown address or symbol: %s\n", addr_text);
        return;
    }
    long len = len_text ? strtol(len_text, NULL, 0) : 64;
    if (len <= 0 || len > 1024) len = 64;
    unsigned char buffer[1024];
    if (peek_mem(addr, buffer, (size_t)len) != 0) {
        printf("jdb: cannot read memory at 0x%lx: %s\n", addr, strerror(errno));
        return;
    }
    for (long row = 0; row < len; row += 16) {
        printf("0x%016lx: ", addr + (unsigned long)row);
        for (long i = 0; i < 16; i++) {
            if (row + i < len) printf("%02x ", buffer[row + i]);
            else printf("   ");
        }
        printf(" |");
        for (long i = 0; i < 16 && row + i < len; i++) {
            unsigned char c = buffer[row + i];
            putchar(c >= 32 && c < 127 ? c : '.');
        }
        printf("|\n");
    }
}

static void add_breakpoint(const char *text) {
    unsigned long addr = 0;
    if (parse_address(text, &addr) != 0) {
        printf("jdb: unknown address or symbol: %s\n", text);
        return;
    }
    struct breakpoint *existing = breakpoint_at(addr);
    if (existing) {
        char where[192];
        format_addr(addr, where, sizeof(where));
        printf("Breakpoint %d already set at %s\n", existing->id, where);
        return;
    }
    if (breakpoint_count >= MAX_BREAKPOINTS) {
        printf("jdb: too many breakpoints\n");
        return;
    }
    struct breakpoint *bp = &breakpoints[breakpoint_count++];
    memset(bp, 0, sizeof(*bp));
    bp->id = next_breakpoint_id++;
    bp->addr = addr;
    bp->enabled = 1;
    strncpy(bp->label, text, sizeof(bp->label) - 1);
    if (child_pid && child_stopped && patch_breakpoint(bp) != 0)
        printf("jdb: cannot patch breakpoint %d: %s\n", bp->id, strerror(errno));
    char where[192];
    format_addr(addr, where, sizeof(where));
    printf("Breakpoint %d at %s\n", bp->id, where);
}

static void delete_breakpoint(const char *text) {
    int id = atoi(text);
    for (int i = 0; i < breakpoint_count; i++) {
        if (breakpoints[i].enabled && breakpoints[i].id == id) {
            unpatch_breakpoint(&breakpoints[i]);
            breakpoints[i].enabled = 0;
            printf("Breakpoint %d deleted\n", id);
            return;
        }
    }
    printf("jdb: no breakpoint %d\n", id);
}

static void list_breakpoints(void) {
    int shown = 0;
    for (int i = 0; i < breakpoint_count; i++) {
        if (!breakpoints[i].enabled) continue;
        char where[192];
        format_addr(breakpoints[i].addr, where, sizeof(where));
        printf("%d: %s%s\n", breakpoints[i].id, where,
               breakpoints[i].patched ? " (patched)" : "");
        shown++;
    }
    if (!shown) printf("No breakpoints\n");
}

static void list_symbols(const char *filter) {
    int shown = 0;
    for (int i = 0; i < symbol_count; i++) {
        if (filter && !strstr(symbols[i].name, filter)) continue;
        printf("0x%016lx %s\n", symbols[i].value, symbols[i].name);
        shown++;
        if (shown >= 200) {
            printf("... (%d symbols total)\n", symbol_count);
            break;
        }
    }
    if (!shown) printf("No symbols%s\n", filter ? " match" : " loaded");
}

static int set_register(const char *name, const char *value_text) {
    if (!child_pid || !child_stopped) {
        printf("jdb: program is not stopped\n");
        return -1;
    }
    struct jdbg_regs regs;
    if (get_regs(&regs) != 0) {
        printf("jdb: getregs failed: %s\n", strerror(errno));
        return -1;
    }
    unsigned long value = strtoul(value_text, NULL, 0);
    unsigned long *field = NULL;
    if (strcmp(name, "rax") == 0) field = &regs.rax;
    else if (strcmp(name, "rbx") == 0) field = &regs.rbx;
    else if (strcmp(name, "rcx") == 0) field = &regs.rcx;
    else if (strcmp(name, "rdx") == 0) field = &regs.rdx;
    else if (strcmp(name, "rsi") == 0) field = &regs.rsi;
    else if (strcmp(name, "rdi") == 0) field = &regs.rdi;
    else if (strcmp(name, "rbp") == 0) field = &regs.rbp;
    else if (strcmp(name, "rsp") == 0) field = &regs.rsp;
    else if (strcmp(name, "rip") == 0) field = &regs.rip;
    else if (strcmp(name, "r8") == 0) field = &regs.r8;
    else if (strcmp(name, "r9") == 0) field = &regs.r9;
    else if (strcmp(name, "r10") == 0) field = &regs.r10;
    else if (strcmp(name, "r11") == 0) field = &regs.r11;
    else if (strcmp(name, "r12") == 0) field = &regs.r12;
    else if (strcmp(name, "r13") == 0) field = &regs.r13;
    else if (strcmp(name, "r14") == 0) field = &regs.r14;
    else if (strcmp(name, "r15") == 0) field = &regs.r15;
    if (!field) {
        printf("jdb: unknown register: %s\n", name);
        return -1;
    }
    *field = value;
    if (jdbg(JDBG_SETREGS, child_pid, 0, &regs, sizeof(regs)) != 0) {
        printf("jdb: setregs failed: %s\n", strerror(errno));
        return -1;
    }
    printf("%s = 0x%lx\n", name, value);
    return 0;
}

static void print_help(void) {
    printf("jdb commands:\n");
    printf("  run [args...]       start or restart the program (stops at entry)\n");
    printf("  break <symbol|addr> set a breakpoint (also: b)\n");
    printf("  delete <n>          delete breakpoint n\n");
    printf("  info breakpoints    list breakpoints (also: info b)\n");
    printf("  symbols [text]      list ELF symbols, optionally filtered\n");
    printf("  step                single-step one instruction (also: s)\n");
    printf("  continue [signal]   resume, optionally injecting a signal (also: c)\n");
    printf("  regs                show registers\n");
    printf("  set <reg> <value>   change a register while stopped\n");
    printf("  mem <addr|symbol> [len]  hex dump of target memory (also: x)\n");
    printf("  kill                kill the program\n");
    printf("  detach              detach and let the program run\n");
    printf("  quit                kill the program and exit (also: q)\n");
    printf("  help                this text\n");
}

static int split_line(char *line, char **argv, int max_args) {
    int argc = 0;
    char *p = line;
    while (*p && argc < max_args) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (!*p) break;
        argv[argc++] = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
        if (*p) *p++ = 0;
    }
    return argc;
}

static int handle_command(char *line) {
    char *argv[MAX_ARGS];
    int argc = split_line(line, argv, MAX_ARGS);
    if (argc == 0) return 1;
    const char *cmd = argv[0];
    if (strcmp(cmd, "quit") == 0 || strcmp(cmd, "q") == 0) {
        kill_child(0);
        return 0;
    }
    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "h") == 0) print_help();
    else if (strcmp(cmd, "run") == 0 || strcmp(cmd, "r") == 0)
        run_program(argv + 1, argc - 1);
    else if (strcmp(cmd, "break") == 0 || strcmp(cmd, "b") == 0) {
        if (argc < 2) printf("usage: break <symbol|address>\n");
        else add_breakpoint(argv[1]);
    } else if (strcmp(cmd, "delete") == 0 || strcmp(cmd, "d") == 0) {
        if (argc < 2) printf("usage: delete <n>\n");
        else delete_breakpoint(argv[1]);
    } else if (strcmp(cmd, "info") == 0) {
        if (argc >= 2 && (strcmp(argv[1], "breakpoints") == 0 ||
                          strcmp(argv[1], "b") == 0))
            list_breakpoints();
        else if (argc >= 2 && strcmp(argv[1], "symbols") == 0)
            list_symbols(argc >= 3 ? argv[2] : NULL);
        else printf("usage: info breakpoints | info symbols [text]\n");
    } else if (strcmp(cmd, "symbols") == 0)
        list_symbols(argc >= 2 ? argv[1] : NULL);
    else if (strcmp(cmd, "step") == 0 || strcmp(cmd, "s") == 0)
        resume_child(1, 0);
    else if (strcmp(cmd, "continue") == 0 || strcmp(cmd, "c") == 0 ||
             strcmp(cmd, "cont") == 0)
        resume_child(0, argc >= 2 ? atoi(argv[1]) : 0);
    else if (strcmp(cmd, "regs") == 0 || strcmp(cmd, "registers") == 0)
        print_regs();
    else if (strcmp(cmd, "set") == 0) {
        if (argc < 3) printf("usage: set <reg> <value>\n");
        else set_register(argv[1], argv[2]);
    } else if (strcmp(cmd, "mem") == 0 || strcmp(cmd, "x") == 0) {
        if (argc < 2) printf("usage: mem <address|symbol> [len]\n");
        else print_mem(argv[1], argc >= 3 ? argv[2] : NULL);
    } else if (strcmp(cmd, "kill") == 0) {
        kill_child(0);
        child_pid = 0;
    } else if (strcmp(cmd, "detach") == 0) {
        if (child_pid && !child_exited) {
            for (int i = 0; i < breakpoint_count; i++)
                unpatch_breakpoint(&breakpoints[i]);
            if (jdbg(JDBG_DETACH, child_pid, 0, NULL, 0) != 0)
                printf("jdb: detach failed: %s\n", strerror(errno));
            else printf("Detached from pid %d\n", (int)child_pid);
            child_pid = 0;
            child_stopped = 0;
            child_exited = 1;
        } else printf("jdb: no running program\n");
    } else if (strcmp(cmd, "attach") == 0) {
        if (argc < 2) printf("usage: attach <pid>\n");
        else {
            pid_t pid = (pid_t)atoi(argv[1]);
            if (jdbg(JDBG_ATTACH, pid, 0, NULL, 0) != 0)
                printf("jdb: attach failed: %s\n", strerror(errno));
            else {
                child_pid = pid;
                child_is_ours = 0;
                child_exited = 0;
                child_stopped = 0;
                wait_for_child();
            }
        }
    } else {
        printf("jdb: unknown command: %s (try help)\n", cmd);
    }
    fflush(stdout);
    return 1;
}

static void print_usage(FILE *out) {
    fprintf(out,
        "jdb - a small debugger for JapOS user programs\n"
        "usage: jdb [-x script] [program [args...]]\n"
        "       jdb --help\n"
        "\n"
        "The program stops at its entry point on run, so breakpoints\n"
        "can be set by ELF symbol name before continuing. Commands:\n"
        "run, break, delete, info breakpoints, symbols, step,\n"
        "continue, regs, set, mem, kill, detach, attach, quit, help.\n"
        "See /usr/share/doc/debugger.md if present, or docs/debugger.md\n"
        "in the source tree, for limits and the syscall interface.\n");
}

int main(int argc, char **argv) {
    signal(SIGINT, SIG_IGN);
    command_input = stdin;
    int index = 1;
    const char *script = NULL;
    while (index < argc) {
        if (strcmp(argv[index], "--help") == 0 || strcmp(argv[index], "-h") == 0) {
            print_usage(stdout);
            return 0;
        }
        if (strcmp(argv[index], "-x") == 0 && index + 1 < argc) {
            script = argv[index + 1];
            index += 2;
            continue;
        }
        break;
    }
    if (index < argc) {
        strncpy(program_path, argv[index], sizeof(program_path) - 1);
        program_path[sizeof(program_path) - 1] = 0;
        program_argc = 0;
        for (int i = index; i < argc && program_argc < MAX_ARGS; i++)
            program_args[program_argc++] = argv[i];
        load_symbols(program_path);
    }
    if (script) {
        command_input = fopen(script, "r");
        if (!command_input) {
            fprintf(stderr, "jdb: cannot open script %s: %s\n", script,
                    strerror(errno));
            return 1;
        }
        batch_mode = 1;
    }
    printf("jdb - JapOS debugger");
    if (program_path[0]) printf(" (%s, %d symbols)", program_path, symbol_count);
    printf("\nType help for commands.\n");
    fflush(stdout);
    char line[1024];
    for (;;) {
        if (!batch_mode && isatty(0)) {
            printf("(jdb) ");
            fflush(stdout);
        }
        if (!fgets(line, sizeof(line), command_input)) break;
        if (batch_mode) printf("(jdb) %s", line[0] ? line : "\n");
        if (!handle_command(line)) {
            if (script) fclose(command_input);
            return 0;
        }
    }
    kill_child(0);
    if (script) fclose(command_input);
    return 0;
}
