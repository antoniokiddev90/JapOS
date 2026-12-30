#include "kernel.h"
#include "net.h"

void kmain(uint32_t magic, uint64_t info_addr) {
    smp_early_init();
    serial_init();
    multiboot_parse(magic, info_addr);
    smp_discover();
    console_init(boot_info.fb_addr, boot_info.fb_pitch, boot_info.fb_width,
                 boot_info.fb_height, boot_info.fb_bpp);
    kprintf("\033[1;36mJapOS 1.5\033[0m x86_64 kernel booting\n");
    if (magic != 0x36d76289) panic("invalid Multiboot2 magic");
    kprintf("multiboot2: info=%p cmdline=%s\n", (void *)info_addr, boot_info.cmdline);
    if (boot_info.fb_addr) {
        kprintf("framebuffer: %ux%u pitch=%u bpp=%u at %p\n", boot_info.fb_width,
                boot_info.fb_height, boot_info.fb_pitch, boot_info.fb_bpp,
                (void *)boot_info.fb_addr);
    } else {
        kprintf("framebuffer: unavailable, serial console only\n");
    }
    if (boot_info.initrd_end > boot_info.initrd_start) {
        kprintf("initrd: %p-%p (%lu KB)\n", (void *)boot_info.initrd_start,
                (void *)boot_info.initrd_end,
                (boot_info.initrd_end - boot_info.initrd_start) / 1024);
    }
    gdt_init();
    kprintf("gdt: kernel and user segments loaded, TSS ready\n");
    idt_init();
    kprintf("idt: 256 gates loaded\n");
    pic_init();
    pit_init(1000);
    kprintf("pic: remapped to vectors 32-47, pit: 1000 Hz\n");
    keyboard_init();
    mouse_init();
    random_init();
    pmm_init();
    vmm_init();
    heap_init();
    sched_init();
    pci_init();
    ahci_init();
    ata_init();
    virtio_gpu_init();
    net_init();
    e1000_init();
    vfs_init();
    struct inode *root = vfs_resolve("/", 1);
    if (!root) panic("root filesystem missing");
    if (boot_info.initrd_end > boot_info.initrd_start) {
        ramfs_load_tar(root, boot_info.initrd_start, boot_info.initrd_end);
    } else {
        panic("initrd module missing");
    }
    inode_put(root);
    struct inode *proc_root = procfs_create_root();
    if (vfs_mount("/proc", proc_root, "procfs", "proc") != 0) panic("cannot mount /proc");
    struct inode *dev_root = devfs_create_root();
    if (vfs_mount("/dev", dev_root, "devfs", "devfs") != 0) panic("cannot mount /dev");
    syscall_init();
    struct file *init_file = NULL;
    if (vfs_open("/bin/init", O_RDONLY, 0, &init_file) != 0) panic("/bin/init not found");
    struct address_space *as = vmm_create_address_space();
    if (!as) panic("cannot create init address space");
    uint64_t entry = 0, brk = 0;
    if (elf_load(as, init_file, &entry, &brk) != 0) panic("cannot load /bin/init");
    file_put(init_file);
    as->brk_start = brk;
    as->brk = brk;
    uint64_t stack_page = USER_STACK_TOP - PAGE_SIZE;
    uint64_t phys = pmm_alloc_page();
    if (!phys || vmm_map(as, stack_page, phys, VMM_PRESENT | VMM_WRITE | VMM_USER | VMM_NX) != 0)
        panic("cannot map init stack");
    uint64_t *stack = (uint64_t *)(phys + PAGE_SIZE - 64);
    stack[0] = 1;
    stack[1] = USER_STACK_TOP - 32;
    stack[2] = 0;
    stack[3] = 0;
    stack[4] = 0;
    char *argv0 = (char *)(phys + PAGE_SIZE - 32);
    strcpy(argv0, "/bin/init");
    struct task *init = task_create_user("init", as, entry, USER_STACK_TOP - 64);
    if (!init) panic("cannot create init task");
    init->ppid = 0;
    for (int i = 0; i < 3; i++) {
        struct file *tty = NULL;
        if (vfs_open("/dev/tty", i == 0 ? O_RDONLY : O_WRONLY, 0, &tty) == 0) init->fds[i] = tty;
    }
    net_start_thread();
    kprintf("init: starting pid %d\n", init->pid);
    bkl_acquire();
    smp_init();
    bkl_release();
    idle_loop();
}
