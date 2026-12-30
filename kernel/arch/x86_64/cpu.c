#include "kernel.h"
#include "net.h"

struct gdt_entry {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t base_mid;
    uint8_t access;
    uint8_t granularity;
    uint8_t base_high;
} __attribute__((packed));
struct gdt_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));
struct tss {
    uint32_t reserved0;
    uint64_t rsp0;
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} __attribute__((packed));
static struct gdt_entry gdt[MAX_CPUS][7];
static struct tss tss[MAX_CPUS];
static void gdt_set(int cpu_id, int index, uint8_t access, uint8_t granularity) {
    gdt[cpu_id][index].limit_low = 0xffff;
    gdt[cpu_id][index].base_low = 0;
    gdt[cpu_id][index].base_mid = 0;
    gdt[cpu_id][index].access = access;
    gdt[cpu_id][index].granularity = granularity;
    gdt[cpu_id][index].base_high = 0;
}
void tss_set_rsp0(uint64_t rsp) {
    tss[smp_cpu_id()].rsp0 = rsp;
}
void gdt_init_cpu(int cpu_id) {
    memset(gdt[cpu_id], 0, sizeof(gdt[cpu_id]));
    memset(&tss[cpu_id], 0, sizeof(tss[cpu_id]));
    tss[cpu_id].iomap_base = sizeof(tss[cpu_id]);
    gdt_set(cpu_id, 1, 0x9a, 0xaf);
    gdt_set(cpu_id, 2, 0x92, 0xcf);
    gdt_set(cpu_id, 3, 0xfa, 0xaf);
    gdt_set(cpu_id, 4, 0xf2, 0xcf);
    uint64_t base = (uint64_t)&tss[cpu_id];
    uint64_t limit = sizeof(tss[cpu_id]) - 1;
    gdt[cpu_id][5].limit_low = limit & 0xffff;
    gdt[cpu_id][5].base_low = base & 0xffff;
    gdt[cpu_id][5].base_mid = (base >> 16) & 0xff;
    gdt[cpu_id][5].access = 0x89;
    gdt[cpu_id][5].granularity = (limit >> 16) & 0x0f;
    gdt[cpu_id][5].base_high = (base >> 24) & 0xff;
    gdt[cpu_id][6].limit_low = (base >> 32) & 0xffff;
    gdt[cpu_id][6].base_low = (base >> 48) & 0xffff;
    struct gdt_ptr ptr = { sizeof(gdt[cpu_id]) - 1, (uint64_t)gdt[cpu_id] };
    __asm__ volatile(
        "lgdt %0\n"
        "mov $0x10, %%ax\n"
        "mov %%ax, %%ds\n"
        "mov %%ax, %%es\n"
        "mov %%ax, %%ss\n"
        "pushq $0x08\n"
        "lea 1f(%%rip), %%rax\n"
        "pushq %%rax\n"
        "lretq\n"
        "1:\n"
        "mov $0x28, %%ax\n"
        "ltr %%ax\n"
        : : "m"(ptr) : "rax", "memory");
}
void gdt_init(void) {
    gdt_init_cpu(0);
}

struct idt_entry {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist;
    uint8_t type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t reserved;
} __attribute__((packed));
struct idt_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));
static struct idt_entry idt[256];
extern uint64_t isr_stub_table[256];
void idt_init(void) {
    for (int i = 0; i < 256; i++) {
        uint64_t handler = isr_stub_table[i];
        idt[i].offset_low = handler & 0xffff;
        idt[i].selector = 0x08;
        idt[i].ist = 0;
        idt[i].type_attr = (i == 128 || i == 3) ? 0xee : 0x8e;
        idt[i].offset_mid = (handler >> 16) & 0xffff;
        idt[i].offset_high = (handler >> 32) & 0xffffffff;
        idt[i].reserved = 0;
    }
    idt_load_cpu();
}
void idt_load_cpu(void) {
    struct idt_ptr ptr = { sizeof(idt) - 1, (uint64_t)idt };
    __asm__ volatile("lidt %0" : : "m"(ptr));
}

