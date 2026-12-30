#include "kernel.h"
#include "net.h"

int keyboard_module_owned(void);
void keyboard_set_module_owned(int owned);

#define JMOD_DMA_MAX_BYTES (4U * 1024U * 1024U)
#define JMOD_TX_QUEUE_MAX 64
#define JMOD_CUSTOM_RING_SIZE 8192
#define JMOD_REQUEST_TIMEOUT_MS 5000
#define JMOD_LOAD_TIMEOUT_MS 10000

struct jmod_dma_block {
    uint64_t phys;
    uint64_t user;
    size_t pages;
    struct jmod_dma_block *next;
};
struct jmod_mmio_block {
    uint64_t user;
    size_t pages;
    struct jmod_mmio_block *next;
};
struct jmod_frame {
    struct jmod_frame *next;
    uint32_t length;
    uint8_t data[1518];
};
struct jmod_pending {
    struct jmod_pending *next;
    struct jmod_request *request;
    struct task *waiter;
    int taken;
    int done;
    int abandoned;
};
struct jmod_module {
    struct jmod_manifest manifest;
    uint32_t id;
    uint64_t token;
    uint32_t state;
    int pid;
    struct task *task;
    uint64_t load_deadline;
    int has_pci;
    uint8_t bus;
    uint8_t slot;
    uint8_t func;
    uint8_t irq;
    uint16_t pci_vendor;
    uint16_t pci_device;
    uint32_t bars[6];
    uint32_t bar_sizes[6];
    int bar_is_io[6];
    volatile uint64_t irq_count;
    uint64_t irq_seen;
    struct task *irq_waiter;
    struct jmod_dma_block *dma_blocks;
    size_t dma_bytes;
    struct jmod_mmio_block *mmio_blocks;
    int interface_ready;
    struct jmod_register reg;
    int net_active;
    struct jmod_frame *tx_head;
    struct jmod_frame *tx_tail;
    int tx_count;
    struct task *tx_waiter;
    struct blkdev *blk;
    uint8_t custom_ring[JMOD_CUSTOM_RING_SIZE];
    size_t custom_head;
    size_t custom_tail;
    struct task *custom_waiter;
    struct jmod_pending *pending_head;
    struct jmod_pending *pending_tail;
    uint32_t next_request_id;
    struct inode *fs_root;
    char fs_target[JMOD_PATH_MAX];
    int fs_refs;
    int dead;
    struct jmod_module *next;
};

static struct jmod_module *module_list;
static uint32_t next_module_id = 1;
static struct jmod_module *active_net_module;
static struct jmod_module *ps2_keyboard_owner;

static const char *type_names[] = {
    "invalid", "network", "disk", "filesystem", "display", "keyboard", "pci", "custom"
};

