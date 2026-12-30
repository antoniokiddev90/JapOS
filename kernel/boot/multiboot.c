#include "kernel.h"

struct multiboot_info boot_info;
struct mb_tag {
    uint32_t type;
    uint32_t size;
};
void multiboot_parse(uint32_t magic, uint64_t info_addr) {
    memset(&boot_info, 0, sizeof(boot_info));
    boot_info.magic = magic;
    boot_info.info_addr = info_addr;
    if (magic != 0x36d76289 || !info_addr) return;
    uint64_t addr = info_addr + 8;
    for (;;) {
        struct mb_tag *tag = (struct mb_tag *)addr;
        if (tag->type == 0 || tag->size < 8) break;
        if (tag->type == 1) {
            const char *cmdline = (const char *)(addr + 8);
            strncpy(boot_info.cmdline, cmdline, sizeof(boot_info.cmdline) - 1);
        } else if (tag->type == 3) {
            boot_info.initrd_start = *(uint32_t *)(addr + 8);
            boot_info.initrd_end = *(uint32_t *)(addr + 12);
        } else if (tag->type == 6) {
            uint32_t entry_size = *(uint32_t *)(addr + 8);
            uint64_t entry = addr + 16;
            uint64_t end = addr + tag->size;
            while (entry + entry_size <= end) {
                uint64_t base = *(uint64_t *)entry;
                uint64_t length = *(uint64_t *)(entry + 8);
                uint32_t type = *(uint32_t *)(entry + 16);
                if (type == 1) boot_info.mem_total_kb += length / 1024;
                (void)base;
                entry += entry_size;
            }
        } else if (tag->type == 14 || tag->type == 15) {
            boot_info.rsdp_addr = addr + 8;
        } else if (tag->type == 8) {
            boot_info.fb_addr = *(uint64_t *)(addr + 8);
            boot_info.fb_pitch = *(uint32_t *)(addr + 16);
            boot_info.fb_width = *(uint32_t *)(addr + 20);
            boot_info.fb_height = *(uint32_t *)(addr + 24);
            boot_info.fb_bpp = *(uint8_t *)(addr + 28);
        }
        addr += (tag->size + 7) & ~7ULL;
    }
}
