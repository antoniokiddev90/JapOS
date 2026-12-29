#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct block {
    size_t size;
    int free;
    int mapped;
    struct block *next;
    struct block *prev;
};
#define HEADER_SIZE 32
static struct block *heap_head;
static struct block *heap_tail;
static size_t align_up(size_t size) {
    return (size + 15) & ~(size_t)15;
}
static struct block *extend_heap(size_t size) {
    size_t total = align_up(size + HEADER_SIZE);
    if (total < 65536) total = 65536;
    void *base = sbrk((long)total);
    if (base == (void *)-1) return NULL;
    struct block *block = base;
    block->size = total - HEADER_SIZE;
    block->free = 1;
    block->mapped = 0;
    block->next = NULL;
    block->prev = heap_tail;
    if (heap_tail) heap_tail->next = block;
    else heap_head = block;
    heap_tail = block;
    return block;
}
static void split_block(struct block *block, size_t size) {
    if (block->size < size + HEADER_SIZE + 16) return;
    struct block *rest = (struct block *)((char *)block + HEADER_SIZE + size);
    rest->size = block->size - size - HEADER_SIZE;
    rest->free = 1;
    rest->mapped = 0;
    rest->next = block->next;
    rest->prev = block;
    if (rest->next) rest->next->prev = rest;
    else heap_tail = rest;
    block->next = rest;
    block->size = size;
}
void *malloc(size_t size) {
    if (size == 0) size = 16;
    size = align_up(size);
    if (size >= 65536) {
        size_t total = align_up(size + 4096);
        void *base = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (base == MAP_FAILED) return NULL;
        struct block *block = base;
        block->size = total;
        block->free = 0;
        block->mapped = 0x4a41504f;
        block->next = NULL;
        block->prev = NULL;
        return (char *)base + 4096;
    }
    for (struct block *block = heap_head; block; block = block->next) {
        if (block->free && block->size >= size) {
            split_block(block, size);
            block->free = 0;
            return (char *)block + HEADER_SIZE;
        }
    }
    struct block *block = extend_heap(size);
    if (!block) {
        errno = ENOMEM;
        return NULL;
    }
    split_block(block, size);
    block->free = 0;
    return (char *)block + HEADER_SIZE;
}
void free(void *ptr) {
    if (!ptr) return;
    if ((uintptr_t)ptr % 4096 == 0) {
        struct block *mapped = (struct block *)((char *)ptr - 4096);
        if (mapped->mapped == 0x4a41504f) {
            munmap(mapped, mapped->size);
            return;
        }
    }
    struct block *block = (struct block *)((char *)ptr - HEADER_SIZE);
    block->free = 1;
    if (block->next && block->next->free &&
        (char *)block + HEADER_SIZE + block->size == (char *)block->next) {
        block->size += HEADER_SIZE + block->next->size;
        block->next = block->next->next;
        if (block->next) block->next->prev = block;
        else heap_tail = block;
    }
    if (block->prev && block->prev->free &&
        (char *)block->prev + HEADER_SIZE + block->prev->size == (char *)block) {
        struct block *prev = block->prev;
        prev->size += HEADER_SIZE + block->size;
        prev->next = block->next;
        if (prev->next) prev->next->prev = prev;
        else heap_tail = prev;
    }
}
void *calloc(size_t count, size_t size) {
    if (count && size > (size_t)-1 / count) return NULL;
    void *ptr = malloc(count * size);
    if (ptr) memset(ptr, 0, count * size);
    return ptr;
}
void *realloc(void *ptr, size_t size) {
    if (!ptr) return malloc(size);
    if (size == 0) {
        free(ptr);
        return NULL;
    }
    size_t old_size;
    if ((uintptr_t)ptr % 4096 == 0) {
        struct block *mapped = (struct block *)((char *)ptr - 4096);
        old_size = mapped->mapped == 0x4a41504f ? mapped->size - 4096 : size;
    } else {
        struct block *block = (struct block *)((char *)ptr - HEADER_SIZE);
        old_size = block->size;
        if (align_up(size) <= old_size) {
            split_block(block, align_up(size));
            return ptr;
        }
    }
    void *next = malloc(size);
    if (!next) return NULL;
    memcpy(next, ptr, old_size < size ? old_size : size);
    free(ptr);
    return next;
}
