#include "kernel.h"

#define MEMFD_MAX_PAGES (MEMFD_MAX_SIZE / PAGE_SIZE)
#define MEMFD_NAME_MAX 63
#define PROT_READ_VALUE 1
#define PROT_WRITE_VALUE 2
#define PROT_EXEC_VALUE 4
#define MAP_SHARED_VALUE 1

struct memfd {
    char name[MEMFD_NAME_MAX + 1];
    uint64_t size;
    uint64_t page_count;
    uint64_t page_capacity;
    uint64_t *pages;
};
static const struct inode_ops memfd_ops;
static uint64_t next_memfd_ino = 400000;

static int memfd_ensure_capacity(struct memfd *memfd, uint64_t page_count) {
    if (page_count <= memfd->page_capacity) return 0;
    uint64_t capacity = memfd->page_capacity ? memfd->page_capacity : 16;
    while (capacity < page_count) capacity *= 2;
    if (capacity > MEMFD_MAX_PAGES) capacity = MEMFD_MAX_PAGES;
    uint64_t *pages = krealloc(memfd->pages, capacity * sizeof(uint64_t));
    if (!pages) return -ENOMEM;
    for (uint64_t i = memfd->page_capacity; i < capacity; i++) pages[i] = 0;
    memfd->pages = pages;
    memfd->page_capacity = capacity;
    return 0;
}
static int memfd_resize(struct inode *inode, uint64_t length) {
    struct memfd *memfd = inode->private;
    if (length > MEMFD_MAX_SIZE) return -EFBIG;
    uint64_t page_count = (length + PAGE_SIZE - 1) / PAGE_SIZE;
    if (page_count > memfd->page_count) {
        int result = memfd_ensure_capacity(memfd, page_count);
        if (result != 0) return result;
        uint64_t allocated = memfd->page_count;
        for (; allocated < page_count; allocated++) {
            uint64_t phys = pmm_alloc_page();
            if (!phys) {
                for (uint64_t i = memfd->page_count; i < allocated; i++) {
                    pmm_free_page(memfd->pages[i]);
                    memfd->pages[i] = 0;
                }
                return -ENOMEM;
            }
            memfd->pages[allocated] = phys;
        }
        memfd->page_count = page_count;
    } else if (page_count < memfd->page_count) {
        if (page_count > 0 && (length & (PAGE_SIZE - 1)) != 0) {
            uint64_t phys = memfd->pages[page_count - 1];
            memset((uint8_t *)phys + (length & (PAGE_SIZE - 1)), 0,
                   PAGE_SIZE - (length & (PAGE_SIZE - 1)));
        }
        for (uint64_t i = page_count; i < memfd->page_count; i++) {
            pmm_free_page(memfd->pages[i]);
            memfd->pages[i] = 0;
        }
        memfd->page_count = page_count;
    } else if (length < memfd->size && page_count > 0 &&
               (length & (PAGE_SIZE - 1)) != 0) {
        uint64_t phys = memfd->pages[page_count - 1];
        memset((uint8_t *)phys + (length & (PAGE_SIZE - 1)), 0,
               PAGE_SIZE - (length & (PAGE_SIZE - 1)));
    }
    memfd->size = length;
    inode->size = length;
    inode->mtime = wall_time_seconds();
    inode->ctime = inode->mtime;
    return 0;
}
static int memfd_read(struct file *f, void *buf, size_t len) {
    struct memfd *memfd = f->inode->private;
    if (f->offset >= memfd->size) return 0;
    uint64_t available = memfd->size - f->offset;
    if (len > available) len = (size_t)available;
    size_t done = 0;
    while (done < len) {
        uint64_t position = f->offset + done;
        uint64_t phys = memfd->pages[position / PAGE_SIZE];
        size_t chunk = (size_t)(PAGE_SIZE - (position & (PAGE_SIZE - 1)));
        if (chunk > len - done) chunk = len - done;
        memmove((uint8_t *)buf + done,
               (uint8_t *)phys + (position & (PAGE_SIZE - 1)), chunk);
        done += chunk;
    }
    f->offset += done;
    return (int)done;
}
static int memfd_write(struct file *f, const void *buf, size_t len) {
    struct memfd *memfd = f->inode->private;
    if (f->flags & O_APPEND) f->offset = memfd->size;
    if (len == 0) return 0;
    if (f->offset >= MEMFD_MAX_SIZE) return -EFBIG;
    if (len > MEMFD_MAX_SIZE - f->offset)
        len = (size_t)(MEMFD_MAX_SIZE - f->offset);
    uint64_t end = f->offset + len;
    if (end > memfd->size) {
        int result = memfd_resize(f->inode, end);
        if (result != 0) return result;
    }
    size_t done = 0;
    while (done < len) {
        uint64_t position = f->offset + done;
        uint64_t phys = memfd->pages[position / PAGE_SIZE];
        size_t chunk = (size_t)(PAGE_SIZE - (position & (PAGE_SIZE - 1)));
        if (chunk > len - done) chunk = len - done;
        memmove((uint8_t *)phys + (position & (PAGE_SIZE - 1)),
               (const uint8_t *)buf + done, chunk);
        done += chunk;
    }
    f->offset += done;
    f->inode->mtime = wall_time_seconds();
    return (int)done;
}
static int memfd_truncate(struct inode *inode, uint64_t length) {
    return memfd_resize(inode, length);
}
static void memfd_release(struct inode *inode) {
    struct memfd *memfd = inode->private;
    for (uint64_t i = 0; i < memfd->page_count; i++)
        pmm_free_page(memfd->pages[i]);
    kfree(memfd->pages);
    kfree(memfd);
    kfree(inode);
}
static const struct inode_ops memfd_ops = {
    .read = memfd_read,
    .write = memfd_write,
    .truncate = memfd_truncate,
    .release = memfd_release
};
int memfd_create_file(const char *name, int flags, struct file **out) {
    if (flags & ~MFD_CLOEXEC) return -EINVAL;
    if (strlen(name) > MEMFD_NAME_MAX) return -ENAMETOOLONG;
    struct memfd *memfd = kmalloc(sizeof(*memfd));
    struct inode *inode = inode_alloc(S_IFREG | 0600, &memfd_ops);
    if (!memfd || !inode) {
        kfree(memfd);
        kfree(inode);
        return -ENOMEM;
    }
    memset(memfd, 0, sizeof(*memfd));
    strcpy(memfd->name, name);
    inode->private = memfd;
    inode->ino = next_memfd_ino++;
    inode->dev_id = 5;
    inode->size = 0;
    inode->nlink = 0;
    int file_flags = O_RDWR;
    if (flags & MFD_CLOEXEC) file_flags |= O_CLOEXEC;
    *out = file_alloc(inode, file_flags);
    if (!*out) {
        kfree(memfd);
        kfree(inode);
        return -ENOMEM;
    }
    return 0;
}
int memfd_is_file(struct file *f) {
    return f && f->inode && f->inode->ops == &memfd_ops;
}
int memfd_validate_mmap(struct file *f, uint64_t len, int prot, int flags,
                        uint64_t offset) {
    struct memfd *memfd = f->inode->private;
    if (prot & PROT_EXEC_VALUE) return -EACCES;
    if ((prot & PROT_WRITE_VALUE) && (f->flags & 3) == O_RDONLY) return -EACCES;
    if ((prot & PROT_READ_VALUE) && (f->flags & 3) == O_WRONLY) return -EACCES;
    if (offset & (PAGE_SIZE - 1)) return -EINVAL;
    if (offset >= memfd->size) return -EINVAL;
    if (len > memfd->size - offset) return -EINVAL;
    (void)flags;
    return 0;
}
int memfd_map(struct file *f, struct address_space *as, uint64_t base, uint64_t len,
              int prot, int flags, uint64_t offset) {
    struct memfd *memfd = f->inode->private;
    uint64_t pages = (len + PAGE_SIZE - 1) / PAGE_SIZE;
    int shared = (flags & 3) == MAP_SHARED_VALUE;
    uint64_t page_flags = VMM_PRESENT | VMM_USER | VMM_NOEXEC | VMM_NX;
    if (shared) page_flags |= VMM_SHARED;
    if (prot & PROT_WRITE_VALUE) page_flags |= VMM_WRITE;
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t source = memfd->pages[offset / PAGE_SIZE + i];
        uint64_t phys = source;
        if (shared) {
            pmm_ref_page(phys);
        } else {
            phys = pmm_alloc_page();
            if (!phys) {
                for (uint64_t j = 0; j < i; j++)
                    vmm_unmap(as, base + j * PAGE_SIZE);
                return -ENOMEM;
            }
            memcpy((void *)phys, (void *)source, PAGE_SIZE);
        }
        if (vmm_map(as, base + i * PAGE_SIZE, phys, page_flags) != 0) {
            pmm_free_page(phys);
            for (uint64_t j = 0; j < i; j++)
                vmm_unmap(as, base + j * PAGE_SIZE);
            return -ENOMEM;
        }
    }
    return 0;
}
