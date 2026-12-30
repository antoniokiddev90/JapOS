#include "kernel.h"

struct cpu_info cpus[MAX_CPUS];
int cpu_count = 1;
volatile int cpus_online = 1;
static volatile struct task *bkl_holder;
static volatile uint32_t online_mask = 1;
static uint64_t lapic_base;
static uint32_t lapic_timer_initial;
static volatile uint32_t tlb_pending_mask;
static volatile uint32_t tlb_ack_count;
static volatile int panic_halt_flag;
static volatile int panic_cpu = -1;
extern char ap_trampoline_start;
extern char ap_trampoline_end;
extern char ap_trampoline_cr3;
extern char ap_trampoline_stack;
extern char ap_trampoline_entry;
extern char ap_trampoline_cpu_id;
extern char boot_pml4;

#define LAPIC_ID 0x020
#define LAPIC_EOI 0x0b0
#define LAPIC_SVR 0x0f0
#define LAPIC_ESR 0x280
#define LAPIC_ICR_LOW 0x300
#define LAPIC_ICR_HIGH 0x310
#define LAPIC_LVT_TIMER 0x320
#define LAPIC_LVT_LINT0 0x350
#define LAPIC_LVT_LINT1 0x360
#define LAPIC_LVT_ERROR 0x370
#define LAPIC_TIMER_INITIAL 0x380
#define LAPIC_TIMER_CURRENT 0x390
#define LAPIC_TIMER_DIVIDE 0x3e0
#define VECTOR_TIMER 0xf0
#define VECTOR_RESCHED 0xf1
#define VECTOR_TLB 0xf2
#define VECTOR_PANIC 0xf3
#define VECTOR_SPURIOUS 0xff
#define AP_TRAMPOLINE_ADDR 0x8000ULL