static void wake_task(struct task *task) {
    if (task && task->state == TASK_BLOCKED) {
        task->state = TASK_READY;
        need_resched = 1;
    }
}
static int block_until(uint64_t deadline) {
    if (current_task->pending & ~current_task->blocked) return -EINTR;
    if (deadline && tick_count >= deadline) return -EAGAIN;
    current_task->sleep_until = deadline;
    current_task->state = TASK_BLOCKED;
    schedule();
    current_task->sleep_until = 0;
    if (current_task->pending & ~current_task->blocked) return -EINTR;
    return 0;
}
static struct jmod_module *find_module(const char *name) {
    for (struct jmod_module *mod = module_list; mod; mod = mod->next) {
        if (strcmp(mod->manifest.name, name) == 0) return mod;
    }
    return NULL;
}
static struct jmod_module *find_module_id(uint32_t id) {
    for (struct jmod_module *mod = module_list; mod; mod = mod->next) {
        if (mod->id == id) return mod;
    }
    return NULL;
}
static struct jmod_module *current_module(void) {
    if (!current_task || !current_task->jmod) return NULL;
    return (struct jmod_module *)current_task->jmod;
}
static int valid_module_name(const char *name) {
    size_t len = strlen(name);
    if (len == 0 || len >= JMOD_NAME_MAX) return 0;
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) return 0;
    }
    return 1;
}
static uint32_t allowed_caps(uint32_t type) {
    uint32_t common = JMOD_CAP_PCI_CONFIG | JMOD_CAP_MMIO | JMOD_CAP_PORTIO |
                      JMOD_CAP_DMA | JMOD_CAP_IRQ;
    switch (type) {
    case JMOD_TYPE_NETWORK: return common | JMOD_CAP_NET_RAW;
    case JMOD_TYPE_DISK: return common | JMOD_CAP_BLKDEV;
    case JMOD_TYPE_FILESYSTEM: return JMOD_CAP_MOUNT;
    case JMOD_TYPE_DISPLAY: return common | JMOD_CAP_DISPLAY_PRESENT;
    case JMOD_TYPE_KEYBOARD: return common | JMOD_CAP_INPUT_INJECT;
    case JMOD_TYPE_PCI: return common | JMOD_CAP_PCI_SCAN;
    case JMOD_TYPE_CUSTOM: return common | JMOD_CAP_CHARDEV;
    default: return 0;
    }
}
static int builtin_pci_device(uint16_t vendor, uint16_t device, uint32_t class_code) {
    if (vendor == 0x8086 && (device == 0x100e || device == 0x100f ||
                             device == 0x153a || device == 0x10ea)) return 1;
    if (vendor == 0x1af4 && device == 0x1050) return 1;
    if ((class_code >> 8) == 0x0106) return 1;
    return 0;
}
static void probe_bars(struct jmod_module *mod) {
    for (int bar = 0; bar < 6; bar++) {
        uint8_t offset = (uint8_t)(0x10 + bar * 4);
        uint32_t original = pci_read32(mod->bus, mod->slot, mod->func, offset);
        mod->bars[bar] = original;
        mod->bar_is_io[bar] = (original & 1U) != 0;
        if (!original) {
            mod->bar_sizes[bar] = 0;
            continue;
        }
        pci_write32(mod->bus, mod->slot, mod->func, offset, 0xffffffffU);
        uint32_t mask = pci_read32(mod->bus, mod->slot, mod->func, offset);
        pci_write32(mod->bus, mod->slot, mod->func, offset, original);
        if (mod->bar_is_io[bar]) {
            mask &= ~3U;
            mod->bar_sizes[bar] = mask ? (~mask + 1U) : 0;
        } else {
            mask &= ~0xfU;
            mod->bar_sizes[bar] = mask ? (~mask + 1U) : 0;
            if ((original & 0x6U) == 0x4U && bar < 5) {
                mod->bars[bar + 1] = pci_read32(mod->bus, mod->slot, mod->func,
                                                (uint8_t)(offset + 4));
                mod->bar_sizes[bar + 1] = 0;
                bar++;
            }
        }
    }
}
static int claim_pci(struct jmod_module *mod) {
    if (mod->manifest.pci_id_count == 0) return 0;
    for (int bus = 0; bus < 256; bus++) {
        for (int slot = 0; slot < 32; slot++) {
            for (int func = 0; func < 8; func++) {
                uint32_t id = pci_read32((uint8_t)bus, (uint8_t)slot, (uint8_t)func, 0);
                uint16_t vendor = (uint16_t)(id & 0xffff);
                uint16_t device = (uint16_t)(id >> 16);
                if (vendor == 0xffff) {
                    if (func == 0) break;
                    continue;
                }
                int wanted = 0;
                for (uint32_t i = 0; i < mod->manifest.pci_id_count; i++) {
                    if (mod->manifest.pci_ids[i].vendor == vendor &&
                        mod->manifest.pci_ids[i].device == device) wanted = 1;
                }
                if (!wanted) continue;
                uint32_t class_code = pci_read32((uint8_t)bus, (uint8_t)slot,
                                                 (uint8_t)func, 8) >> 8;
                if (builtin_pci_device(vendor, device, class_code)) return -EBUSY;
                for (struct jmod_module *other = module_list; other; other = other->next) {
                    if (other != mod && other->has_pci && other->bus == bus &&
                        other->slot == slot && other->func == func) return -EBUSY;
                }
                mod->has_pci = 1;
                mod->bus = (uint8_t)bus;
                mod->slot = (uint8_t)slot;
                mod->func = (uint8_t)func;
                mod->pci_vendor = vendor;
                mod->pci_device = device;
                mod->irq = (uint8_t)(pci_read32(mod->bus, mod->slot, mod->func, 0x3c) & 0xff);
                probe_bars(mod);
                if (mod->irq < 16 && (mod->manifest.caps & JMOD_CAP_IRQ)) pic_unmask(mod->irq);
                kprintf("jmod: %s claimed pci %02x:%02x.%u %04x:%04x irq=%u\n",
                        mod->manifest.name, bus, slot, func, vendor, device, mod->irq);
                return 0;
            }
        }
    }
    return -ENODEV;
}
static int submit_request(struct jmod_module *mod, struct jmod_request *request) {
    if (!mod->interface_ready || mod->state != JMOD_STATE_RUNNING) return -ENODEV;
    struct jmod_pending *pending = kmalloc(sizeof(*pending));
    if (!pending) return -ENOMEM;
    memset(pending, 0, sizeof(*pending));
    pending->request = request;
    pending->waiter = current_task;
    request->id = ++mod->next_request_id;
    if (mod->pending_tail) mod->pending_tail->next = pending;
    else mod->pending_head = pending;
    mod->pending_tail = pending;
    wake_task(mod->task);
    uint64_t deadline = tick_count + JMOD_REQUEST_TIMEOUT_MS;
    int result = 0;
    while (!pending->done) {
        if (mod->state != JMOD_STATE_RUNNING) {
            result = -ENODEV;
            break;
        }
        if (block_until(deadline) != 0) {
            result = tick_count >= deadline ? -ETIMEDOUT : -EINTR;
            break;
        }
    }
    if (result == 0) result = request->result;
    if (pending->done) {
        kfree(pending);
    } else {
        pending->abandoned = 1;
        pending->waiter = NULL;
        if (!pending->taken) {
            struct jmod_pending **link = &mod->pending_head;
            while (*link && *link != pending) link = &(*link)->next;
            if (*link) *link = pending->next;
            if (mod->pending_tail == pending) {
                mod->pending_tail = NULL;
                for (struct jmod_pending *p = mod->pending_head; p; p = p->next)
                    mod->pending_tail = p;
            }
            kfree(pending);
        }
    }
    return result;
}
static int module_net_transmit(const uint8_t *frame, size_t len) {
    struct jmod_module *mod = active_net_module;
    if (!mod || mod->state != JMOD_STATE_RUNNING || len > 1518) return -ENODEV;
    if (mod->tx_count >= JMOD_TX_QUEUE_MAX) return -ENOBUFS;
    struct jmod_frame *queued = kmalloc(sizeof(*queued));
    if (!queued) return -ENOMEM;
    queued->next = NULL;
    queued->length = (uint32_t)len;
    memcpy(queued->data, frame, len);
    if (mod->tx_tail) mod->tx_tail->next = queued;
    else mod->tx_head = queued;
    mod->tx_tail = queued;
    mod->tx_count++;
    wake_task(mod->task);
    return 0;
}
static int module_disk_read(struct blkdev *dev, uint64_t lba, uint32_t count, void *buf) {
    struct jmod_module *mod = (struct jmod_module *)dev->private;
    uint8_t *out = buf;
    for (uint32_t i = 0; i < count; i++) {
        struct jmod_request *request = kmalloc(sizeof(*request));
        if (!request) return -ENOMEM;
        memset(request, 0, sizeof(*request));
        request->op = JMOD_REQ_DISK_READ;
        request->arg0 = lba + i;
        request->arg1 = dev->sector_size;
        int result = submit_request(mod, request);
        if (result == 0) memcpy(out + (size_t)i * dev->sector_size, request->data,
                                dev->sector_size);
        kfree(request);
        if (result != 0) return result;
    }
    return 0;
}
static int module_disk_write(struct blkdev *dev, uint64_t lba, uint32_t count, const void *buf) {
    struct jmod_module *mod = (struct jmod_module *)dev->private;
    const uint8_t *in = buf;
    for (uint32_t i = 0; i < count; i++) {
        struct jmod_request *request = kmalloc(sizeof(*request));
        if (!request) return -ENOMEM;
        memset(request, 0, sizeof(*request));
        request->op = JMOD_REQ_DISK_WRITE;
        request->arg0 = lba + i;
        request->arg1 = dev->sector_size;
        request->length = dev->sector_size;
        memcpy(request->data, in + (size_t)i * dev->sector_size, dev->sector_size);
        int result = submit_request(mod, request);
        kfree(request);
        if (result != 0) return result;
    }
    return 0;
}

