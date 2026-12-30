#include "kernel.h"

enum dev_kind { DEV_ROOT, DEV_TTY, DEV_NULL, DEV_ZERO, DEV_RANDOM, DEV_KBD, DEV_SERIAL, DEV_BLOCK, DEV_MOUSE, DEV_FB, DEV_GPU, DEV_CUSTOM };
struct dev_private {
    int kind;
    struct blkdev *blk;
    uint64_t partition_offset;
    uint64_t partition_size;
    char custom_name[32];
};
static const struct inode_ops devfs_ops;
static struct inode *dev_inode_part(uint32_t mode, int kind, struct blkdev *blk,
                                    uint64_t partition_offset, uint64_t partition_size) {
    struct inode *inode = inode_alloc(mode, &devfs_ops);
    struct dev_private *priv = kmalloc(sizeof(*priv));
    memset(priv, 0, sizeof(*priv));
    priv->kind = kind;
    priv->blk = blk;
    priv->partition_offset = partition_offset;
    priv->partition_size = partition_size;
    inode->private = priv;
    inode->persistent = 1;
    inode->dev_id = 3;
    inode->ino = 200000 + (uint64_t)kind * 100 + (blk ? (uint64_t)(blk->name[2] - 'a') : 0);
    inode->uid = 0;
    inode->gid = kind == DEV_MOUSE || kind == DEV_FB || kind == DEV_GPU ? VIDEO_GID : 0;
    if (kind == DEV_FB) inode->size = console_fb_size();
    if (blk) {
        uint64_t disk_size = blk->sectors * blk->sector_size;
        inode->size = partition_size ? partition_size :
            (partition_offset < disk_size ? disk_size - partition_offset : 0);
    }
    return inode;
}
static struct inode *dev_inode(uint32_t mode, int kind, struct blkdev *blk, uint64_t partition_offset) {
    return dev_inode_part(mode, kind, blk, partition_offset, 0);
}
struct inode *devfs_create_root(void) {
    return dev_inode(S_IFDIR | 0755, DEV_ROOT, NULL, 0);
}
static int dev_read(struct file *f, void *buf, size_t len) {
    struct dev_private *priv = f->inode->private;
    uint8_t *out = buf;
    switch (priv->kind) {
    case DEV_TTY:
    case DEV_KBD:
        return console_read(buf, len, (f->flags & O_NONBLOCK) != 0);
    case DEV_SERIAL: {
        size_t count = 0;
        while (count < len) {
            int c = serial_getc();
            if (c < 0) break;
            out[count++] = (uint8_t)c;
        }
        if (count == 0 && !(f->flags & O_NONBLOCK)) return console_read(buf, len, 0);
        return count ? (int)count : -EAGAIN;
    }
    case DEV_MOUSE:
        return mouse_read(buf, len, (f->flags & O_NONBLOCK) != 0);
    case DEV_GPU:
        return -EINVAL;
    case DEV_CUSTOM:
        return jmod_custom_read(priv->custom_name, buf, len, (f->flags & O_NONBLOCK) != 0);
    case DEV_FB: {
        int result = console_fb_read(f->offset, buf, len);
        if (result > 0) f->offset += (uint64_t)result;
        return result;
    }
    case DEV_NULL:
        return 0;
    case DEV_ZERO:
        memset(buf, 0, len);
        return (int)len;
    case DEV_RANDOM:
        random_bytes(out, len);
        return (int)len;
    case DEV_BLOCK: {
        if (f->offset >= f->inode->size) return 0;
        if (len > f->inode->size - f->offset) len = (size_t)(f->inode->size - f->offset);
        int result = blkdev_read(priv->blk, priv->partition_offset + f->offset, buf, len);
        if (result != 0) return result;
        f->offset += len;
        return (int)len;
    }
    default:
        return -EINVAL;
    }
}
static int dev_write(struct file *f, const void *buf, size_t len) {
    struct dev_private *priv = f->inode->private;
    switch (priv->kind) {
    case DEV_TTY:
    case DEV_KBD:
        console_write(buf, len);
        return (int)len;
    case DEV_SERIAL:
        serial_write(buf, len);
        return (int)len;
    case DEV_MOUSE:
    case DEV_GPU:
        return -EINVAL;
    case DEV_CUSTOM:
        return jmod_custom_write(priv->custom_name, buf, len);
    case DEV_FB: {
        int result = console_fb_write(f->offset, buf, len);
        if (result > 0) f->offset += (uint64_t)result;
        return result;
    }
    case DEV_RANDOM:
        random_mix(buf, len);
        return (int)len;
    case DEV_NULL:
    case DEV_ZERO:
        return (int)len;
    case DEV_BLOCK: {
        if (f->offset >= f->inode->size) return -ENOSPC;
        if (len > f->inode->size - f->offset) len = (size_t)(f->inode->size - f->offset);
        int result = blkdev_write(priv->blk, priv->partition_offset + f->offset, buf, len);
        if (result != 0) return result;
        f->offset += len;
        return (int)len;
    }
    default:
        return -EINVAL;
    }
}
static const struct { const char *name; int kind; } dev_entries[] = {
    { "tty", DEV_TTY }, { "console", DEV_TTY }, { "null", DEV_NULL }, { "zero", DEV_ZERO },
    { "random", DEV_RANDOM }, { "urandom", DEV_RANDOM }, { "kbd", DEV_KBD }, { "ttyS0", DEV_SERIAL },
    { "mouse", DEV_MOUSE }, { "fb0", DEV_FB }, { "gpu0", DEV_GPU }
};
static int dev_readdir(struct file *f, uint64_t index, char *name, uint64_t *ino, uint8_t *type) {
    if (index == 0 || index == 1) {
        strcpy(name, index == 0 ? "." : "..");
        *ino = f->inode->ino;
        *type = 4;
        return 0;
    }
    uint64_t current = 2;
    for (size_t i = 0; i < sizeof(dev_entries) / sizeof(dev_entries[0]); i++) {
        if (current == index) {
            strcpy(name, dev_entries[i].name);
            *ino = 200000 + (uint64_t)dev_entries[i].kind * 100;
            *type = 2;
            return 0;
        }
        current++;
    }
    for (int i = 0; ; i++) {
        char custom_name[32];
        if (jmod_custom_list(i, custom_name, sizeof(custom_name)) != 0) break;
        if (current == index) {
            strcpy(name, custom_name);
            *ino = 201000 + (uint64_t)i;
            *type = 2;
            return 0;
        }
        current++;
    }
    for (struct blkdev *blk = blkdev_first(); blk; blk = blk->next) {
        if (current == index) {
            strcpy(name, blk->name);
            *ino = 200700 + (uint64_t)(blk->name[2] - 'a');
            *type = 6;
            return 0;
        }
        current++;
        for (int part = 1; part <= 16; part++) {
            uint64_t offset = 0;
            uint64_t size = 0;
            if (blkdev_partition(blk, part, &offset, &size) != 0) continue;
            if (current == index) {
                ksnprintf(name, 256, "%s%d", blk->name, part);
                *ino = 200800 + (uint64_t)(blk->name[2] - 'a') * 16 + (uint64_t)part;
                *type = 6;
                return 0;
            }
            current++;
        }
    }
    return -1;
}
static struct inode *dev_lookup(struct inode *dir, const char *name) {
    (void)dir;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        inode_get(dir);
        return dir;
    }
    for (size_t i = 0; i < sizeof(dev_entries) / sizeof(dev_entries[0]); i++) {
        if (strcmp(name, dev_entries[i].name) == 0) {
            uint32_t mode = dev_entries[i].kind == DEV_MOUSE || dev_entries[i].kind == DEV_FB || dev_entries[i].kind == DEV_GPU ? 0660 : 0666;
            return dev_inode(S_IFCHR | mode, dev_entries[i].kind, NULL, 0);
        }
    }
    if (jmod_custom_exists(name)) {
        struct inode *inode = dev_inode(S_IFCHR | 0660, DEV_CUSTOM, NULL, 0);
        struct dev_private *priv = inode->private;
        strncpy(priv->custom_name, name, sizeof(priv->custom_name) - 1);
        return inode;
    }
    struct blkdev *blk = NULL;
    uint64_t offset = 0;
    uint64_t size = 0;
    if (blkdev_resolve(name, &blk, &offset, &size) == 0)
        return dev_inode_part(S_IFBLK | 0660, DEV_BLOCK, blk, offset, size);
    return NULL;
}
int devfs_is_fb(struct file *f) {
    if (!f || !f->inode || f->inode->ops != &devfs_ops || !f->inode->private) return 0;
    struct dev_private *priv = f->inode->private;
    return priv->kind == DEV_FB;
}
int devfs_is_gpu(struct file *f) {
    if (!f || !f->inode || f->inode->ops != &devfs_ops || !f->inode->private) return 0;
    struct dev_private *priv = f->inode->private;
    return priv->kind == DEV_GPU;
}
static int devfs_fb_forward_present(const struct fb_blit *blit) {
    if (blit->width == 0 || blit->height == 0) return 0;
    if (blit->width > 32768 || blit->height > 32768 || blit->src_pitch > 16777216)
        return -EINVAL;
    if ((uint64_t)blit->src_pitch < (uint64_t)blit->width * 4) return -EINVAL;
    struct fb_info info;
    int64_t bound_x = 32768;
    int64_t bound_y = 32768;
    if (console_fb_info(&info) == 0) {
        bound_x = info.width;
        bound_y = info.height;
    }
    int64_t dst_x0 = blit->x < 0 ? 0 : blit->x;
    int64_t dst_y0 = blit->y < 0 ? 0 : blit->y;
    int64_t dst_x1 = (int64_t)blit->x + blit->width;
    int64_t dst_y1 = (int64_t)blit->y + blit->height;
    if (dst_x1 > bound_x) dst_x1 = bound_x;
    if (dst_y1 > bound_y) dst_y1 = bound_y;
    if (dst_x1 <= dst_x0 || dst_y1 <= dst_y0) return 0;
    uint32_t clip_width = (uint32_t)(dst_x1 - dst_x0);
    uint32_t clip_height = (uint32_t)(dst_y1 - dst_y0);
    uint64_t src_x0 = (uint64_t)(dst_x0 - blit->x);
    uint64_t src_y0 = (uint64_t)(dst_y0 - blit->y);
    uint32_t tile_width = clip_width < 256 ? clip_width : 256;
    uint32_t tile_rows = 1024 / tile_width;
    uint8_t *buffer = kmalloc(4096);
    if (!buffer) return -ENOMEM;
    const uint8_t *src = (const uint8_t *)blit->pixels;
    int result = 0;
    for (uint32_t ty = 0; ty < clip_height && result == 0; ty += tile_rows) {
        uint32_t rows = clip_height - ty < tile_rows ? clip_height - ty : tile_rows;
        for (uint32_t tx = 0; tx < clip_width; tx += tile_width) {
            uint32_t cols = clip_width - tx < tile_width ? clip_width - tx : tile_width;
            for (uint32_t row = 0; row < rows; row++) {
                const uint8_t *src_row = src + (src_y0 + ty + row) * blit->src_pitch +
                                         (src_x0 + tx) * 4;
                if (copy_from_user(buffer + (size_t)row * cols * 4, src_row,
                                   (size_t)cols * 4) != 0) {
                    result = -EFAULT;
                    break;
                }
            }
            if (result != 0) break;
            result = jmod_display_present((uint32_t)(dst_x0 + tx), (uint32_t)(dst_y0 + ty),
                                          cols, rows, buffer, cols * 4);
            if (result != 0) break;
        }
    }
    kfree(buffer);
    return result;
}
int devfs_fb_ioctl(struct file *f, uint64_t request, void *arg) {
    if (!devfs_is_fb(f)) return -EINVAL;
    if (request == FBIOGET_INFO) {
        struct fb_info info;
        int result = console_fb_info(&info);
        if (result != 0) return result;
        return copy_to_user(arg, &info, sizeof(info)) == 0 ? 0 : -EFAULT;
    }
    if (request == FBIO_BLIT) {
        struct fb_blit blit;
        if (copy_from_user(&blit, arg, sizeof(blit)) != 0) return -EFAULT;
        int result = console_fb_blit(&blit);
        if (result != 0 && result != -ENODEV) return result;
        int present = devfs_fb_forward_present(&blit);
        if (present == -ENODEV) return result;
        return present;
    }
    if (request == FBIO_SET_GRAPHICS) {
        int enabled = 0;
        if (copy_from_user(&enabled, arg, sizeof(enabled)) != 0) return -EFAULT;
        return console_fb_set_graphics(enabled);
    }
    return -EINVAL;
}
static int dev_poll(struct file *f, int events) {
    struct dev_private *priv = f->inode->private;
    int result = 0;
    if (events & 0x001) {
        if (priv->kind == DEV_TTY || priv->kind == DEV_KBD) {
            if (console_input_ready()) result |= 0x001;
        } else if (priv->kind == DEV_MOUSE) {
            if (mouse_poll_ready()) result |= 0x001;
        } else if (priv->kind == DEV_CUSTOM) {
            result |= jmod_custom_poll(priv->custom_name, events) & 0x001;
        } else result |= 0x001;
    }
    if (events & 0x004) result |= 0x004;
    return result;
}
static void dev_release(struct inode *inode) {
    if (inode->private) kfree(inode->private);
    kfree(inode);
}
static const struct inode_ops devfs_ops = {
    .read = dev_read,
    .write = dev_write,
    .readdir = dev_readdir,
    .lookup = dev_lookup,
    .poll = dev_poll,
    .release = dev_release
};