static void wrmsr(uint32_t msr, uint64_t value) {
    __asm__ volatile("wrmsr" : : "c"(msr), "a"((uint32_t)value),
                     "d"((uint32_t)(value >> 32)));
}
static uint64_t rdmsr(uint32_t msr) {
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}
static void cpu_pause(void) {
    __asm__ volatile("pause" ::: "memory");
}
static int smp_kick_target(void);
static void smp_send_resched(int cpu_id);
static void io_delay(void) {
    outb(0x80, 0);
}
static void delay_us(uint32_t us) {
    for (uint32_t i = 0; i < us; i++) io_delay();
}
void smp_early_init(void) {
    memset(cpus, 0, sizeof(cpus));
    for (int i = 0; i < MAX_CPUS; i++) {
        cpus[i].self = &cpus[i];
        cpus[i].cpu_id = i;
        cpus[i].apic_id = 0xffffffffU;
    }
    cpus[0].online = 1;
    wrmsr(0xc0000101, (uint64_t)&cpus[0]);
    wrmsr(0xc0000102, 0);
}
static uint32_t lapic_read(uint32_t offset) {
    return *(volatile uint32_t *)(lapic_base + offset);
}
static void lapic_write(uint32_t offset, uint32_t value) {
    *(volatile uint32_t *)(lapic_base + offset) = value;
    __asm__ volatile("" ::: "memory");
}
static void lapic_eoi(void) {
    if (lapic_base) lapic_write(LAPIC_EOI, 0);
}
static int lapic_wait_icr(void) {
    for (int i = 0; i < 1000000; i++) {
        if (!(lapic_read(LAPIC_ICR_LOW) & (1U << 12))) return 0;
        cpu_pause();
    }
    return -1;
}
static uint64_t irq_save_cli(void) {
    uint64_t flags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(flags) :: "memory");
    return flags;
}
static void irq_restore(uint64_t flags) {
    if (flags & 0x200) sti();
}
static void lapic_send_ipi(uint32_t apic_id, uint32_t vector) {
    if (!lapic_base) return;
    uint64_t flags = irq_save_cli();
    lapic_wait_icr();
    lapic_write(LAPIC_ICR_HIGH, apic_id << 24);
    lapic_write(LAPIC_ICR_LOW, vector | (1U << 14));
    lapic_wait_icr();
    irq_restore(flags);
}
static void smp_service_pending(void) {
    struct cpu_info *cpu = smp_this_cpu();
    if (panic_halt_flag && panic_cpu != cpu->cpu_id) {
        cli();
        for (;;) __asm__ volatile("hlt");
    }
    uint32_t bit = 1U << cpu->cpu_id;
    if (tlb_pending_mask & bit) {
        uint32_t before = __sync_fetch_and_and(&tlb_pending_mask, ~bit);
        if (before & bit) {
            uint64_t cr3 = read_cr3();
            write_cr3(cr3);
            cpu->shootdowns++;
            __sync_fetch_and_add(&tlb_ack_count, 1);
        }
    }
}
void bkl_acquire(void) {
    struct task *me = current_task;
    if (!me) return;
    if (bkl_holder == me) {
        me->bkl_depth++;
        return;
    }
    for (;;) {
        if (__sync_bool_compare_and_swap(&bkl_holder, NULL, me)) {
            me->bkl_depth++;
            return;
        }
        smp_this_cpu()->bkl_spins++;
        smp_service_pending();
        cpu_pause();
    }
}
void bkl_release(void) {
    struct task *me = current_task;
    if (!me || bkl_holder != me) return;
    if (me->bkl_depth > 0) me->bkl_depth--;
    if (me->bkl_depth == 0) {
        int target = smp_kick_target();
        __sync_synchronize();
        bkl_holder = NULL;
        if (target >= 0) smp_send_resched(target);
    }
}
void bkl_transfer(struct task *next) {
    if (next) {
        __sync_synchronize();
        bkl_holder = next;
    }
}
int bkl_held_by_current(void) {
    return current_task && bkl_holder == current_task;
}
static int smp_kick_target(void) {
    if (cpus_online <= 1 || !lapic_base) return -1;
    struct task *best = NULL;
    int best_priority = 100;
    for (struct task *task = task_list; task; task = task->next) {
        if (task->state == TASK_READY && task->pid != 0 &&
            task->priority < best_priority) {
            best = task;
            best_priority = task->priority;
        }
    }
    if (!best) return -1;
    int me = smp_cpu_id();
    for (int i = 0; i < cpu_count; i++) {
        if (i == me || !cpus[i].online) continue;
        if (cpus[i].current && cpus[i].current == cpus[i].idle) return i;
    }
    for (int i = 0; i < cpu_count; i++) {
        if (i == me || !cpus[i].online || !cpus[i].current) continue;
        if (cpus[i].current->priority > best_priority + 2) return i;
    }
    return -1;
}
static void smp_send_resched(int cpu_id) {
    if (cpu_id >= 0 && cpu_id < cpu_count && cpus[cpu_id].online)
        lapic_send_ipi(cpus[cpu_id].apic_id, VECTOR_RESCHED);
}
void smp_kick_idle_if_needed(void) {
    int target = smp_kick_target();
    if (target >= 0) smp_send_resched(target);
}
void smp_tlb_shootdown(void) {
    if (cpus_online <= 1 || !lapic_base) return;
    uint64_t flags = irq_save_cli();
    uint32_t mask = online_mask & ~(1U << smp_cpu_id());
    if (!mask) {
        irq_restore(flags);
        return;
    }
    tlb_ack_count = 0;
    __sync_synchronize();
    tlb_pending_mask = mask;
    __sync_synchronize();
    uint32_t targets = 0;
    for (int i = 0; i < cpu_count; i++) {
        if (mask & (1U << i)) {
            targets++;
            lapic_send_ipi(cpus[i].apic_id, VECTOR_TLB);
        }
    }
    while (tlb_ack_count < targets) {
        smp_service_pending();
        cpu_pause();
    }
    tlb_pending_mask = 0;
    irq_restore(flags);
}
void smp_tlb_ipi_handler(void) {
    smp_service_pending();
    lapic_eoi();
}
void smp_panic_ipi_handler(void) {
    cli();
    for (;;) __asm__ volatile("hlt");
}
void smp_spurious_handler(void) {
    lapic_eoi();
}
void smp_panic_halt_others(void) {
    if (panic_halt_flag) return;
    panic_cpu = smp_cpu_id();
    panic_halt_flag = 1;
    __sync_synchronize();
    if (cpus_online <= 1 || !lapic_base) return;
    for (int i = 0; i < cpu_count; i++) {
        if (i != panic_cpu && cpus[i].online)
            lapic_send_ipi(cpus[i].apic_id, VECTOR_PANIC);
    }
    delay_us(1000);
}
void smp_account_tick(regs_t *regs) {
    struct cpu_info *cpu = smp_this_cpu();
    cpu->ticks++;
    if (current_task) current_task->cpu_ticks++;
    if (!current_task || current_task == cpu->idle) cpu->idle_ticks++;
    else if (regs && (regs->cs & 3) == 3) cpu->user_ticks++;
    else cpu->kernel_ticks++;
}
void smp_timer_tick(regs_t *regs) {
    struct cpu_info *cpu = smp_this_cpu();
    cpu->timer_irqs++;
    lapic_eoi();
    smp_account_tick(regs);
    if (current_task && current_task != cpu->idle) {
        if (--current_task->ticks_left <= 0) need_resched = 1;
    } else if (sched_ready_count() > 0) {
        need_resched = 1;
    }
}
void smp_resched_ipi(void) {
    smp_this_cpu()->resched_ipis++;
    lapic_eoi();
    need_resched = 1;
}
void smp_lapic_timer_set_masked(int masked) {
    if (!lapic_base || smp_cpu_id() == 0) return;
    uint32_t value = VECTOR_TIMER | (1U << 17);
    if (masked) value |= 1U << 16;
    lapic_write(LAPIC_LVT_TIMER, value);
}
static uint32_t bsp_apic_id(void) {
    uint32_t ebx;
    __asm__ volatile("cpuid" : "=b"(ebx) : "a"(1) : "ecx", "edx");
    return ebx >> 24;
}
static int checksum_ok(const uint8_t *data, size_t length) {
    uint8_t sum = 0;
    for (size_t i = 0; i < length; i++) sum = (uint8_t)(sum + data[i]);
    return sum == 0;
}
static uint32_t read32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}
static uint64_t read64(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}
static int parse_madt(uint64_t addr, uint32_t *apic_ids, int *count,
                      uint64_t *lapic_addr) {
    const uint8_t *madt = (const uint8_t *)addr;
    if (memcmp(madt, "APIC", 4) != 0) return -1;
    uint32_t length = read32(madt + 4);
    if (length < 44 || length > 1048576 || !checksum_ok(madt, length)) return -1;
    *lapic_addr = read32(madt + 36);
    uint32_t offset = 44;
    int found = 0;
    while (offset + 2 <= length) {
        uint8_t type = madt[offset];
        uint8_t entry_length = madt[offset + 1];
        if (entry_length < 2 || offset + entry_length > length) break;
        if (type == 0 && entry_length >= 8) {
            uint32_t flags = read32(madt + offset + 4);
            if ((flags & 1) && found < MAX_CPUS)
                apic_ids[found++] = madt[offset + 3];
        } else if (type == 5 && entry_length >= 12) {
            *lapic_addr = read64(madt + offset + 4);
        } else if (type == 9 && entry_length >= 16) {
            uint32_t flags = read32(madt + offset + 8);
            uint32_t apic_id = read32(madt + offset + 12);
            if ((flags & 1) && found < MAX_CPUS) apic_ids[found++] = apic_id;
        }
        offset += entry_length;
    }
    *count = found;
    return found > 0 ? 0 : -1;
}
static int parse_acpi(uint64_t rsdp_addr, uint32_t *apic_ids, int *count,
                      uint64_t *lapic_addr) {
    if (!rsdp_addr || rsdp_addr >= 0x100000000ULL) return -1;
    const uint8_t *rsdp = (const uint8_t *)rsdp_addr;
    if (memcmp(rsdp, "RSD PTR ", 8) != 0) return -1;
    if (!checksum_ok(rsdp, 20)) return -1;
    uint8_t revision = rsdp[15];
    uint64_t table_addr = 0;
    int use_xsdt = 0;
    if (revision >= 2) {
        uint32_t length = read32(rsdp + 20);
        if (length >= 36 && checksum_ok(rsdp, length)) {
            table_addr = read64(rsdp + 24);
            use_xsdt = 1;
        }
    }
    if (!table_addr) table_addr = read32(rsdp + 16);
    if (!table_addr || table_addr >= 0x100000000ULL) return -1;
    const uint8_t *table = (const uint8_t *)table_addr;
    if (memcmp(table, use_xsdt ? "XSDT" : "RSDT", 4) != 0) return -1;
    uint32_t length = read32(table + 4);
    if (length < 36 || length > 1048576 || !checksum_ok(table, length)) return -1;
    uint32_t entry_size = use_xsdt ? 8 : 4;
    uint32_t entries = (length - 36) / entry_size;
    for (uint32_t i = 0; i < entries; i++) {
        uint64_t entry = use_xsdt ? read64(table + 36 + i * 8)
                                  : read32(table + 36 + i * 4);
        if (!entry || entry >= 0x100000000ULL) continue;
        if (memcmp((const void *)entry, "APIC", 4) == 0)
            return parse_madt(entry, apic_ids, count, lapic_addr);
    }
    return -1;
}
static uint64_t scan_rsdp(void) {
    for (uint64_t addr = 0xe0000; addr < 0x100000; addr += 16) {
        if (memcmp((const void *)addr, "RSD PTR ", 8) == 0 &&
            checksum_ok((const uint8_t *)addr, 20))
            return addr;
    }
    return 0;
}
static int parse_mp_table(uint32_t *apic_ids, int *count, uint64_t *lapic_addr) {
    uint64_t floating = 0;
    uint16_t ebda_segment = *(volatile uint16_t *)0x40e;
    uint64_t ebda = (uint64_t)ebda_segment << 4;
    for (int region = 0; region < 2 && !floating; region++) {
        uint64_t start = region == 0 && ebda ? ebda : 0xf0000;
        uint64_t end = region == 0 && ebda ? ebda + 1024 : 0x100000;
        if (end > 0x100000) end = 0x100000;
        for (uint64_t addr = start; addr + 16 <= end; addr += 16) {
            if (memcmp((const void *)addr, "_MP_", 4) == 0 &&
                checksum_ok((const uint8_t *)addr, 16)) {
                floating = addr;
                break;
            }
        }
    }
    if (!floating) return -1;
    const uint8_t *mp = (const uint8_t *)floating;
    uint64_t config = read32(mp + 4);
    if (!config || config >= 0x100000000ULL) return -1;
    const uint8_t *cfg = (const uint8_t *)config;
    if (memcmp(cfg, "PCMP", 4) != 0) return -1;
    uint32_t length = *(const uint16_t *)(cfg + 4);
    if (length < 44 || !checksum_ok(cfg, length)) return -1;
    uint32_t entries = *(const uint16_t *)(cfg + 34);
    *lapic_addr = read32(cfg + 36);
    uint32_t offset = 44;
    int found = 0;
    for (uint32_t i = 0; i < entries && offset < length; i++) {
        uint8_t type = cfg[offset];
        if (type == 0) {
            if (offset + 20 > length) break;
            uint8_t flags = cfg[offset + 3];
            if ((flags & 1) && found < MAX_CPUS)
                apic_ids[found++] = cfg[offset + 1];
            offset += 20;
        } else if (type == 1 || type == 2 || type == 3 || type == 4) {
            offset += 8;
        } else {
            break;
        }
    }
    *count = found;
    return found > 0 ? 0 : -1;
}
static void lapic_init_cpu(int cpu_id) {
    uint64_t msr = rdmsr(0x1b);
    msr = (msr & 0xfffULL) | (lapic_base & ~0xfffULL) | (1ULL << 11);
    wrmsr(0x1b, msr);
    lapic_write(LAPIC_SVR, (1U << 8) | VECTOR_SPURIOUS);
    lapic_write(LAPIC_ESR, 0);
    lapic_write(LAPIC_ESR, 0);
    lapic_write(LAPIC_LVT_ERROR, VECTOR_SPURIOUS);
    if (cpu_id == 0) {
        lapic_write(LAPIC_LVT_LINT0, 0x700);
        lapic_write(LAPIC_LVT_LINT1, 0x400);
        lapic_write(LAPIC_LVT_TIMER, VECTOR_TIMER | (1U << 16));
    } else {
        lapic_write(LAPIC_LVT_LINT0, 1U << 16);
        lapic_write(LAPIC_LVT_LINT1, 1U << 16);
        lapic_write(LAPIC_TIMER_DIVIDE, 3);
        lapic_write(LAPIC_LVT_TIMER, VECTOR_TIMER | (1U << 17));
        lapic_write(LAPIC_TIMER_INITIAL, lapic_timer_initial);
    }
    lapic_eoi();
}
static uint16_t pit_counter(void) {
    outb(0x43, 0x00);
    uint8_t lo = inb(0x40);
    uint8_t hi = inb(0x40);
    return (uint16_t)(lo | ((uint16_t)hi << 8));
}
static void lapic_timer_calibrate(void) {
    lapic_timer_initial = 6250;
    lapic_write(LAPIC_TIMER_DIVIDE, 3);
    lapic_write(LAPIC_LVT_TIMER, VECTOR_TIMER | (1U << 16));
    lapic_write(LAPIC_TIMER_INITIAL, 0xffffffffU);
    uint16_t previous = pit_counter();
    int wraps = 0;
    uint32_t start_count = 0;
    for (uint32_t guard = 0; guard < 2000000 && wraps < 11; guard++) {
        uint16_t now = pit_counter();
        if (now > previous + 512) {
            wraps++;
            if (wraps == 1) start_count = lapic_read(LAPIC_TIMER_CURRENT);
            if (wraps == 11) {
                uint32_t end_count = lapic_read(LAPIC_TIMER_CURRENT);
                uint32_t elapsed = start_count - end_count;
                if (elapsed > 1000 && elapsed < 100000000U)
                    lapic_timer_initial = elapsed / 10;
            }
        }
        previous = now;
    }
    lapic_write(LAPIC_TIMER_INITIAL, 0);
    kprintf("smp: lapic timer calibrated initial=%u per ms\n", lapic_timer_initial);
}
static struct task *make_idle_task(int cpu_id) {
    struct task *idle = kmalloc(sizeof(*idle));
    if (!idle) return NULL;
    memset(idle, 0, sizeof(*idle));
    idle->pid = 0;
    idle->state = TASK_RUNNING;
    idle->priority = 10;
    idle->timeslice = 2;
    idle->ticks_left = 2;
    idle->kernel_stack_base = (uint64_t)kmalloc(32768);
    if (!idle->kernel_stack_base) {
        kfree(idle);
        return NULL;
    }
    idle->kernel_stack_top = idle->kernel_stack_base + 32768;
    idle->as = &kernel_as;
    idle->cpu = cpu_id;
    idle->last_cpu = cpu_id;
    strcpy(idle->cwd, "/");
    ksnprintf(idle->name, sizeof(idle->name), "idle%d", cpu_id);
    return idle;
}
static int start_ap(int cpu_id) {
    uint64_t size = (uint64_t)(&ap_trampoline_end - &ap_trampoline_start);
    if (size > PAGE_SIZE) return -1;
    memcpy((void *)AP_TRAMPOLINE_ADDR, &ap_trampoline_start, size);
    uint64_t base = AP_TRAMPOLINE_ADDR;
    *(volatile uint32_t *)(base + (&ap_trampoline_cr3 - &ap_trampoline_start)) =
        (uint32_t)(uint64_t)&boot_pml4;
    *(volatile uint64_t *)(base + (&ap_trampoline_stack - &ap_trampoline_start)) =
        cpus[cpu_id].idle->kernel_stack_top;
    *(volatile uint64_t *)(base + (&ap_trampoline_entry - &ap_trampoline_start)) =
        (uint64_t)smp_ap_entry;
    *(volatile uint32_t *)(base + (&ap_trampoline_cpu_id - &ap_trampoline_start)) =
        (uint32_t)cpu_id;
    __asm__ volatile("mfence" ::: "memory");
    uint32_t apic_id = cpus[cpu_id].apic_id;
    lapic_wait_icr();
    lapic_write(LAPIC_ICR_HIGH, apic_id << 24);
    lapic_write(LAPIC_ICR_LOW, 0x4500);
    lapic_wait_icr();
    delay_us(10000);
    lapic_wait_icr();
    lapic_write(LAPIC_ICR_HIGH, apic_id << 24);
    lapic_write(LAPIC_ICR_LOW, 0x8500);
    lapic_wait_icr();
    delay_us(10000);
    for (int attempt = 0; attempt < 2 && !cpus[cpu_id].online; attempt++) {
        lapic_wait_icr();
        lapic_write(LAPIC_ICR_HIGH, apic_id << 24);
        lapic_write(LAPIC_ICR_LOW, 0x4600 | (uint32_t)(AP_TRAMPOLINE_ADDR >> 12));
        lapic_wait_icr();
        for (int i = 0; i < 100 && !cpus[cpu_id].online; i++) delay_us(100);
    }
    for (int i = 0; i < 1000 && !cpus[cpu_id].online; i++) delay_us(100);
    return cpus[cpu_id].online ? 0 : -1;
}
void smp_ap_entry(int cpu_id) {
    wrmsr(0xc0000101, (uint64_t)&cpus[cpu_id]);
    wrmsr(0xc0000102, 0);
    uint64_t cr4;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1ULL << 5) | (1ULL << 9) | (1ULL << 10);
    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");
    __asm__ volatile("fninit");
    uint32_t mxcsr = 0x1f80;
    __asm__ volatile("ldmxcsr %0" : : "m"(mxcsr));
    gdt_init_cpu(cpu_id);
    idt_load_cpu();
    current_task = cpus[cpu_id].idle;
    tss_set_rsp0(cpus[cpu_id].idle->kernel_stack_top);
    lapic_init_cpu(cpu_id);
    __sync_fetch_and_or(&online_mask, 1U << cpu_id);
    __sync_synchronize();
    cpus[cpu_id].online = 1;
    __sync_fetch_and_add(&cpus_online, 1);
    idle_loop();
}
static uint32_t discovered_ids[MAX_CPUS];
static int discovered_count;
static uint64_t discovered_lapic;
static const char *discovered_source = "none";
void smp_discover(void) {
    uint64_t rsdp = boot_info.rsdp_addr ? boot_info.rsdp_addr : scan_rsdp();
    discovered_source = "acpi-madt";
    if (parse_acpi(rsdp, discovered_ids, &discovered_count,
                   &discovered_lapic) != 0) {
        discovered_source = "mp-table";
        if (parse_mp_table(discovered_ids, &discovered_count,
                           &discovered_lapic) != 0)
            discovered_count = 0;
    }
}
void smp_init(void) {
    if (!discovered_count) smp_discover();
    uint32_t *apic_ids = discovered_ids;
    int found = discovered_count;
    uint64_t found_lapic = discovered_lapic;
    const char *source = discovered_source;
    uint32_t bsp_id = bsp_apic_id();
    cpus[0].apic_id = bsp_id;
    if (found <= 1 || !found_lapic || found_lapic >= 0x100000000ULL) {
        cpu_count = 1;
        cpus_online = 1;
        kprintf("smp: 1 cpu online (bsp apic id %u)\n", bsp_id);
        return;
    }
    int ordered = 1;
    cpus[0].apic_id = bsp_id;
    for (int i = 0; i < found && ordered < MAX_CPUS; i++) {
        if (apic_ids[i] == bsp_id) continue;
        int duplicate = 0;
        for (int j = 1; j < ordered; j++)
            if (cpus[j].apic_id == apic_ids[i]) duplicate = 1;
        if (!duplicate) cpus[ordered++].apic_id = apic_ids[i];
    }
    cpu_count = ordered;
    lapic_base = found_lapic & PAGE_MASK;
    vmm_map_mmio(lapic_base);
    lapic_init_cpu(0);
    lapic_timer_calibrate();
    kprintf("smp: %s found %d cpus, lapic at %p, bsp apic id %u\n",
            source, cpu_count, (void *)lapic_base, bsp_id);
    for (int i = 1; i < cpu_count; i++) {
        cpus[i].idle = make_idle_task(i);
        if (!cpus[i].idle) {
            kprintf("smp: cpu %d idle allocation failed\n", i);
            continue;
        }
        cpus[i].current = cpus[i].idle;
        if (start_ap(i) == 0) {
            kprintf("smp: cpu %d online (apic id %u)\n", i, cpus[i].apic_id);
        } else {
            kprintf("smp: cpu %d failed to start (apic id %u)\n", i, cpus[i].apic_id);
            cpus[i].current = NULL;
        }
    }
    kprintf("smp: %d of %d cpus online\n", cpus_online, cpu_count);
}
void smp_format_proc(char *buf, size_t size) {
    size_t used = 0;
    used += (size_t)ksnprintf(buf + used, size - used,
                              "cpus_present %d\ncpus_online %d\n",
                              cpu_count, cpus_online);
    for (int i = 0; i < cpu_count && used + 192 < size; i++) {
        struct task *current = cpus[i].current;
        used += (size_t)ksnprintf(
            buf + used, size - used,
            "cpu%d apic_id %u online %d current_pid %d current %s ticks %lu "
            "user %lu kernel %lu idle %lu timer_irqs %lu resched_ipis %lu "
            "shootdowns %lu bkl_spins %lu\n",
            i, cpus[i].apic_id, cpus[i].online,
            current ? current->pid : -1,
            current ? current->name : "none",
            cpus[i].ticks, cpus[i].user_ticks, cpus[i].kernel_ticks,
            cpus[i].idle_ticks, cpus[i].timer_irqs, cpus[i].resched_ipis,
            cpus[i].shootdowns, cpus[i].bkl_spins);
    }
    if (used + 96 < size) {
        struct task *holder = (struct task *)bkl_holder;
        ksnprintf(buf + used, size - used, "bkl_holder_pid %d\n",
                  holder ? holder->pid : -1);
    }
}