struct jmod_fs_private {
    struct jmod_module *mod;
    char path[JMOD_PATH_MAX];
};
static const struct inode_ops jmod_fs_ops;
static struct inode *jmod_fs_inode(struct jmod_module *mod, const char *path,
                                   uint32_t mode, uint64_t size) {
    struct inode *inode = inode_alloc(mode, &jmod_fs_ops);
    struct jmod_fs_private *priv = kmalloc(sizeof(*priv));
    if (!inode || !priv) {
        kfree(inode);
        kfree(priv);
        return NULL;
    }
    memset(priv, 0, sizeof(*priv));
    priv->mod = mod;
    mod->fs_refs++;
    strncpy(priv->path, path, sizeof(priv->path) - 1);
    inode->private = priv;
    inode->size = size;
    inode->uid = 0;
    inode->gid = 0;
    inode->dev_id = 0x4a4d;
    return inode;
}
static int jmod_fs_read(struct file *f, void *buf, size_t len) {
    struct jmod_fs_private *priv = f->inode->private;
    if (len > JMOD_REQUEST_DATA_MAX) len = JMOD_REQUEST_DATA_MAX;
    struct jmod_request *request = kmalloc(sizeof(*request));
    if (!request) return -ENOMEM;
    memset(request, 0, sizeof(*request));
    request->op = JMOD_REQ_FS_READ;
    request->arg0 = f->offset;
    request->arg1 = len;
    strncpy(request->path, priv->path, sizeof(request->path) - 1);
    int result = submit_request(priv->mod, request);
    if (result > 0) {
        if ((size_t)result > len) result = (int)len;
        memcpy(buf, request->data, (size_t)result);
        f->offset += (uint64_t)result;
    }
    kfree(request);
    return result;
}
static int jmod_fs_readdir(struct file *f, uint64_t index, char *name, uint64_t *ino,
                           uint8_t *type) {
    struct jmod_fs_private *priv = f->inode->private;
    if (index == 0 || index == 1) {
        strcpy(name, index == 0 ? "." : "..");
        *ino = f->inode->ino;
        *type = 4;
        return 0;
    }
    struct jmod_request *request = kmalloc(sizeof(*request));
    if (!request) return -ENOMEM;
    memset(request, 0, sizeof(*request));
    request->op = JMOD_REQ_FS_READDIR;
    request->arg0 = index - 2;
    strncpy(request->path, priv->path, sizeof(request->path) - 1);
    int result = submit_request(priv->mod, request);
    if (result == 0) {
        request->data[255] = 0;
        strncpy(name, (const char *)request->data, 255);
        *ino = request->arg1 ? request->arg1 : index + 1;
        *type = (uint8_t)request->arg0;
    }
    kfree(request);
    return result;
}
static struct inode *jmod_fs_lookup(struct inode *dir, const char *name) {
    struct jmod_fs_private *priv = dir->private;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        inode_get(dir);
        return dir;
    }
    char path[JMOD_PATH_MAX];
    if (strcmp(priv->path, "/") == 0) ksnprintf(path, sizeof(path), "/%s", name);
    else ksnprintf(path, sizeof(path), "%s/%s", priv->path, name);
    struct jmod_request *request = kmalloc(sizeof(*request));
    if (!request) return NULL;
    memset(request, 0, sizeof(*request));
    request->op = JMOD_REQ_FS_LOOKUP;
    strncpy(request->path, path, sizeof(request->path) - 1);
    int result = submit_request(priv->mod, request);
    struct inode *inode = NULL;
    if (result == 0) {
        uint32_t mode = (uint32_t)request->arg0;
        if (!S_ISREG(mode) && !S_ISDIR(mode)) mode = S_IFREG | 0444;
        inode = jmod_fs_inode(priv->mod, path, mode, request->arg1);
    }
    kfree(request);
    return inode;
}
static int jmod_fs_write(struct file *f, const void *buf, size_t len) {
    (void)f;
    (void)buf;
    (void)len;
    return -EROFS;
}
static void jmod_fs_release(struct inode *inode) {
    struct jmod_fs_private *priv = inode->private;
    struct jmod_module *mod = priv ? priv->mod : NULL;
    kfree(priv);
    kfree(inode);
    if (mod && --mod->fs_refs == 0 && mod->dead) kfree(mod);
}
static const struct inode_ops jmod_fs_ops = {
    .read = jmod_fs_read,
    .write = jmod_fs_write,
    .readdir = jmod_fs_readdir,
    .lookup = jmod_fs_lookup,
    .release = jmod_fs_release
};
int jmod_fs_mount(const char *source, const char *target, const char *type) {
    for (struct jmod_module *mod = module_list; mod; mod = mod->next) {
        if (mod->manifest.type != JMOD_TYPE_FILESYSTEM || !mod->interface_ready) continue;
        if (strcmp(mod->reg.name, type) != 0) continue;
        struct jmod_request *request = kmalloc(sizeof(*request));
        if (!request) return -ENOMEM;
        memset(request, 0, sizeof(*request));
        request->op = JMOD_REQ_FS_MOUNT;
        strncpy(request->path, source, sizeof(request->path) - 1);
        int result = submit_request(mod, request);
        kfree(request);
        if (result != 0) return result;
        struct inode *root = jmod_fs_inode(mod, "/", S_IFDIR | 0555, 0);
        if (!root) return -ENOMEM;
        result = vfs_mount(target, root, type, source);
        if (result == 0) {
            mod->fs_root = root;
            if (target[0] == '/') {
                strncpy(mod->fs_target, target, sizeof(mod->fs_target) - 1);
            } else {
                const char *cwd = current_task ? current_task->cwd : "/";
                ksnprintf(mod->fs_target, sizeof(mod->fs_target), "%s/%s", cwd, target);
            }
        } else {
            inode_put(root);
        }
        return result;
    }
    return -ENODEV;
}
int jmod_display_present(uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                         const void *pixels, uint32_t pitch) {
    for (struct jmod_module *mod = module_list; mod; mod = mod->next) {
        if (mod->manifest.type != JMOD_TYPE_DISPLAY || !mod->interface_ready) continue;
        uint32_t rows = height;
        uint32_t row_bytes = width * 4;
        if (row_bytes > JMOD_REQUEST_DATA_MAX) return -EINVAL;
        if (rows > JMOD_REQUEST_DATA_MAX / (row_bytes ? row_bytes : 1))
            rows = JMOD_REQUEST_DATA_MAX / (row_bytes ? row_bytes : 1);
        for (uint32_t row = 0; row < height; row += rows) {
            uint32_t chunk = height - row < rows ? height - row : rows;
            struct jmod_request *request = kmalloc(sizeof(*request));
            if (!request) return -ENOMEM;
            memset(request, 0, sizeof(*request));
            request->op = JMOD_REQ_DISPLAY_PRESENT;
            request->arg0 = ((uint64_t)x << 32) | (y + row);
            request->arg1 = ((uint64_t)width << 32) | chunk;
            request->length = row_bytes * chunk;
            for (uint32_t i = 0; i < chunk; i++)
                memcpy(request->data + i * row_bytes,
                       (const uint8_t *)pixels + (size_t)(row + i) * pitch, row_bytes);
            int result = submit_request(mod, request);
            kfree(request);
            if (result != 0) return result;
        }
        return 0;
    }
    return -ENODEV;
}
static struct jmod_module *find_custom(const char *name) {
    for (struct jmod_module *mod = module_list; mod; mod = mod->next) {
        if (mod->manifest.type == JMOD_TYPE_CUSTOM && mod->interface_ready &&
            strcmp(mod->reg.name, name) == 0) return mod;
    }
    return NULL;
}
int jmod_custom_exists(const char *name) {
    return find_custom(name) != NULL;
}
int jmod_custom_list(int index, char *name, size_t size) {
    int current = 0;
    for (struct jmod_module *mod = module_list; mod; mod = mod->next) {
        if (mod->manifest.type != JMOD_TYPE_CUSTOM || !mod->interface_ready) continue;
        if (current == index) {
            strncpy(name, mod->reg.name, size - 1);
            name[size - 1] = 0;
            return 0;
        }
        current++;
    }
    return -1;
}
int jmod_custom_read(const char *name, void *buf, size_t len, int nonblock) {
    struct jmod_module *mod = find_custom(name);
    if (!mod) return -ENODEV;
    uint64_t deadline = tick_count + 10000;
    while (mod->custom_head == mod->custom_tail) {
        if (nonblock) return -EAGAIN;
        if (mod->state != JMOD_STATE_RUNNING) return -ENODEV;
        mod->custom_waiter = current_task;
        int result = block_until(deadline);
        mod->custom_waiter = NULL;
        if (result != 0) return result == -EAGAIN ? -ETIMEDOUT : result;
    }
    uint8_t *out = buf;
    size_t done = 0;
    while (done < len && mod->custom_head != mod->custom_tail) {
        out[done++] = mod->custom_ring[mod->custom_tail];
        mod->custom_tail = (mod->custom_tail + 1) % JMOD_CUSTOM_RING_SIZE;
    }
    return (int)done;
}
int jmod_custom_write(const char *name, const void *buf, size_t len) {
    struct jmod_module *mod = find_custom(name);
    if (!mod) return -ENODEV;
    if (len > JMOD_REQUEST_DATA_MAX) len = JMOD_REQUEST_DATA_MAX;
    struct jmod_request *request = kmalloc(sizeof(*request));
    if (!request) return -ENOMEM;
    memset(request, 0, sizeof(*request));
    request->op = JMOD_REQ_CUSTOM_WRITE;
    request->length = (uint32_t)len;
    memcpy(request->data, buf, len);
    int result = submit_request(mod, request);
    kfree(request);
    return result < 0 ? result : (int)len;
}
int jmod_custom_poll(const char *name, int events) {
    struct jmod_module *mod = find_custom(name);
    if (!mod) return 0x008;
    int result = 0;
    if ((events & 0x001) && mod->custom_head != mod->custom_tail) result |= 0x001;
    if (events & 0x004) result |= 0x004;
    return result;
}
static uint64_t irq_masked_at[16];
void jmod_irq_notify(uint8_t irq) {
    int claimed = 0;
    for (struct jmod_module *mod = module_list; mod; mod = mod->next) {
        if (mod->has_pci && mod->irq == irq && (mod->manifest.caps & JMOD_CAP_IRQ)) {
            mod->irq_count++;
            claimed = 1;
            wake_task(mod->irq_waiter);
        }
    }
    if (claimed && irq < 16) {
        pic_mask(irq);
        irq_masked_at[irq] = tick_count;
    }
}
void jmod_irq_tick(void) {
    for (int irq = 0; irq < 16; irq++) {
        if (irq_masked_at[irq] && tick_count - irq_masked_at[irq] >= 2) {
            irq_masked_at[irq] = 0;
            pic_unmask((uint8_t)irq);
        }
    }
}
static void module_cleanup(struct jmod_module *mod) {
    struct jmod_module **link = &module_list;
    while (*link && *link != mod) link = &(*link)->next;
    if (*link) *link = mod->next;
    if (ps2_keyboard_owner == mod) {
        ps2_keyboard_owner = NULL;
        keyboard_set_module_owned(0);
        kprintf("jmod: PS/2 keyboard returned to the built-in driver\n");
    }
    if (active_net_module == mod) {
        net_device_unregister(module_net_transmit);
        active_net_module = NULL;
    }
    if (mod->blk) {
        blkdev_unregister(mod->blk);
        kfree(mod->blk);
    }
    while (mod->tx_head) {
        struct jmod_frame *frame = mod->tx_head;
        mod->tx_head = frame->next;
        kfree(frame);
    }
    struct jmod_pending *pending = mod->pending_head;
    while (pending) {
        struct jmod_pending *next = pending->next;
        if (pending->waiter) wake_task(pending->waiter);
        if (pending->abandoned) kfree(pending);
        pending = next;
    }
    if (mod->task && mod->task->as && mod->task->as != &kernel_as) {
        for (struct jmod_dma_block *block = mod->dma_blocks; block; block = block->next) {
            for (size_t i = 0; i < block->pages; i++)
                vmm_unmap_no_free(mod->task->as, block->user + i * PAGE_SIZE);
        }
        for (struct jmod_mmio_block *block = mod->mmio_blocks; block; block = block->next) {
            for (size_t i = 0; i < block->pages; i++)
                vmm_unmap_no_free(mod->task->as, block->user + i * PAGE_SIZE);
        }
    }
    while (mod->dma_blocks) {
        struct jmod_dma_block *block = mod->dma_blocks;
        mod->dma_blocks = block->next;
        for (size_t i = 0; i < block->pages; i++) pmm_free_page(block->phys + i * PAGE_SIZE);
        kfree(block);
    }
    while (mod->mmio_blocks) {
        struct jmod_mmio_block *block = mod->mmio_blocks;
        mod->mmio_blocks = block->next;
        kfree(block);
    }
    if (mod->fs_root) {
        vfs_umount(mod->fs_target);
        mod->fs_root = NULL;
    }
    mod->interface_ready = 0;
    mod->state = JMOD_STATE_UNLOADING;
    mod->dead = 1;
    kprintf("jmod: %s unloaded\n", mod->manifest.name);
    if (mod->fs_refs == 0) kfree(mod);
}
void jmod_task_exit(struct task *task) {
    if (!task || !task->jmod) return;
    struct jmod_module *mod = (struct jmod_module *)task->jmod;
    task->jmod = NULL;
    if (mod->task == task) {
        mod->task = task;
        module_cleanup(mod);
    }
}
static void fill_info(struct jmod_module *mod, struct jmod_info *info) {
    memset(info, 0, sizeof(*info));
    info->module_id = mod->id;
    info->type = mod->manifest.type;
    info->state = mod->state;
    info->caps = mod->manifest.caps;
    info->pid = mod->pid;
    info->dep_count = mod->manifest.dep_count;
    info->dep_any_count = mod->manifest.dep_any_count;
    info->has_pci = mod->has_pci;
    info->pci_vendor = mod->pci_vendor;
    info->pci_device = mod->pci_device;
    info->pci_bus = mod->bus;
    info->pci_slot = mod->slot;
    info->pci_func = mod->func;
    info->irq = mod->irq;
    info->interface_ready = mod->interface_ready;
    strncpy(info->name, mod->manifest.name, sizeof(info->name) - 1);
    strncpy(info->version, mod->manifest.version, sizeof(info->version) - 1);
    strncpy(info->description, mod->manifest.description, sizeof(info->description) - 1);
    strncpy(info->interface_name, mod->reg.name, sizeof(info->interface_name) - 1);
    for (uint32_t i = 0; i < mod->manifest.dep_count && i < JMOD_MAX_DEPS; i++)
        strncpy(info->depends[i], mod->manifest.depends[i], JMOD_NAME_MAX - 1);
    for (uint32_t i = 0; i < mod->manifest.dep_any_count && i < JMOD_MAX_DEPS; i++)
        strncpy(info->depends_any[i], mod->manifest.depends_any[i], JMOD_NAME_MAX - 1);
}
void jmod_format_proc(char *buf, size_t size) {
    size_t used = 0;
    if (size) buf[0] = 0;
    for (struct jmod_module *mod = module_list; mod; mod = mod->next) {
        int written = ksnprintf(buf + used, size - used,
                                "%s %s %s pid=%d state=%u interface=%s pci=%04x:%04x\n",
                                mod->manifest.name, mod->manifest.version,
                                type_names[mod->manifest.type], mod->pid, mod->state,
                                mod->interface_ready ? mod->reg.name : "-",
                                mod->pci_vendor, mod->pci_device);
        if (written < 0 || (size_t)written >= size - used) break;
        used += (size_t)written;
    }
}

