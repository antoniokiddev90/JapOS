#include "kernel.h"

struct ram_node {
    char name[256];
    struct inode *inode;
    struct ram_node *next;
};
struct ram_private {
    uint8_t *data;
    size_t capacity;
    struct ram_node *children;
    char *link_target;
};
static uint64_t next_ram_ino = 1;
static const struct inode_ops ramfs_ops;

static struct inode *ramfs_new_inode(uint32_t mode) {
    struct inode *inode = inode_alloc(mode, &ramfs_ops);
    if (!inode) return NULL;
    struct ram_private *priv = kmalloc(sizeof(*priv));
    memset(priv, 0, sizeof(*priv));
    inode->private = priv;
    inode->ino = next_ram_ino++;
    inode->persistent = 1;
    inode->dev_id = 1;
    if (S_ISDIR(mode)) inode->nlink = 2;
    return inode;
}
struct inode *ramfs_create_root(void) {
    struct inode *root = ramfs_new_inode(S_IFDIR | 0755);
    root->uid = 0;
    root->gid = 0;
    return root;
}
static struct ram_node *find_node(struct inode *dir, const char *name) {
    struct ram_private *priv = dir->private;
    for (struct ram_node *node = priv->children; node; node = node->next) {
        if (strcmp(node->name, name) == 0) return node;
    }
    return NULL;
}
static int add_node(struct inode *dir, const char *name, struct inode *child) {
    if (find_node(dir, name)) return -EEXIST;
    struct ram_node *node = kmalloc(sizeof(*node));
    if (!node) return -ENOMEM;
    memset(node, 0, sizeof(*node));
    strncpy(node->name, name, sizeof(node->name) - 1);
    node->inode = child;
    struct ram_private *priv = dir->private;
    node->next = priv->children;
    priv->children = node;
    dir->mtime = wall_time_seconds();
    return 0;
}
static struct inode *remove_node(struct inode *dir, const char *name) {
    struct ram_private *priv = dir->private;
    struct ram_node **link = &priv->children;
    while (*link) {
        if (strcmp((*link)->name, name) == 0) {
            struct ram_node *dead = *link;
            *link = dead->next;
            struct inode *child = dead->inode;
            kfree(dead);
            dir->mtime = wall_time_seconds();
            return child;
        }
        link = &(*link)->next;
    }
    return NULL;
}
static int ramfs_read(struct file *f, void *buf, size_t len) {
    struct ram_private *priv = f->inode->private;
    if (f->offset >= f->inode->size) return 0;
    size_t available = (size_t)(f->inode->size - f->offset);
    if (len > available) len = available;
    memcpy(buf, priv->data + f->offset, len);
    f->offset += len;
    return (int)len;
}
static int ramfs_grow(struct inode *inode, size_t needed) {
    struct ram_private *priv = inode->private;
    if (needed <= priv->capacity) return 0;
    size_t capacity = priv->capacity ? priv->capacity : 4096;
    while (capacity < needed) capacity *= 2;
    uint8_t *data = kmalloc(capacity);
    if (!data) return -ENOMEM;
    memset(data, 0, capacity);
    if (priv->data) {
        memcpy(data, priv->data, (size_t)inode->size);
        kfree(priv->data);
    }
    priv->data = data;
    priv->capacity = capacity;
    return 0;
}
static int ramfs_write(struct file *f, const void *buf, size_t len) {
    struct ram_private *priv = f->inode->private;
    if (f->flags & O_APPEND) f->offset = f->inode->size;
    size_t end = (size_t)f->offset + len;
    int result = ramfs_grow(f->inode, end);
    if (result != 0) return result;
    memcpy(priv->data + f->offset, buf, len);
    f->offset = end;
    if (end > f->inode->size) f->inode->size = end;
    f->inode->mtime = wall_time_seconds();
    return (int)len;
}
static int ramfs_readdir(struct file *f, uint64_t index, char *name, uint64_t *ino, uint8_t *type) {
    struct ram_private *priv = f->inode->private;
    if (index == 0 || index == 1) {
        strcpy(name, index == 0 ? "." : "..");
        *ino = f->inode->ino;
        *type = 4;
        return 0;
    }
    uint64_t current = 2;
    for (struct ram_node *node = priv->children; node; node = node->next) {
        if (current == index) {
            strcpy(name, node->name);
            *ino = node->inode->ino;
            uint32_t mode = node->inode->mode;
            *type = S_ISDIR(mode) ? 4 : S_ISLNK(mode) ? 10 : S_ISCHR(mode) ? 2 : S_ISBLK(mode) ? 6 : 8;
            return 0;
        }
        current++;
    }
    return -1;
}
static struct inode *ramfs_lookup(struct inode *dir, const char *name) {
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        inode_get(dir);
        return dir;
    }
    struct ram_node *node = find_node(dir, name);
    if (!node) return NULL;
    inode_get(node->inode);
    return node->inode;
}
static struct inode *ramfs_create(struct inode *dir, const char *name, uint32_t mode) {
    if (find_node(dir, name)) return NULL;
    struct inode *child = ramfs_new_inode(mode);
    if (!child) return NULL;
    if (add_node(dir, name, child) != 0) {
        child->nlink = 0;
        inode_put(child);
        return NULL;
    }
    inode_get(child);
    return child;
}
static int ramfs_mkdir(struct inode *dir, const char *name, uint32_t mode) {
    struct inode *child = ramfs_create(dir, name, mode);
    if (!child) return -EEXIST;
    inode_put(child);
    dir->nlink++;
    return 0;
}
static int ramfs_unlink(struct inode *dir, const char *name) {
    struct ram_node *node = find_node(dir, name);
    if (!node) return -ENOENT;
    if (S_ISDIR(node->inode->mode)) return -EISDIR;
    struct inode *child = remove_node(dir, name);
    child->nlink--;
    if (child->nlink == 0 && child->refcount == 0 && child->ops->release) child->ops->release(child);
    return 0;
}
static int ramfs_rmdir(struct inode *dir, const char *name) {
    struct ram_node *node = find_node(dir, name);
    if (!node) return -ENOENT;
    if (!S_ISDIR(node->inode->mode)) return -ENOTDIR;
    struct ram_private *priv = node->inode->private;
    if (priv->children) return -ENOTEMPTY;
    struct inode *child = remove_node(dir, name);
    child->nlink = 0;
    dir->nlink--;
    if (child->refcount == 0 && child->ops->release) child->ops->release(child);
    return 0;
}
static int ramfs_rename(struct inode *olddir, const char *oldname, struct inode *newdir, const char *newname) {
    struct ram_node *node = find_node(olddir, oldname);
    if (!node) return -ENOENT;
    struct ram_node *existing = find_node(newdir, newname);
    if (existing) {
        if (S_ISDIR(existing->inode->mode)) return -EISDIR;
        ramfs_unlink(newdir, newname);
    }
    struct inode *child = remove_node(olddir, oldname);
    return add_node(newdir, newname, child);
}
static int ramfs_link(struct inode *dir, const char *name, struct inode *target) {
    if (target->ops != &ramfs_ops) return -EXDEV;
    int result = add_node(dir, name, target);
    if (result == 0) target->nlink++;
    return result;
}
static int ramfs_symlink(struct inode *dir, const char *name, const char *target) {
    struct inode *child = ramfs_create(dir, name, S_IFLNK | 0777);
    if (!child) return -EEXIST;
    struct ram_private *priv = child->private;
    priv->link_target = kmalloc(strlen(target) + 1);
    strcpy(priv->link_target, target);
    child->size = strlen(target);
    inode_put(child);
    return 0;
}
static int ramfs_readlink(struct inode *inode, char *buf, size_t size) {
    struct ram_private *priv = inode->private;
    if (!priv->link_target) return -EINVAL;
    size_t len = strlen(priv->link_target);
    if (len >= size) len = size - 1;
    memcpy(buf, priv->link_target, len);
    buf[len] = 0;
    return (int)len;
}
static int ramfs_truncate(struct inode *inode, uint64_t len) {
    if (len > inode->size) {
        int result = ramfs_grow(inode, (size_t)len);
        if (result != 0) return result;
        struct ram_private *priv = inode->private;
        memset(priv->data + inode->size, 0, (size_t)(len - inode->size));
    }
    inode->size = len;
    inode->mtime = wall_time_seconds();
    return 0;
}
static int ramfs_chmod(struct inode *inode, uint32_t mode) {
    inode->mode = (inode->mode & S_IFMT) | (mode & 07777);
    inode->ctime = wall_time_seconds();
    return 0;
}
static int ramfs_chown(struct inode *inode, uint32_t uid, uint32_t gid) {
    if (uid != 0xffffffffU) inode->uid = uid;
    if (gid != 0xffffffffU) inode->gid = gid;
    inode->ctime = wall_time_seconds();
    return 0;
}
static void ramfs_release(struct inode *inode) {
    if (inode->nlink > 0) return;
    struct ram_private *priv = inode->private;
    if (priv) {
        if (priv->data) kfree(priv->data);
        if (priv->link_target) kfree(priv->link_target);
        kfree(priv);
    }
    kfree(inode);
}
static const struct inode_ops ramfs_ops = {
    .read = ramfs_read,
    .write = ramfs_write,
    .readdir = ramfs_readdir,
    .lookup = ramfs_lookup,
    .create = ramfs_create,
    .mkdir = ramfs_mkdir,
    .unlink = ramfs_unlink,
    .rmdir = ramfs_rmdir,
    .rename = ramfs_rename,
    .link = ramfs_link,
    .symlink = ramfs_symlink,
    .readlink = ramfs_readlink,
    .truncate = ramfs_truncate,
    .chmod = ramfs_chmod,
    .chown = ramfs_chown,
    .release = ramfs_release
};

