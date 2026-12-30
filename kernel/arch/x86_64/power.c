#include "kernel.h"

static uint16_t read16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static uint32_t read32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t read64(const uint8_t *p) {
    return (uint64_t)read32(p) | ((uint64_t)read32(p + 4) << 32);
}
static int checksum_ok(const uint8_t *p, uint32_t length) {
    uint8_t sum = 0;
    for (uint32_t i = 0; i < length; i++) sum = (uint8_t)(sum + p[i]);
    return sum == 0;
}
static uint64_t scan_rsdp(void) {
    uint16_t ebda_segment = read16((const uint8_t *)0x40e);
    uint64_t starts[2] = {(uint64_t)ebda_segment << 4, 0xe0000};
    uint64_t ends[2] = {starts[0] + 1024, 0x100000};
    for (int area = 0; area < 2; area++) {
        if (starts[area] < 0x400 || starts[area] >= ends[area]) continue;
        for (uint64_t addr = starts[area]; addr + 20 <= ends[area]; addr += 16) {
            const uint8_t *p = (const uint8_t *)addr;
            if (memcmp(p, "RSD PTR ", 8) == 0 && checksum_ok(p, 20)) return addr;
        }
    }
    return 0;
}
static const uint8_t *find_table(const char *signature) {
    uint64_t rsdp_addr = boot_info.rsdp_addr ? boot_info.rsdp_addr : scan_rsdp();
    if (!rsdp_addr || rsdp_addr >= 0x100000000ULL) return NULL;
    const uint8_t *rsdp = (const uint8_t *)rsdp_addr;
    if (memcmp(rsdp, "RSD PTR ", 8) != 0 || !checksum_ok(rsdp, 20)) return NULL;
    uint64_t root_addr = 0;
    int entry_size = 4;
    if (rsdp[15] >= 2) {
        uint32_t length = read32(rsdp + 20);
        if (length >= 36 && checksum_ok(rsdp, length)) {
            root_addr = read64(rsdp + 24);
            entry_size = 8;
        }
    }
    if (!root_addr) {
        root_addr = read32(rsdp + 16);
        entry_size = 4;
    }
    if (!root_addr || root_addr >= 0x100000000ULL) return NULL;
    const uint8_t *root = (const uint8_t *)root_addr;
    if (memcmp(root, entry_size == 8 ? "XSDT" : "RSDT", 4) != 0) return NULL;
    uint32_t root_length = read32(root + 4);
    if (root_length < 36 || root_length > 65536 || !checksum_ok(root, root_length))
        return NULL;
    uint32_t entries = (root_length - 36) / (uint32_t)entry_size;
    for (uint32_t i = 0; i < entries; i++) {
        uint64_t addr = entry_size == 8 ? read64(root + 36 + i * 8)
                                        : read32(root + 36 + i * 4);
        if (!addr || addr >= 0x100000000ULL) continue;
        const uint8_t *table = (const uint8_t *)addr;
        if (memcmp(table, signature, 4) != 0) continue;
        uint32_t length = read32(table + 4);
        if (length >= 36 && length <= 1048576 && checksum_ok(table, length))
            return table;
    }
    return NULL;
}
static int aml_integer(const uint8_t *p, const uint8_t *end, uint64_t *value,
                       const uint8_t **next) {
    if (p >= end) return -1;
    if (*p == 0x00) {
        *value = 0;
        *next = p + 1;
        return 0;
    }
    if (*p == 0x01) {
        *value = 1;
        *next = p + 1;
        return 0;
    }
    if (*p == 0x0a && p + 1 < end) {
        *value = p[1];
        *next = p + 2;
        return 0;
    }
    if (*p == 0x0b && p + 2 < end) {
        *value = read16(p + 1);
        *next = p + 3;
        return 0;
    }
    if (*p == 0x0c && p + 4 < end) {
        *value = read32(p + 1);
        *next = p + 5;
        return 0;
    }
    if (*p == 0x0e && p + 8 < end) {
        *value = read64(p + 1);
        *next = p + 9;
        return 0;
    }
    return -1;
}
static int find_s5_types(const uint8_t *dsdt, uint32_t *slp_typa,
                         uint32_t *slp_typb) {
    uint32_t length = read32(dsdt + 4);
    if (length < 36 || length > 1048576) return -1;
    const uint8_t *end = dsdt + length;
    for (const uint8_t *p = dsdt + 36; p + 4 <= end; p++) {
        if (memcmp(p, "_S5_", 4) != 0) continue;
        const uint8_t *q = p + 4;
        if (q >= end || *q != 0x12) continue;
        q++;
        if (q >= end) continue;
        uint32_t package_length = *q & 0x3f;
        int length_bytes = (*q >> 6) & 3;
        if (length_bytes == 0) {
            q++;
        } else {
            if (q + 1 + length_bytes > end) continue;
            package_length = *q & 0x0f;
            for (int i = 0; i < length_bytes; i++)
                package_length |= (uint32_t)q[1 + i] << (4 + i * 8);
            q += 1 + length_bytes;
        }
        (void)package_length;
        if (q >= end) continue;
        uint32_t elements = *q++;
        if (elements < 1 || elements > 8) continue;
        uint64_t first = 0;
        uint64_t second = 0;
        const uint8_t *next = NULL;
        if (aml_integer(q, end, &first, &next) != 0) continue;
        q = next;
        if (elements >= 2 && aml_integer(q, end, &second, &next) == 0)
            q = next;
        else
            second = first;
        if (first > 7 || second > 7) continue;
        *slp_typa = (uint32_t)first;
        *slp_typb = (uint32_t)second;
        return 0;
    }
    return -1;
}
static void delay_loops(uint32_t loops) {
    for (volatile uint32_t i = 0; i < loops; i++) {
    }
}
static void poweroff_acpi(void) {
    const uint8_t *fadt = find_table("FACP");
    if (!fadt) return;
    uint32_t fadt_length = read32(fadt + 4);
    if (fadt_length < 116) return;
    uint32_t smi_cmd = read32(fadt + 48);
    uint8_t acpi_enable = fadt[52];
    uint32_t pm1a_cnt = read32(fadt + 64);
    uint32_t pm1b_cnt = read32(fadt + 68);
    uint64_t dsdt_addr = read32(fadt + 40);
    if (fadt_length >= 148 && read64(fadt + 140))
        dsdt_addr = read64(fadt + 140);
    if (!pm1a_cnt || pm1a_cnt > 0xffff || !dsdt_addr ||
        dsdt_addr >= 0x100000000ULL)
        return;
    const uint8_t *dsdt = (const uint8_t *)dsdt_addr;
    if (memcmp(dsdt, "DSDT", 4) != 0) return;
    uint32_t dsdt_length = read32(dsdt + 4);
    if (dsdt_length < 36 || dsdt_length > 1048576 ||
        !checksum_ok(dsdt, dsdt_length))
        return;
    uint32_t slp_typa = 0;
    uint32_t slp_typb = 0;
    if (find_s5_types(dsdt, &slp_typa, &slp_typb) != 0) return;
    if (smi_cmd && smi_cmd <= 0xffff && acpi_enable &&
        !(inw((uint16_t)pm1a_cnt) & 1U)) {
        outb((uint16_t)smi_cmd, acpi_enable);
        for (int i = 0; i < 100000; i++) {
            if (inw((uint16_t)pm1a_cnt) & 1U) break;
            delay_loops(100);
        }
    }
    kprintf("power: ACPI S5 pm1a=0x%x type=%u pm1b=0x%x type=%u\n",
            pm1a_cnt, slp_typa, pm1b_cnt, slp_typb);
    outw((uint16_t)pm1a_cnt,
         (uint16_t)((slp_typa << 10) | (1U << 13)));
    if (pm1b_cnt && pm1b_cnt <= 0xffff)
        outw((uint16_t)pm1b_cnt,
             (uint16_t)((slp_typb << 10) | (1U << 13)));
    delay_loops(1000000);
}
void power_sync_filesystems(void) {
    blkdev_sync_all();
}
void power_halt_system(void) __attribute__((noreturn));
void power_halt_system(void) {
    power_sync_filesystems();
    kprintf("power: system halted\n");
    smp_panic_halt_others();
    cli();
    for (;;) cpu_halt();
}
void power_off_system(void) __attribute__((noreturn));
void power_off_system(void) {
    power_sync_filesystems();
    kprintf("power: powering off\n");
    smp_panic_halt_others();
    cli();
    poweroff_acpi();
    outw(0x604, 0x2000);
    delay_loops(1000000);
    outw(0xb004, 0x2000);
    delay_loops(1000000);
    outw(0x4004, 0x3400);
    delay_loops(1000000);
    kprintf("power: poweroff failed, system halted\n");
    for (;;) cpu_halt();
}
void power_reboot_system(void) __attribute__((noreturn));
void power_reboot_system(void) {
    power_sync_filesystems();
    kprintf("power: rebooting\n");
    smp_panic_halt_others();
    cli();
    for (int i = 0; i < 100000; i++) {
        if (!(inb(0x64) & 0x02)) break;
    }
    outb(0x64, 0xfe);
    delay_loops(1000000);
    outb(0xcf9, 0x06);
    delay_loops(1000000);
    uint8_t zero = 0;
    __asm__ volatile("lidt %0" : : "m"(zero));
    __asm__ volatile("int3");
    for (;;) cpu_halt();
}
int power_capabilities(void) {
    return 1 | 2 | 4;
}