void pic_init(void) {
    outb(0x20, 0x11);
    outb(0xa0, 0x11);
    outb(0x21, 0x20);
    outb(0xa1, 0x28);
    outb(0x21, 0x04);
    outb(0xa1, 0x02);
    outb(0x21, 0x01);
    outb(0xa1, 0x01);
    outb(0x21, 0xe8);
    outb(0xa1, 0xff);
}
void pic_eoi(uint8_t irq) {
    if (irq >= 8) outb(0xa0, 0x20);
    outb(0x20, 0x20);
}
void pic_unmask(uint8_t irq) {
    if (irq < 8) {
        outb(0x21, inb(0x21) & ~(1U << irq));
    } else if (irq < 16) {
        outb(0x21, inb(0x21) & ~(1U << 2));
        outb(0xa1, inb(0xa1) & ~(1U << (irq - 8)));
    }
}
void pic_mask(uint8_t irq) {
    if (irq < 8) {
        outb(0x21, inb(0x21) | (1U << irq));
    } else if (irq < 16) {
        outb(0xa1, inb(0xa1) | (1U << (irq - 8)));
    }
}
volatile uint64_t tick_count;
void pit_init(uint32_t hz) {
    uint32_t divisor = 1193182 / hz;
    if (divisor > 65535) divisor = 65535;
    outb(0x43, 0x36);
    outb(0x40, divisor & 0xff);
    outb(0x40, (divisor >> 8) & 0xff);
}
uint64_t uptime_ms(void) {
    return tick_count;
}
void cpu_halt(void) {
    __asm__ volatile("hlt");
}

static uint8_t cmos_read(uint8_t reg) {
    outb(0x70, reg);
    return inb(0x71);
}
static int bcd(uint8_t v) {
    return (v & 0x0f) + (v >> 4) * 10;
}
static int64_t boot_epoch;
static int64_t days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}
static void rtc_init(void) {
    while (cmos_read(0x0a) & 0x80) {
    }
    int sec = bcd(cmos_read(0x00));
    int min = bcd(cmos_read(0x02));
    int hour = bcd(cmos_read(0x04));
    int day = bcd(cmos_read(0x07));
    int month = bcd(cmos_read(0x08));
    int year = 2000 + bcd(cmos_read(0x09));
    if (month < 1 || month > 12 || day < 1 || day > 31) {
        boot_epoch = 1767225600;
        return;
    }
    boot_epoch = days_from_civil(year, month, day) * 86400 + hour * 3600 + min * 60 + sec;
}
int64_t wall_time_seconds(void) {
    if (!boot_epoch) rtc_init();
    return boot_epoch + (int64_t)(tick_count / 1000);
}
void wall_time_set(int64_t seconds) {
    boot_epoch = seconds - (int64_t)(tick_count / 1000);
}