static uint64_t tar_octal(const char *field, size_t length) {
    uint64_t value = 0;
    for (size_t i = 0; i < length && field[i]; i++) {
        if (field[i] >= '0' && field[i] <= '7') value = value * 8 + (field[i] - '0');
    }
    return value;
}
static struct inode *tar_ensure_dir(struct inode *root, const char *path) {
    char copy[512];
    strncpy(copy, path, sizeof(copy) - 1);
    copy[sizeof(copy) - 1] = 0;
    struct inode *current = root;
    inode_get(current);
    char *p = copy;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        char *start = p;
        while (*p && *p != '/') p++;
        int last = *p == 0;
        if (*p) *p++ = 0;
        if (strcmp(start, ".") == 0) continue;
        struct inode *next = ramfs_lookup(current, start);
        if (!next) {
            if (ramfs_mkdir(current, start, S_IFDIR | 0755) != 0) {
                inode_put(current);
                return NULL;
            }
            next = ramfs_lookup(current, start);
        }
        inode_put(current);
        current = next;
        if (last) break;
    }
    return current;
}
int ramfs_load_tar(struct inode *root, uint64_t start, uint64_t end) {
    uint64_t addr = start;
    int files = 0;
    while (addr + 512 <= end) {
        const char *header = (const char *)addr;
        if (header[0] == 0) break;
        char name[512];
        char prefix[156];
        memcpy(name, header, 100);
        name[100] = 0;
        memcpy(prefix, header + 345, 155);
        prefix[155] = 0;
        char full[512];
        if (prefix[0]) ksnprintf(full, sizeof(full), "%s/%s", prefix, name);
        else strncpy(full, name, sizeof(full) - 1);
        full[sizeof(full) - 1] = 0;
        uint64_t size = tar_octal(header + 124, 12);
        uint32_t mode = (uint32_t)tar_octal(header + 100, 8);
        uint32_t uid = (uint32_t)tar_octal(header + 108, 8);
        uint32_t gid = (uint32_t)tar_octal(header + 116, 8);
        char type = header[156];
        const char *data = header + 512;
        char *path = full;
        while (path[0] == '.' && path[1] == '/') path += 2;
        if (path[0] && strcmp(path, ".") != 0) {
            if (type == '5') {
                struct inode *dir = tar_ensure_dir(root, path);
                if (dir) {
                    dir->mode = S_IFDIR | (mode ? mode & 07777 : 0755);
                    dir->uid = uid;
                    dir->gid = gid;
                    inode_put(dir);
                }
            } else {
                char parent_path[512];
                strncpy(parent_path, path, sizeof(parent_path) - 1);
                parent_path[sizeof(parent_path) - 1] = 0;
                char *slash = strrchr(parent_path, '/');
                const char *base = path;
                struct inode *parent;
                if (slash) {
                    *slash = 0;
                    base = slash + 1;
                    parent = tar_ensure_dir(root, parent_path);
                } else {
                    parent = root;
                    inode_get(parent);
                }
                if (parent) {
                    if (type == '2') {
                        char target[101];
                        memcpy(target, header + 157, 100);
                        target[100] = 0;
                        ramfs_symlink(parent, base, target);
                    } else if (type == '1') {
                        char target[101];
                        memcpy(target, header + 157, 100);
                        target[100] = 0;
                        char *target_path = target;
                        while (target_path[0] == '.' && target_path[1] == '/') target_path += 2;
                        struct inode *target_dir = tar_ensure_dir(root, "");
                        inode_put(target_dir);
                        struct inode *found = NULL;
                        char target_copy[512];
                        strncpy(target_copy, target_path, sizeof(target_copy) - 1);
                        char *target_slash = strrchr(target_copy, '/');
                        if (target_slash) {
                            *target_slash = 0;
                            struct inode *tdir = tar_ensure_dir(root, target_copy);
                            if (tdir) {
                                found = ramfs_lookup(tdir, target_slash + 1);
                                inode_put(tdir);
                            }
                        } else {
                            found = ramfs_lookup(root, target_copy);
                        }
                        if (found) {
                            ramfs_link(parent, base, found);
                            inode_put(found);
                        }
                    } else if (type == '0' || type == 0) {
                        struct inode *existing = ramfs_lookup(parent, base);
                        struct inode *file = existing;
                        if (!file) file = ramfs_create(parent, base, S_IFREG | (mode ? mode & 07777 : 0644));
                        if (file) {
                            ramfs_truncate(file, 0);
                            if (ramfs_grow(file, (size_t)size) == 0) {
                                struct ram_private *priv = file->private;
                                memcpy(priv->data, data, (size_t)size);
                                file->size = size;
                            }
                            file->mode = S_IFREG | (mode ? mode & 07777 : 0644);
                            file->uid = uid;
                            file->gid = gid;
                            inode_put(file);
                            files++;
                        }
                    }
                    inode_put(parent);
                }
            }
        }
        addr += 512 + ((size + 511) / 512) * 512;
    }
    kprintf("initrd: loaded %d files from tar archive\n", files);
    return files;
}
