#include "kernel.h"

#define MAX_PAGES 1048576
static uint8_t page_bitmap[MAX_PAGES / 8];
static uint16_t page_refcounts[MAX_PAGES];
static uint64_t total_pages;
static uint64_t free_page_count;
static uint64_t alloc_hint;
extern char __kernel_start;
extern char __kernel_end;

static void bitmap_set(uint64_t page) {
    page_bitmap[page / 8] |= 1 << (page % 8);
}
static void bitmap_clear(uint64_t page) {
    page_bitmap[page / 8] &= ~(1 << (page % 8));
}
static int bitmap_test(uint64_t page) {
    return (page_bitmap[page / 8] >> (page % 8)) & 1;
}
static void reserve_range(uint64_t start, uint64_t end) {
    uint64_t first = start / PAGE_SIZE;
    uint64_t last = (end + PAGE_SIZE - 1) / PAGE_SIZE;
    for (uint64_t page = first; page < last && page < MAX_PAGES; page++) {
        if (!bitmap_test(page)) {
            bitmap_set(page);
            if (free_page_count > 0) free_page_count--;
        }
        if (page_refcounts[page] == 0) page_refcounts[page] = 1;
    }
}
void pmm_init(void) {
    memset(page_bitmap, 0xff, sizeof(page_bitmap));
    memset(page_refcounts, 0, sizeof(page_refcounts));
    total_pages = 0;
    free_page_count = 0;
    uint64_t addr = boot_info.info_addr + 8;
    while (boot_info.info_addr) {
        uint32_t type = *(uint32_t *)addr;
        uint32_t size = *(uint32_t *)(addr + 4);
        if (type == 0) break;
        if (type == 6) {
            uint32_t entry_size = *(uint32_t *)(addr + 8);
            uint64_t entry = addr + 16;
            uint64_t end = addr + size;
            while (entry + entry_size <= end) {
                uint64_t base = *(uint64_t *)entry;
                uint64_t length = *(uint64_t *)(entry + 8);
                uint32_t entry_type = *(uint32_t *)(entry + 16);
                if (entry_type == 1) {
                    uint64_t first = (base + PAGE_SIZE - 1) / PAGE_SIZE;
                    uint64_t last = (base + length) / PAGE_SIZE;
                    if (last > MAX_PAGES) last = MAX_PAGES;
                    for (uint64_t page = first; page < last; page++) {
                        if (bitmap_test(page)) {
                            bitmap_clear(page);
                            free_page_count++;
                        }
                        if (page + 1 > total_pages) total_pages = page + 1;
                    }
                }
                entry += entry_size;
            }
        }
        addr += (size + 7) & ~7ULL;
    }
    if (total_pages == 0) {
        total_pages = 65536;
        for (uint64_t page = 256; page < total_pages; page++) {
            bitmap_clear(page);
            free_page_count++;
        }
    }
    reserve_range(0, 0x100000);
    reserve_range((uint64_t)&__kernel_start, (uint64_t)&__kernel_end);
    if (boot_info.initrd_end > boot_info.initrd_start)
        reserve_range(boot_info.initrd_start, boot_info.initrd_end);
    reserve_range(boot_info.info_addr, boot_info.info_addr + 65536);
    alloc_hint = 256;
    kprintf("pmm: %lu MB total, %lu MB free\n", total_pages * 4 / 1024, free_page_count * 4 / 1024);
}
uint64_t pmm_alloc_page(void) {
    for (uint64_t i = 0; i < total_pages; i++) {
        uint64_t page = alloc_hint + i;
        if (page >= total_pages) page -= total_pages;
        if (!bitmap_test(page)) {
            bitmap_set(page);
            page_refcounts[page] = 1;
            free_page_count--;
            alloc_hint = page + 1;
            if (alloc_hint >= total_pages) alloc_hint = 256;
            memset((void *)(page * PAGE_SIZE), 0, PAGE_SIZE);
            return page * PAGE_SIZE;
        }
    }
    return 0;
}
uint64_t pmm_alloc_contiguous(size_t pages) {
    if (pages == 0) return 0;
    if (pages == 1) return pmm_alloc_page();
    uint64_t run = 0;
    for (uint64_t page = 256; page < total_pages; page++) {
        if (!bitmap_test(page)) {
            run++;
            if (run == pages) {
                uint64_t first = page - pages + 1;
                for (uint64_t p = first; p <= page; p++) {
                    bitmap_set(p);
                    page_refcounts[p] = 1;
                    free_page_count--;
                }
                memset((void *)(first * PAGE_SIZE), 0, pages * PAGE_SIZE);
                return first * PAGE_SIZE;
            }
        } else {
            run = 0;
        }
    }
    return 0;
}
void pmm_free_page(uint64_t phys) {
    uint64_t page = phys / PAGE_SIZE;
    if (page >= MAX_PAGES) return;
    if (page_refcounts[page] > 0) page_refcounts[page]--;
    if (page_refcounts[page] == 0 && bitmap_test(page)) {
        bitmap_clear(page);
        free_page_count++;
    }
}
void pmm_ref_page(uint64_t phys) {
    uint64_t page = phys / PAGE_SIZE;
    if (page < MAX_PAGES && page_refcounts[page] < 65535) page_refcounts[page]++;
}
uint16_t pmm_page_refcount(uint64_t phys) {
    uint64_t page = phys / PAGE_SIZE;
    return page < MAX_PAGES ? page_refcounts[page] : 0;
}
uint64_t pmm_total_pages(void) { return total_pages; }
uint64_t pmm_free_pages(void) { return free_page_count; }
uint64_t pmm_used_pages(void) { return total_pages - free_page_count; }