static const char *exception_names[32] = {
    "divide error", "debug", "non-maskable interrupt", "breakpoint",
    "overflow", "bound range exceeded", "invalid opcode", "device not available",
    "double fault", "coprocessor segment overrun", "invalid TSS", "segment not present",
    "stack segment fault", "general protection fault", "page fault", "reserved",
    "x87 floating point", "alignment check", "machine check", "SIMD floating point",
    "virtualization", "control protection", "reserved", "reserved",
    "reserved", "reserved", "reserved", "reserved",
    "reserved", "reserved", "reserved", "reserved"
};
void exception_dispatch(regs_t *regs) {
    if (regs->int_no == 14) {
        uint64_t addr = read_cr2();
        if (current_task && current_task->as && addr >= USER_BASE) {
            if ((regs->err_code & 0x02) && vmm_handle_cow(current_task->as, addr) == 0) return;
            if (!(regs->err_code & 0x01) && addr >= USER_STACK_LIMIT && addr < USER_STACK_TOP) {
                uint64_t page = addr & PAGE_MASK;
                uint64_t phys = pmm_alloc_page();
                if (phys && vmm_map(current_task->as, page, phys, VMM_PRESENT | VMM_WRITE | VMM_USER | VMM_NX) == 0) {
                    memset((void *)page, 0, PAGE_SIZE);
                    return;
                }
            }
            if (debug_is_traced(current_task)) {
                debug_stop(regs, SIGSEGV);
                signal_deliver(regs);
                return;
            }
            kprintf("segfault pid=%d addr=%p rip=%p err=%lu\n", current_task->pid,
                    (void *)addr, (void *)regs->rip, regs->err_code);
            signal_send(current_task, SIGSEGV);
            signal_deliver(regs);
            return;
        }
    }
    if ((regs->cs & 3) == 3 && current_task && debug_handle_trap(regs)) return;
    if ((regs->cs & 3) == 3 && current_task) {
        if (debug_is_traced(current_task) && regs->int_no < 32) {
            debug_stop(regs, regs->int_no == 6 ? SIGILL : SIGSEGV);
            signal_deliver(regs);
            return;
        }
        kprintf("exception %lu (%s) pid=%d rip=%p err=%lu\n", regs->int_no,
                regs->int_no < 32 ? exception_names[regs->int_no] : "unknown",
                current_task->pid, (void *)regs->rip, regs->err_code);
        signal_send(current_task, regs->int_no == 6 ? SIGILL :
                    (regs->int_no == 1 || regs->int_no == 3) ? SIGTRAP : SIGSEGV);
        signal_deliver(regs);
        return;
    }
    kprintf("\nEXCEPTION %lu: %s err=%lu\n", regs->int_no,
            regs->int_no < 32 ? exception_names[regs->int_no] : "unknown", regs->err_code);
    kprintf("rip=%p cs=%p rflags=%p rsp=%p\n", (void *)regs->rip, (void *)regs->cs,
            (void *)regs->rflags, (void *)regs->user_rsp);
    kprintf("rax=%p rbx=%p rcx=%p rdx=%p\n", (void *)regs->rax, (void *)regs->rbx,
            (void *)regs->rcx, (void *)regs->rdx);
    kprintf("rsi=%p rdi=%p rbp=%p cr2=%p\n", (void *)regs->rsi, (void *)regs->rdi,
            (void *)regs->rbp, (void *)read_cr2());
    panic("unhandled kernel exception");
}
void irq_dispatch(regs_t *regs) {
    uint8_t irq = (uint8_t)(regs->int_no - 32);
    if (irq == 0) { smp_account_tick(regs); timer_tick(); }
    else if (irq == 1) keyboard_irq();
    else if (irq == 4) serial_irq();
    else if (irq == 12) mouse_irq();
    else {
        virtio_gpu_irq();
        e1000_irq();
    }
    jmod_irq_notify(irq);
    pic_eoi(irq);
    if (need_resched) schedule();
    if ((regs->cs & 3) == 3) signal_deliver(regs);
}
void interrupt_dispatch(regs_t *regs) {
    if (regs->int_no == 0xf2) {
        smp_tlb_ipi_handler();
        return;
    }
    if (regs->int_no == 0xf3) smp_panic_ipi_handler();
    if (regs->int_no == 0xff) {
        smp_spurious_handler();
        return;
    }
    if (regs->int_no >= 48 && regs->int_no != 128 &&
        regs->int_no != 0xf0 && regs->int_no != 0xf1)
        return;
    bkl_acquire();
    if (regs->int_no < 32) {
        exception_dispatch(regs);
    } else if (regs->int_no >= 32 && regs->int_no < 48) {
        irq_dispatch(regs);
    } else if (regs->int_no == 128) {
        syscall_dispatch(regs);
        if ((regs->cs & 3) == 3) signal_deliver(regs);
    } else if (regs->int_no == 0xf0) {
        smp_timer_tick(regs);
        if (need_resched) schedule();
        if ((regs->cs & 3) == 3) signal_deliver(regs);
    } else if (regs->int_no == 0xf1) {
        smp_resched_ipi();
        if (need_resched) schedule();
        if ((regs->cs & 3) == 3) signal_deliver(regs);
    }
    bkl_release();
}
