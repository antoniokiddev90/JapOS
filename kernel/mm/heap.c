#include "kernel.h"

#define CLASS_MAGIC 0x4a41504f53434c53ULL
#define LARGE_MAGIC 0x4a41504f534c5247ULL
#define FREE_MAGIC 0x4a41504f53465245ULL
static const size_t class_sizes[] = { 16, 32, 64, 128, 256, 512, 1024, 2048 };
#define CLASS_COUNT 8
struct class_header {
    uint64_t magic;
    uint64_t class_index;
    uint64_t requested;
    void *next_free;
};
struct large_header {
    uint64_t magic;
    uint64_t base;
    uint64_t pages;
    uint64_t requested;
};
static void *free_lists[CLASS_COUNT];
static uint64_t bump_current;
static uint64_t bump_end;
static uint64_t heap_used;
static uint64_t heap_total;

void heap_init(void) {
    memset(free_lists, 0, sizeof(free_lists));
    bump_current = 0;
    bump_end = 0;
    heap_used = 0;
    heap_total = 0;
    kprintf("heap: slab and bump allocator ready\n");
}
static int class_for(size_t size) {
    for (int i = 0; i < CLASS_COUNT; i++) {
        if (size <= class_sizes[i]) return i;
    }
    return -1;
}
static void *bump_alloc(size_t bytes) {
    bytes = (bytes + 15) & ~15ULL;
    if (bump_current + bytes > bump_end) {
        size_t pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
        if (pages < 16) pages = 16;
        uint64_t base = pmm_alloc_contiguous(pages);
        if (!base) return NULL;
        bump_current = base;
        bump_end = base + pages * PAGE_SIZE;
        heap_total += pages * PAGE_SIZE;
    }
    void *ptr = (void *)bump_current;
    bump_current += bytes;
    return ptr;
}
void *kmalloc(size_t size) {
    if (size == 0) size = 16;
    int cls = class_for(size);
    if (cls >= 0) {
        struct class_header *header;
        if (free_lists[cls]) {
            header = free_lists[cls];
            free_lists[cls] = header->next_free;
        } else {
            header = bump_alloc(sizeof(*header) + class_sizes[cls]);
            if (!header) return NULL;
        }
        header->magic = CLASS_MAGIC;
        header->class_index = (uint64_t)cls;
        header->requested = size;
        header->next_free = NULL;
        heap_used += class_sizes[cls];
        void *ptr = (uint8_t *)header + sizeof(*header);
        memset(ptr, 0, class_sizes[cls]);
        return ptr;
    }
    if (size > (size_t)-1 - 2 * PAGE_SIZE) return NULL;
    size_t pages = (size + PAGE_SIZE + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t base = pmm_alloc_contiguous(pages);
    if (!base) return NULL;
    struct large_header *header = (struct large_header *)base;
    header->magic = LARGE_MAGIC;
    header->base = base;
    header->pages = pages;
    header->requested = size;
    heap_used += size;
    heap_total += pages * PAGE_SIZE;
    void *ptr = (void *)(base + PAGE_SIZE);
    memset(ptr, 0, size);
    return ptr;
}
void *kmalloc_aligned(size_t size, size_t align) {
    if (align <= 16) return kmalloc(size);
    size_t total = size + align + PAGE_SIZE;
    size_t pages = (total + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t base = pmm_alloc_contiguous(pages);
    if (!base) return NULL;
    uint64_t payload = (base + PAGE_SIZE + align - 1) & ~(uint64_t)(align - 1);
    struct large_header *header = (struct large_header *)(payload - PAGE_SIZE);
    header->magic = LARGE_MAGIC;
    header->base = base;
    header->pages = pages;
    header->requested = size;
    heap_used += size;
    heap_total += pages * PAGE_SIZE;
    memset((void *)payload, 0, size);
    return (void *)payload;
}
void kfree(void *ptr) {
    if (!ptr) return;
    struct class_header *header = (struct class_header *)((uint8_t *)ptr - sizeof(*header));
    if (header->magic == CLASS_MAGIC && header->class_index < CLASS_COUNT) {
        heap_used -= class_sizes[header->class_index];
        header->magic = FREE_MAGIC;
        header->next_free = free_lists[header->class_index];
        free_lists[header->class_index] = header;
        return;
    }
    if (header->magic == FREE_MAGIC) {
        kprintf("heap: double free %p\n", ptr);
        panic("heap double free");
    }
    struct large_header *large = (struct large_header *)((uint8_t *)ptr - PAGE_SIZE);
    if (large->magic == LARGE_MAGIC) {
        uint64_t base = large->base;
        uint64_t pages = large->pages;
        heap_used -= large->requested;
        heap_total -= pages * PAGE_SIZE;
        large->magic = FREE_MAGIC;
        for (uint64_t i = 0; i < pages; i++) {
            pmm_free_page(base + i * PAGE_SIZE);
        }
        return;
    }
    kprintf("heap: invalid or double free %p\n", ptr);
    panic("heap invalid free");
}
void *kcalloc(size_t count, size_t size) {
    if (count && size > (size_t)-1 / count) return NULL;
    void *ptr = kmalloc(count * size);
    if (ptr) memset(ptr, 0, count * size);
    return ptr;
}
void *krealloc(void *ptr, size_t size) {
    if (!ptr) return kmalloc(size);
    if (size == 0) {
        kfree(ptr);
        return NULL;
    }
    struct class_header *header = (struct class_header *)((uint8_t *)ptr - sizeof(*header));
    size_t old_size;
    if (header->magic == CLASS_MAGIC) old_size = header->requested;
    else {
        struct large_header *large = (struct large_header *)((uint8_t *)ptr - PAGE_SIZE);
        old_size = large->magic == LARGE_MAGIC ? large->requested : size;
    }
    void *next = kmalloc(size);
    if (!next) return NULL;
    memcpy(next, ptr, old_size < size ? old_size : size);
    kfree(ptr);
    return next;
}
uint64_t heap_used_bytes(void) { return heap_used; }
uint64_t heap_total_bytes(void) { return heap_total; }
