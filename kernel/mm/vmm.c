#include "kernel.h"

struct address_space kernel_as;
extern char boot_pml4;
#define PTE_ADDR_MASK 0x000ffffffffff000ULL
#define PTE_PS 0x80ULL

void vmm_init(void) {
    kernel_as.pml4_phys = (uint64_t)&boot_pml4;
    kernel_as.refcount = 1;
    kprintf("vmm: 4-level paging, identity map 0-4GB, user base %p\n", (void *)USER_BASE);
}
static uint64_t *table_ptr(uint64_t phys) {
    return (uint64_t *)phys;
}
static int split_large_page(uint64_t *pd, uint64_t index) {
    uint64_t entry = pd[index];
    uint64_t base = entry & 0x000fffffffe00000ULL;
    uint64_t flags = entry & (VMM_PRESENT | VMM_WRITE | VMM_USER | VMM_WANT_WRITE |
                              VMM_COW | VMM_SHARED | VMM_NOEXEC | VMM_NX);
    uint64_t pt_phys = pmm_alloc_page();
    if (!pt_phys) return -ENOMEM;
    uint64_t *pt = table_ptr(pt_phys);
    for (int i = 0; i < 512; i++) {
        pt[i] = (base + (uint64_t)i * PAGE_SIZE) | flags;
    }
    pd[index] = pt_phys | VMM_PRESENT | VMM_WRITE | (flags & VMM_USER);
    return 0;
}
static uint64_t *walk(struct address_space *as, uint64_t virt, int create, int *is_large) {
    uint64_t indices[4] = {
        (virt >> 39) & 0x1ff,
        (virt >> 30) & 0x1ff,
        (virt >> 21) & 0x1ff,
        (virt >> 12) & 0x1ff
    };
    uint64_t *table = table_ptr(as->pml4_phys);
    uint64_t intermediate = VMM_PRESENT | VMM_WRITE | (virt >= USER_BASE ? VMM_USER : 0);
    for (int level = 0; level < 3; level++) {
        uint64_t entry = table[indices[level]];
        if (!(entry & VMM_PRESENT)) {
            if (!create) return NULL;
            uint64_t phys = pmm_alloc_page();
            if (!phys) return NULL;
            table[indices[level]] = phys | intermediate;
            entry = table[indices[level]];
        }
        if (level == 2 && (entry & PTE_PS)) {
            if (is_large) *is_large = 1;
            return &table[indices[level]];
        }
        table = table_ptr(entry & PTE_ADDR_MASK);
    }
    if (is_large) *is_large = 0;
    return &table[indices[3]];
}
int vmm_map(struct address_space *as, uint64_t virt, uint64_t phys, uint64_t flags) {
    virt &= PAGE_MASK;
    phys &= PAGE_MASK;
    int is_large = 0;
    uint64_t *pte = walk(as, virt, 1, &is_large);
    if (!pte) return -ENOMEM;
    if (is_large) {
        uint64_t *pd_entry = pte;
        uint64_t pd_phys = (uint64_t)pd_entry & PAGE_MASK;
        uint64_t index = ((uint64_t)pd_entry - pd_phys) / 8;
        if (split_large_page(table_ptr(pd_phys), index) != 0) return -ENOMEM;
        pte = walk(as, virt, 0, &is_large);
        if (!pte) return -ENOMEM;
    }
    if (*pte & VMM_PRESENT) return -EEXIST;
    if (flags & VMM_WRITE) flags |= VMM_WANT_WRITE;
    if (flags & VMM_SHARED) flags &= ~VMM_COW;
    if (flags & VMM_COW) flags &= ~VMM_WRITE;
    *pte = phys | flags | VMM_PRESENT;
    invlpg(virt);
    if (as == &kernel_as) smp_tlb_shootdown();
    return 0;
}
int vmm_map_mmio(uint64_t phys) {
    phys &= PAGE_MASK;
    int is_large = 0;
    uint64_t *pte = walk(&kernel_as, phys, 1, &is_large);
    if (!pte) return -ENOMEM;
    if (is_large) {
        uint64_t *pd_entry = pte;
        uint64_t pd_phys = (uint64_t)pd_entry & PAGE_MASK;
        uint64_t index = ((uint64_t)pd_entry - pd_phys) / 8;
        if (split_large_page(table_ptr(pd_phys), index) != 0) return -ENOMEM;
        pte = walk(&kernel_as, phys, 0, &is_large);
        if (!pte) return -ENOMEM;
    }
    *pte = phys | VMM_PRESENT | VMM_WRITE | 0x18ULL | VMM_NX;
    invlpg(phys);
    smp_tlb_shootdown();
    return 0;
}
int vmm_unmap(struct address_space *as, uint64_t virt) {
    virt &= PAGE_MASK;
    int is_large = 0;
    uint64_t *pte = walk(as, virt, 0, &is_large);
    if (!pte || !(*pte & VMM_PRESENT) || is_large) return -ENOENT;
    uint64_t phys = *pte & PTE_ADDR_MASK;
    *pte = 0;
    invlpg(virt);
    if (as == &kernel_as) smp_tlb_shootdown();
    pmm_free_page(phys);
    return 0;
}
int vmm_unmap_no_free(struct address_space *as, uint64_t virt) {
    virt &= PAGE_MASK;
    int is_large = 0;
    uint64_t *pte = walk(as, virt, 0, &is_large);
    if (!pte || !(*pte & VMM_PRESENT) || is_large) return -ENOENT;
    *pte = 0;
    invlpg(virt);
    if (as == &kernel_as) smp_tlb_shootdown();
    return 0;
}
uint64_t vmm_get_pte(struct address_space *as, uint64_t virt) {
    int is_large = 0;
    uint64_t *pte = walk(as, virt, 0, &is_large);
    if (!pte) return 0;
    if (is_large) {
        uint64_t base = *pte & 0x000fffffffe00000ULL;
        return (base + (virt & 0x1fffff)) | (*pte & 0x8000000000000fffULL);
    }
    return *pte;
}
uint64_t vmm_translate(struct address_space *as, uint64_t virt) {
    uint64_t pte = vmm_get_pte(as, virt);
    if (!(pte & VMM_PRESENT)) return 0;
    return (pte & PTE_ADDR_MASK) + (virt & (PAGE_SIZE - 1));
}
int vmm_set_flags(struct address_space *as, uint64_t virt, uint64_t flags) {
    int is_large = 0;
    uint64_t *pte = walk(as, virt & PAGE_MASK, 0, &is_large);
    if (!pte || !(*pte & VMM_PRESENT) || is_large) return -ENOENT;
    if (flags & VMM_WRITE) flags |= VMM_WANT_WRITE;
    if (flags & VMM_SHARED) flags &= ~VMM_COW;
    if (flags & VMM_COW) flags &= ~VMM_WRITE;
    *pte = (*pte & PTE_ADDR_MASK) | flags | VMM_PRESENT;
    invlpg(virt);
    if (as == &kernel_as) smp_tlb_shootdown();
    return 0;
}
int vmm_handle_cow(struct address_space *as, uint64_t virt) {
    virt &= PAGE_MASK;
    int is_large = 0;
    uint64_t *pte = walk(as, virt, 0, &is_large);
    if (!pte || is_large || !(*pte & VMM_PRESENT) || !(*pte & VMM_COW) ||
        !(*pte & VMM_WANT_WRITE) || (*pte & VMM_SHARED)) return -1;
    uint64_t old_phys = *pte & PTE_ADDR_MASK;
    if (pmm_page_refcount(old_phys) <= 1) {
        *pte = (*pte & ~VMM_COW) | VMM_WRITE;
        invlpg(virt);
        return 0;
    }
    uint64_t new_phys = pmm_alloc_page();
    if (!new_phys) return -ENOMEM;
    memcpy((void *)new_phys, (void *)old_phys, PAGE_SIZE);
    *pte = new_phys | (*pte & (VMM_PRESENT | VMM_USER | VMM_WANT_WRITE |
                               VMM_NOEXEC | VMM_NX)) | VMM_WRITE;
    invlpg(virt);
    pmm_free_page(old_phys);
    return 0;
}
struct address_space *vmm_create_address_space(void) {
    struct address_space *as = kmalloc(sizeof(*as));
    if (!as) return NULL;
    memset(as, 0, sizeof(*as));
    as->pml4_phys = pmm_alloc_page();
    if (!as->pml4_phys) {
        kfree(as);
        return NULL;
    }
    uint64_t *pml4 = table_ptr(as->pml4_phys);
    uint64_t *kernel_pml4 = table_ptr(kernel_as.pml4_phys);
    for (int i = 0; i < 512; i++) {
        if (i != 1) pml4[i] = kernel_pml4[i];
    }
    as->brk_start = USER_BASE;
    as->brk = USER_BASE;
    as->mmap_next = USER_MMAP_BASE;
    as->refcount = 1;
    return as;
}
static int clone_table_level(uint64_t *src, uint64_t *dst, int level) {
    for (int i = 0; i < 512; i++) {
        uint64_t entry = src[i];
        if (!(entry & VMM_PRESENT)) continue;
        if (level == 3) {
            uint64_t phys = entry & PTE_ADDR_MASK;
            pmm_ref_page(phys);
            uint64_t new_entry = entry;
            if (!(entry & VMM_SHARED)) {
                new_entry = (entry & ~VMM_WRITE) | VMM_COW;
                src[i] = new_entry;
            }
            dst[i] = new_entry;
        } else {
            if (entry & PTE_PS) {
                dst[i] = entry;
                continue;
            }
            uint64_t phys = pmm_alloc_page();
            if (!phys) return -ENOMEM;
            dst[i] = phys | (entry & 0xfffULL);
            if (clone_table_level(table_ptr(entry & PTE_ADDR_MASK), table_ptr(phys), level + 1) != 0)
                return -ENOMEM;
        }
    }
    return 0;
}
struct address_space *vmm_clone_address_space(struct address_space *src) {
    struct address_space *as = vmm_create_address_space();
    if (!as) return NULL;
    as->brk_start = src->brk_start;
    as->brk = src->brk;
    as->mmap_next = src->mmap_next;
    uint64_t *src_pml4 = table_ptr(src->pml4_phys);
    uint64_t *dst_pml4 = table_ptr(as->pml4_phys);
    if (src_pml4[1] & VMM_PRESENT) {
        uint64_t phys = pmm_alloc_page();
        if (!phys) {
            vmm_destroy_address_space(as);
            return NULL;
        }
        dst_pml4[1] = phys | (src_pml4[1] & 0xfffULL);
        if (clone_table_level(table_ptr(src_pml4[1] & PTE_ADDR_MASK), table_ptr(phys), 1) != 0) {
            vmm_destroy_address_space(as);
            return NULL;
        }
    }
    if (current_task && current_task->as == src) write_cr3(src->pml4_phys);
    smp_tlb_shootdown();
    return as;
}
static void destroy_table_level(uint64_t *table, int level) {
    for (int i = 0; i < 512; i++) {
        uint64_t entry = table[i];
        if (!(entry & VMM_PRESENT)) continue;
        if (level == 3) {
            pmm_free_page(entry & PTE_ADDR_MASK);
        } else if (!(entry & PTE_PS)) {
            destroy_table_level(table_ptr(entry & PTE_ADDR_MASK), level + 1);
            pmm_free_page(entry & PTE_ADDR_MASK);
        }
    }
}
void vmm_destroy_address_space(struct address_space *as) {
    if (!as || as == &kernel_as) return;
    smp_tlb_shootdown();
    uint64_t *pml4 = table_ptr(as->pml4_phys);
    if (pml4[1] & VMM_PRESENT) {
        destroy_table_level(table_ptr(pml4[1] & PTE_ADDR_MASK), 1);
        pmm_free_page(pml4[1] & PTE_ADDR_MASK);
    }
    pmm_free_page(as->pml4_phys);
    kfree(as);
}
void vmm_switch(struct address_space *as) {
    if (as) write_cr3(as->pml4_phys);
}