static int64_t sys_jmod_load(regs_t *regs) {
    if (current_task->euid != 0) return -EPERM;
    struct jmod_manifest manifest;
    if (copy_from_user(&manifest, (void *)regs->rdi, sizeof(manifest)) != 0) return -EFAULT;
    manifest.name[JMOD_NAME_MAX - 1] = 0;
    manifest.version[JMOD_VERSION_MAX - 1] = 0;
    manifest.description[JMOD_DESC_MAX - 1] = 0;
    if (manifest.abi_version != JMOD_ABI_VERSION) return -EINVAL;
    if (manifest.type < JMOD_TYPE_NETWORK || manifest.type > JMOD_TYPE_CUSTOM) return -EINVAL;
    if (!valid_module_name(manifest.name)) return -EINVAL;
    if (manifest.caps & ~allowed_caps(manifest.type)) return -EPERM;
    if (manifest.dep_count > JMOD_MAX_DEPS || manifest.dep_any_count > JMOD_MAX_DEPS ||
        manifest.pci_id_count > JMOD_MAX_PCI_IDS)
        return -EINVAL;
    if (manifest.io_port_count > 4096) return -EINVAL;
    if (find_module(manifest.name)) return -EEXIST;
    int module_count = 0;
    for (struct jmod_module *mod = module_list; mod; mod = mod->next) module_count++;
    if (module_count >= JMOD_MAX_MODULES) return -ENOSPC;
    for (uint32_t i = 0; i < manifest.dep_count; i++) {
        manifest.depends[i][JMOD_NAME_MAX - 1] = 0;
        if (strcmp(manifest.depends[i], manifest.name) == 0) return -EINVAL;
        struct jmod_module *dep = find_module(manifest.depends[i]);
        if (!dep || dep->state != JMOD_STATE_RUNNING) return -ENOENT;
    }
    if (manifest.dep_any_count > 0) {
        int satisfied = 0;
        for (uint32_t i = 0; i < manifest.dep_any_count; i++) {
            manifest.depends_any[i][JMOD_NAME_MAX - 1] = 0;
            if (!valid_module_name(manifest.depends_any[i])) return -EINVAL;
            if (strcmp(manifest.depends_any[i], manifest.name) == 0) return -EINVAL;
            struct jmod_module *dep = find_module(manifest.depends_any[i]);
            if (dep && dep->state == JMOD_STATE_RUNNING) satisfied = 1;
        }
        if (!satisfied) return -ENOENT;
    }
    struct jmod_module *mod = kmalloc(sizeof(*mod));
    if (!mod) return -ENOMEM;
    memset(mod, 0, sizeof(*mod));
    mod->manifest = manifest;
    mod->id = next_module_id++;
    random_bytes(&mod->token, sizeof(mod->token));
    if (!mod->token) mod->token = tick_count + mod->id;
    mod->state = JMOD_STATE_LOADING;
    mod->load_deadline = tick_count + JMOD_LOAD_TIMEOUT_MS;
    int result = claim_pci(mod);
    if (result != 0) {
        kfree(mod);
        return result;
    }
    mod->next = module_list;
    module_list = mod;
    struct jmod_load_result load_result;
    load_result.module_id = mod->id;
    load_result.reserved = 0;
    load_result.token = mod->token;
    if (copy_to_user((void *)regs->rsi, &load_result, sizeof(load_result)) != 0) {
        module_cleanup(mod);
        return -EFAULT;
    }
    kprintf("jmod: loading %s %s type=%s\n", mod->manifest.name, mod->manifest.version,
            type_names[mod->manifest.type]);
    return 0;
}
static int64_t sys_jmod_attach(regs_t *regs) {
    if (current_task->euid != 0) return -EPERM;
    struct jmod_module *mod = find_module_id((uint32_t)regs->rdi);
    if (!mod) return -ENOENT;
    if (mod->token != regs->rsi || mod->state != JMOD_STATE_LOADING || mod->task)
        return -EPERM;
    if (current_task->jmod) return -EBUSY;
    mod->task = current_task;
    mod->pid = current_task->pid;
    current_task->jmod = mod;
    return 0;
}
static int64_t sys_jmod_unload(regs_t *regs) {
    if (current_task->euid != 0) return -EPERM;
    char name[JMOD_NAME_MAX];
    if (strncpy_from_user(name, (const char *)regs->rdi, sizeof(name)) < 0) return -EFAULT;
    struct jmod_module *mod = find_module(name);
    if (!mod) return -ENOENT;
    for (struct jmod_module *other = module_list; other; other = other->next) {
        if (other == mod) continue;
        for (uint32_t i = 0; i < other->manifest.dep_count; i++) {
            if (strcmp(other->manifest.depends[i], name) == 0) return -EBUSY;
        }
        for (uint32_t i = 0; i < other->manifest.dep_any_count; i++) {
            if (strcmp(other->manifest.depends_any[i], name) != 0) continue;
            int alternatives = 0;
            for (uint32_t j = 0; j < other->manifest.dep_any_count; j++) {
                if (strcmp(other->manifest.depends_any[j], name) == 0) continue;
                struct jmod_module *alt = find_module(other->manifest.depends_any[j]);
                if (alt && alt->state == JMOD_STATE_RUNNING) alternatives++;
            }
            if (alternatives == 0) return -EBUSY;
        }
    }
    if (mod->state == JMOD_STATE_LOADING && !mod->task) {
        module_cleanup(mod);
        return 0;
    }
    mod->state = JMOD_STATE_UNLOADING;
    wake_task(mod->task);
    if (mod->task) signal_send(mod->task, SIGTERM);
    return 0;
}
static int64_t sys_jmod_list(regs_t *regs) {
    struct jmod_info *infos = (void *)regs->rdi;
    int capacity = (int)regs->rsi;
    int count = 0;
    for (struct jmod_module *mod = module_list; mod; mod = mod->next) {
        if (infos && count < capacity) {
            struct jmod_info info;
            fill_info(mod, &info);
            if (copy_to_user(&infos[count], &info, sizeof(info)) != 0) return -EFAULT;
        }
        count++;
    }
    return count;
}
static int64_t sys_jmod_info(regs_t *regs) {
    char name[JMOD_NAME_MAX];
    if (strncpy_from_user(name, (const char *)regs->rdi, sizeof(name)) < 0) return -EFAULT;
    struct jmod_module *mod = find_module(name);
    if (!mod) return -ENOENT;
    struct jmod_info info;
    fill_info(mod, &info);
    return copy_to_user((void *)regs->rsi, &info, sizeof(info)) == 0 ? 0 : -EFAULT;
}
static int require_cap(struct jmod_module **out, uint32_t cap) {
    struct jmod_module *mod = current_module();
    if (!mod) return -EPERM;
    if (!(mod->manifest.caps & cap)) return -EPERM;
    *out = mod;
    return 0;
}
static int64_t sys_jmod_pci_config(regs_t *regs) {
    struct jmod_module *mod = NULL;
    int result = require_cap(&mod, JMOD_CAP_PCI_CONFIG);
    if (result != 0) return result;
    if (!mod->has_pci) return -ENODEV;
    int write = (int)regs->rdi;
    uint32_t offset = (uint32_t)regs->rsi;
    uint32_t size = (uint32_t)regs->rdx;
    if (offset >= 256 || (size != 1 && size != 2 && size != 4)) return -EINVAL;
    if (offset + size > 256) return -EINVAL;
    uint32_t aligned = offset & ~3U;
    uint32_t shift = (offset & 3U) * 8;
    uint32_t mask = size == 4 ? 0xffffffffU : ((1U << (size * 8)) - 1U);
    if (write) {
        uint32_t value = 0;
        if (copy_from_user(&value, (void *)regs->r10, sizeof(value)) != 0) return -EFAULT;
        uint32_t current = pci_read32(mod->bus, mod->slot, mod->func, (uint8_t)aligned);
        uint32_t next = (current & ~(mask << shift)) | ((value & mask) << shift);
        if (aligned == 0x04) {
            uint32_t allowed = 0x0007U;
            next = (current & ~allowed) | (next & allowed);
        }
        uint32_t address = 0x80000000U | ((uint32_t)mod->bus << 16) |
                           ((uint32_t)mod->slot << 11) | ((uint32_t)mod->func << 8) |
                           aligned;
        outl(0xcf8, address);
        if (size == 1) outb((uint16_t)(0xcfc + (offset & 3U)), (uint8_t)(next >> shift));
        else if (size == 2) outw((uint16_t)(0xcfc + (offset & 3U)), (uint16_t)(next >> shift));
        else outl(0xcfc, next);
        if (aligned == 0x10 || aligned == 0x14 || aligned == 0x18 || aligned == 0x1c ||
            aligned == 0x20 || aligned == 0x24) probe_bars(mod);
        return 0;
    }
    uint32_t value = (pci_read32(mod->bus, mod->slot, mod->func, (uint8_t)aligned) >> shift) & mask;
    return copy_to_user((void *)regs->r10, &value, sizeof(value)) == 0 ? 0 : -EFAULT;
}
static int64_t sys_jmod_pci_scan(regs_t *regs) {
    struct jmod_module *mod = NULL;
    int result = require_cap(&mod, JMOD_CAP_PCI_SCAN);
    if (result != 0) return result;
    struct jmod_pci_device *out = (void *)regs->rdi;
    int capacity = (int)regs->rsi;
    int count = 0;
    for (int bus = 0; bus < 256; bus++) {
        for (int slot = 0; slot < 32; slot++) {
            for (int func = 0; func < 8; func++) {
                uint32_t id = pci_read32((uint8_t)bus, (uint8_t)slot, (uint8_t)func, 0);
                if ((id & 0xffff) == 0xffff) {
                    if (func == 0) break;
                    continue;
                }
                if (out && count < capacity) {
                    struct jmod_module probe;
                    memset(&probe, 0, sizeof(probe));
                    probe.bus = (uint8_t)bus;
                    probe.slot = (uint8_t)slot;
                    probe.func = (uint8_t)func;
                    probe_bars(&probe);
                    struct jmod_pci_device device;
                    memset(&device, 0, sizeof(device));
                    device.vendor = (uint16_t)(id & 0xffff);
                    device.device = (uint16_t)(id >> 16);
                    device.bus = (uint8_t)bus;
                    device.slot = (uint8_t)slot;
                    device.func = (uint8_t)func;
                    device.irq = (uint8_t)(pci_read32((uint8_t)bus, (uint8_t)slot,
                                                      (uint8_t)func, 0x3c) & 0xff);
                    device.class_code = pci_read32((uint8_t)bus, (uint8_t)slot,
                                                   (uint8_t)func, 8) >> 8;
                    memcpy(device.bars, probe.bars, sizeof(device.bars));
                    memcpy(device.bar_sizes, probe.bar_sizes, sizeof(device.bar_sizes));
                    if (copy_to_user(&out[count], &device, sizeof(device)) != 0)
                        return -EFAULT;
                }
                count++;
            }
        }
    }
    return count;
}
static int64_t sys_jmod_mmio_map(regs_t *regs) {
    struct jmod_module *mod = NULL;
    int result = require_cap(&mod, JMOD_CAP_MMIO);
    if (result != 0) return result;
    if (!mod->has_pci) return -ENODEV;
    uint32_t bar = (uint32_t)regs->rdi;
    uint64_t offset = regs->rsi;
    uint64_t length = regs->rdx;
    if (bar >= 6 || mod->bar_is_io[bar] || !mod->bars[bar]) return -EINVAL;
    uint64_t bar_base = mod->bars[bar] & ~0xfU;
    if ((mod->bars[bar] & 0x6U) == 0x4U && bar < 5)
        bar_base |= (uint64_t)mod->bars[bar + 1] << 32;
    if (bar_base >= 0x100000000ULL) return -EINVAL;
    if (offset + length > mod->bar_sizes[bar] || length == 0 || length > 16U * 1024U * 1024U)
        return -EINVAL;
    uint64_t phys = bar_base + offset;
    uint64_t phys_page = phys & PAGE_MASK;
    size_t pages = (size_t)(((phys & (PAGE_SIZE - 1)) + length + PAGE_SIZE - 1) / PAGE_SIZE);
    struct address_space *as = current_task->as;
    uint64_t user = as->mmap_next;
    as->mmap_next += pages * PAGE_SIZE;
    for (size_t i = 0; i < pages; i++) {
        if (vmm_map(as, user + i * PAGE_SIZE, phys_page + i * PAGE_SIZE,
                    VMM_PRESENT | VMM_WRITE | VMM_USER | VMM_NX | 0x10ULL) != 0) {
            for (size_t j = 0; j < i; j++) vmm_unmap_no_free(as, user + j * PAGE_SIZE);
            return -ENOMEM;
        }
    }
    struct jmod_mmio_block *block = kmalloc(sizeof(*block));
    if (!block) return -ENOMEM;
    block->user = user;
    block->pages = pages;
    block->next = mod->mmio_blocks;
    mod->mmio_blocks = block;
    return (int64_t)(user + (phys & (PAGE_SIZE - 1)));
}
static int port_allowed(struct jmod_module *mod, uint32_t port, uint32_t size) {
    if (mod->manifest.io_port_count &&
        port >= mod->manifest.io_port_base &&
        port + size <= mod->manifest.io_port_base + mod->manifest.io_port_count) return 1;
    if (!mod->has_pci) return 0;
    for (int bar = 0; bar < 6; bar++) {
        if (!mod->bar_is_io[bar] || !mod->bars[bar]) continue;
        uint32_t base = mod->bars[bar] & ~3U;
        if (port >= base && port + size <= base + mod->bar_sizes[bar]) return 1;
    }
    return 0;
}
static int64_t sys_jmod_port_io(regs_t *regs) {
    struct jmod_module *mod = NULL;
    int result = require_cap(&mod, JMOD_CAP_PORTIO);
    if (result != 0) return result;
    int write = (int)regs->rdi;
    uint32_t port = (uint32_t)regs->rsi;
    uint32_t size = (uint32_t)regs->rdx;
    if (size != 1 && size != 2 && size != 4) return -EINVAL;
    if (!port_allowed(mod, port, size)) return -EPERM;
    if (write) {
        uint32_t value = (uint32_t)regs->r10;
        if (size == 1) outb((uint16_t)port, (uint8_t)value);
        else if (size == 2) outw((uint16_t)port, (uint16_t)value);
        else outl((uint16_t)port, value);
        return 0;
    }
    uint32_t value = size == 1 ? inb((uint16_t)port) :
                     size == 2 ? inw((uint16_t)port) : inl((uint16_t)port);
    return copy_to_user((void *)regs->r10, &value, sizeof(value)) == 0 ? 0 : -EFAULT;
}
static int64_t sys_jmod_dma_alloc(regs_t *regs) {
    struct jmod_module *mod = NULL;
    int result = require_cap(&mod, JMOD_CAP_DMA);
    if (result != 0) return result;
    uint64_t size = regs->rdi;
    if (size == 0 || size > JMOD_DMA_MAX_BYTES) return -EINVAL;
    if (mod->dma_bytes + size > JMOD_DMA_MAX_BYTES) return -ENOSPC;
    size_t pages = (size_t)((size + PAGE_SIZE - 1) / PAGE_SIZE);
    uint64_t phys = pmm_alloc_contiguous(pages);
    if (!phys) return -ENOMEM;
    struct address_space *as = current_task->as;
    uint64_t user = as->mmap_next;
    as->mmap_next += pages * PAGE_SIZE;
    for (size_t i = 0; i < pages; i++) {
        if (vmm_map(as, user + i * PAGE_SIZE, phys + i * PAGE_SIZE,
                    VMM_PRESENT | VMM_WRITE | VMM_USER | VMM_NX) != 0) {
            for (size_t j = 0; j < i; j++) vmm_unmap_no_free(as, user + j * PAGE_SIZE);
            for (size_t j = 0; j < pages; j++) pmm_free_page(phys + j * PAGE_SIZE);
            return -ENOMEM;
        }
    }
    struct jmod_dma_block *block = kmalloc(sizeof(*block));
    if (!block) return -ENOMEM;
    block->phys = phys;
    block->user = user;
    block->pages = pages;
    block->next = mod->dma_blocks;
    mod->dma_blocks = block;
    mod->dma_bytes += pages * PAGE_SIZE;
    struct jmod_dma_result dma;
    dma.user_addr = user;
    dma.phys_addr = phys;
    dma.size = pages * PAGE_SIZE;
    if (copy_to_user((void *)regs->rsi, &dma, sizeof(dma)) != 0) return -EFAULT;
    return 0;
}
static int64_t sys_jmod_dma_free(regs_t *regs) {
    struct jmod_module *mod = current_module();
    if (!mod) return -EPERM;
    uint64_t user = regs->rdi;
    struct jmod_dma_block **link = &mod->dma_blocks;
    while (*link && (*link)->user != user) link = &(*link)->next;
    if (!*link) return -EINVAL;
    struct jmod_dma_block *block = *link;
    *link = block->next;
    for (size_t i = 0; i < block->pages; i++) {
        vmm_unmap_no_free(current_task->as, block->user + i * PAGE_SIZE);
        pmm_free_page(block->phys + i * PAGE_SIZE);
    }
    mod->dma_bytes -= block->pages * PAGE_SIZE;
    kfree(block);
    return 0;
}
static int64_t sys_jmod_irq_wait(regs_t *regs) {
    struct jmod_module *mod = NULL;
    int result = require_cap(&mod, JMOD_CAP_IRQ);
    if (result != 0) return result;
    int timeout_ms = (int)regs->rdi;
    uint64_t deadline = timeout_ms < 0 ? 0 : tick_count + (uint64_t)timeout_ms;
    if (mod->has_pci && mod->irq < 16) {
        irq_masked_at[mod->irq] = 0;
        pic_unmask(mod->irq);
    }
    while (mod->irq_count == mod->irq_seen) {
        if (mod->state != JMOD_STATE_RUNNING) return -ENODEV;
        if (timeout_ms == 0) return -EAGAIN;
        mod->irq_waiter = current_task;
        result = block_until(deadline);
        mod->irq_waiter = NULL;
        if (result != 0) return result;
    }
    uint64_t count = mod->irq_count - mod->irq_seen;
    mod->irq_seen = mod->irq_count;
    return (int64_t)count;
}
static int64_t sys_jmod_register(regs_t *regs) {
    struct jmod_module *mod = current_module();
    if (!mod) return -EPERM;
    struct jmod_register reg;
    if (copy_from_user(&reg, (void *)regs->rdi, sizeof(reg)) != 0) return -EFAULT;
    reg.name[JMOD_NAME_MAX - 1] = 0;
    if (reg.type != mod->manifest.type) return -EINVAL;
    if (!valid_module_name(reg.name)) return -EINVAL;
    if (mod->interface_ready) return -EBUSY;
    uint32_t needed = 0;
    switch (reg.type) {
    case JMOD_TYPE_NETWORK: needed = JMOD_CAP_NET_RAW; break;
    case JMOD_TYPE_DISK: needed = JMOD_CAP_BLKDEV; break;
    case JMOD_TYPE_FILESYSTEM: needed = JMOD_CAP_MOUNT; break;
    case JMOD_TYPE_DISPLAY: needed = JMOD_CAP_DISPLAY_PRESENT; break;
    case JMOD_TYPE_KEYBOARD: needed = JMOD_CAP_INPUT_INJECT; break;
    case JMOD_TYPE_PCI: needed = JMOD_CAP_PCI_SCAN; break;
    case JMOD_TYPE_CUSTOM: needed = JMOD_CAP_CHARDEV; break;
    default: return -EINVAL;
    }
    if (!(mod->manifest.caps & needed)) return -EPERM;
    mod->reg = reg;
    if (reg.type == JMOD_TYPE_NETWORK) {
        if (reg.mtu == 0 || reg.mtu > 1500) return -EINVAL;
        if (!net_device_present()) {
            active_net_module = mod;
            mod->net_active = 1;
            strncpy(mod->reg.name, "eth0", sizeof(mod->reg.name) - 1);
            net_device_register(reg.mac, module_net_transmit);
            net_device_set_link(1);
        }
    } else if (reg.type == JMOD_TYPE_DISK) {
        if (reg.sectors == 0 || (reg.sector_size != 512 && reg.sector_size != 2048 &&
                                 reg.sector_size != 4096)) return -EINVAL;
        if (blkdev_find(reg.name)) return -EEXIST;
        struct blkdev *blk = kmalloc(sizeof(*blk));
        if (!blk) return -ENOMEM;
        memset(blk, 0, sizeof(*blk));
        strncpy(blk->name, reg.name, sizeof(blk->name) - 1);
        blk->sectors = reg.sectors;
        blk->sector_size = reg.sector_size;
        blk->read_sectors = module_disk_read;
        blk->write_sectors = module_disk_write;
        blk->private = mod;
        mod->blk = blk;
        blkdev_register(blk);
    } else if (reg.type == JMOD_TYPE_CUSTOM) {
        if (find_custom(reg.name)) return -EEXIST;
    }
    if (reg.type == JMOD_TYPE_KEYBOARD && mod->manifest.io_port_count &&
        mod->manifest.io_port_base <= 0x60 &&
        mod->manifest.io_port_base + mod->manifest.io_port_count >= 0x65) {
        if (ps2_keyboard_owner && ps2_keyboard_owner != mod) return -EBUSY;
        if (keyboard_module_owned() && ps2_keyboard_owner != mod)
            return -EBUSY;
        ps2_keyboard_owner = mod;
        keyboard_set_module_owned(1);
        kprintf("jmod: %s owns the PS/2 keyboard, built-in driver suspended\n",
                mod->manifest.name);
    }
    mod->interface_ready = 1;
    mod->state = JMOD_STATE_RUNNING;
    kprintf("jmod: %s registered %s interface %s%s\n", mod->manifest.name,
            type_names[reg.type], reg.name, mod->net_active ? " as eth0" : "");
    return 0;
}
static int64_t sys_jmod_ready(regs_t *regs) {
    (void)regs;
    struct jmod_module *mod = current_module();
    if (!mod) return -EPERM;
    if (!mod->interface_ready) return -EINVAL;
    mod->state = JMOD_STATE_RUNNING;
    return 0;
}
static int64_t sys_jmod_net_get_tx(regs_t *regs) {
    struct jmod_module *mod = NULL;
    int result = require_cap(&mod, JMOD_CAP_NET_RAW);
    if (result != 0) return result;
    int timeout_ms = (int)regs->rdx;
    uint64_t deadline = timeout_ms < 0 ? 0 : tick_count + (uint64_t)timeout_ms;
    while (!mod->tx_head) {
        if (mod->state != JMOD_STATE_RUNNING) return -ENODEV;
        if (timeout_ms == 0) return -EAGAIN;
        mod->tx_waiter = current_task;
        result = block_until(deadline);
        mod->tx_waiter = NULL;
        if (result != 0) return result;
    }
    struct jmod_frame *frame = mod->tx_head;
    if (regs->rsi < frame->length) return -EMSGSIZE;
    mod->tx_head = frame->next;
    if (!mod->tx_head) mod->tx_tail = NULL;
    mod->tx_count--;
    result = copy_to_user((void *)regs->rdi, frame->data, frame->length) == 0 ?
             (int)frame->length : -EFAULT;
    kfree(frame);
    return result;
}
static int64_t sys_jmod_net_put_rx(regs_t *regs) {
    struct jmod_module *mod = NULL;
    int result = require_cap(&mod, JMOD_CAP_NET_RAW);
    if (result != 0) return result;
    if (regs->rsi < 14 || regs->rsi > 1518) return -EINVAL;
    uint8_t frame[1518];
    if (copy_from_user(frame, (void *)regs->rdi, regs->rsi) != 0) return -EFAULT;
    if (mod->net_active) net_input_frame(frame, regs->rsi);
    return (int64_t)regs->rsi;
}
static int64_t sys_jmod_net_link(regs_t *regs) {
    struct jmod_module *mod = NULL;
    int result = require_cap(&mod, JMOD_CAP_NET_RAW);
    if (result != 0) return result;
    if (mod->net_active) net_device_set_link((int)regs->rdi);
    return 0;
}
static int64_t sys_jmod_request_get(regs_t *regs) {
    struct jmod_module *mod = current_module();
    if (!mod) return -EPERM;
    int timeout_ms = (int)regs->rsi;
    uint64_t deadline = timeout_ms < 0 ? 0 : tick_count + (uint64_t)timeout_ms;
    for (;;) {
        for (struct jmod_pending *pending = mod->pending_head; pending;
             pending = pending->next) {
            if (!pending->taken && !pending->done && !pending->abandoned) {
                pending->taken = 1;
                if (copy_to_user((void *)regs->rdi, pending->request,
                                 sizeof(*pending->request)) != 0) {
                    pending->taken = 0;
                    return -EFAULT;
                }
                return 0;
            }
        }
        if (mod->state != JMOD_STATE_RUNNING) return -ENODEV;
        if (timeout_ms == 0) return -EAGAIN;
        int result = block_until(deadline);
        if (result != 0) return result;
    }
}
static int64_t sys_jmod_request_complete(regs_t *regs) {
    struct jmod_module *mod = current_module();
    if (!mod) return -EPERM;
    struct jmod_request *completed = kmalloc(sizeof(*completed));
    if (!completed) return -ENOMEM;
    if (copy_from_user(completed, (void *)regs->rdi, sizeof(*completed)) != 0) {
        kfree(completed);
        return -EFAULT;
    }
    int result = -ENOENT;
    struct jmod_pending **link = &mod->pending_head;
    while (*link) {
        struct jmod_pending *pending = *link;
        if (pending->request->id == completed->id && pending->taken) {
            *link = pending->next;
            if (mod->pending_tail == pending) {
                mod->pending_tail = NULL;
                for (struct jmod_pending *p = mod->pending_head; p; p = p->next)
                    mod->pending_tail = p;
            }
            if (pending->abandoned) {
                kfree(pending->request);
                kfree(pending);
            } else {
                pending->request->result = completed->result;
                pending->request->arg0 = completed->arg0;
                pending->request->arg1 = completed->arg1;
                pending->request->length = completed->length;
                memcpy(pending->request->data, completed->data, JMOD_REQUEST_DATA_MAX);
                pending->done = 1;
                wake_task(pending->waiter);
            }
            result = 0;
            break;
        }
        link = &pending->next;
    }
    kfree(completed);
    return result;
}
static int64_t sys_jmod_input_inject(regs_t *regs) {
    struct jmod_module *mod = NULL;
    int result = require_cap(&mod, JMOD_CAP_INPUT_INJECT);
    if (result != 0) return result;
    if (regs->rsi > 4096) return -EINVAL;
    uint8_t bytes[4096];
    if (copy_from_user(bytes, (void *)regs->rdi, regs->rsi) != 0) return -EFAULT;
    for (uint64_t i = 0; i < regs->rsi; i++) console_input_byte(bytes[i]);
    return (int64_t)regs->rsi;
}
static int64_t sys_jmod_custom_push(regs_t *regs) {
    struct jmod_module *mod = NULL;
    int result = require_cap(&mod, JMOD_CAP_CHARDEV);
    if (result != 0) return result;
    if (regs->rsi > JMOD_CUSTOM_RING_SIZE - 1) return -EINVAL;
    uint8_t bytes[JMOD_CUSTOM_RING_SIZE];
    if (copy_from_user(bytes, (void *)regs->rdi, regs->rsi) != 0) return -EFAULT;
    size_t done = 0;
    while (done < regs->rsi) {
        size_t next = (mod->custom_head + 1) % JMOD_CUSTOM_RING_SIZE;
        if (next == mod->custom_tail) break;
        mod->custom_ring[mod->custom_head] = bytes[done++];
        mod->custom_head = next;
    }
    wake_task(mod->custom_waiter);
    return (int64_t)done;
}
static int64_t sys_jmod_log(regs_t *regs) {
    struct jmod_module *mod = current_module();
    if (!mod) return -EPERM;
    char message[256];
    if (strncpy_from_user(message, (const char *)regs->rdi, sizeof(message)) < 0)
        return -EFAULT;
    kprintf("jmod: %s: %s\n", mod->manifest.name, message);
    return 0;
}
int64_t jmod_syscall(uint64_t number, regs_t *regs) {
    switch (number) {
    case JMOD_SYS_LOAD: return sys_jmod_load(regs);
    case JMOD_SYS_ATTACH: return sys_jmod_attach(regs);
    case JMOD_SYS_UNLOAD: return sys_jmod_unload(regs);
    case JMOD_SYS_LIST: return sys_jmod_list(regs);
    case JMOD_SYS_INFO: return sys_jmod_info(regs);
    case JMOD_SYS_PCI_CONFIG: return sys_jmod_pci_config(regs);
    case JMOD_SYS_PCI_SCAN: return sys_jmod_pci_scan(regs);
    case JMOD_SYS_MMIO_MAP: return sys_jmod_mmio_map(regs);
    case JMOD_SYS_PORT_IO: return sys_jmod_port_io(regs);
    case JMOD_SYS_DMA_ALLOC: return sys_jmod_dma_alloc(regs);
    case JMOD_SYS_DMA_FREE: return sys_jmod_dma_free(regs);
    case JMOD_SYS_IRQ_WAIT: return sys_jmod_irq_wait(regs);
    case JMOD_SYS_REGISTER: return sys_jmod_register(regs);
    case JMOD_SYS_NET_GET_TX: return sys_jmod_net_get_tx(regs);
    case JMOD_SYS_NET_PUT_RX: return sys_jmod_net_put_rx(regs);
    case JMOD_SYS_NET_LINK: return sys_jmod_net_link(regs);
    case JMOD_SYS_REQUEST_GET: return sys_jmod_request_get(regs);
    case JMOD_SYS_REQUEST_COMPLETE: return sys_jmod_request_complete(regs);
    case JMOD_SYS_INPUT_INJECT: return sys_jmod_input_inject(regs);
    case JMOD_SYS_CUSTOM_PUSH: return sys_jmod_custom_push(regs);
    case JMOD_SYS_LOG: return sys_jmod_log(regs);
    case JMOD_SYS_READY: return sys_jmod_ready(regs);
    default: return -ENOSYS;
    }
}
