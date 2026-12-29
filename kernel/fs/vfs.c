#include "kernel.h"

struct mount {
    char path[256];
    char type[16];
    char source[64];
    struct inode *root;
    struct mount *next;
};
static struct mount *mount_list;

struct inode *inode_alloc(uint32_t mode, const struct inode_ops *ops) {
    struct inode *inode = kmalloc(sizeof(*inode));
    if (!inode) return NULL;
    memset(inode, 0, sizeof(*inode));
    inode->mode = mode;
    inode->nlink = 1;
    inode->refcount = 1;
    inode->ops = ops;
    inode->atime = inode->mtime = inode->ctime = wall_time_seconds();
    if (current_task) {
        inode->uid = current_task->euid;
        inode->gid = current_task->egid;
    }
    return inode;
}
void inode_get(struct inode *inode) {
    if (inode) inode->refcount++;
}
void inode_put(struct inode *inode) {
    if (!inode) return;
    if (--inode->refcount <= 0) {
        if (inode->ops && inode->ops->release) inode->ops->release(inode);
        else if (!inode->persistent) kfree(inode);
    }
}
struct file *file_alloc(struct inode *inode, int flags) {
    struct file *f = kmalloc(sizeof(*f));
    if (!f) return NULL;
    memset(f, 0, sizeof(*f));
    f->inode = inode;
    f->flags = flags;
    f->refcount = 1;
    return f;
}
void file_get(struct file *f) {
    if (f) f->refcount++;
}
void file_put(struct file *f) {
    if (!f) return;
    if (--f->refcount <= 0) {
        inode_put(f->inode);
        kfree(f);
    }
}
int vfs_access_check(struct inode *inode, int want) {
    if (!current_task || current_task->euid == 0) return 0;
    int shift = 0;
    if (current_task->euid == inode->uid) shift = 6;
    else if (current_task->egid == inode->gid) shift = 3;
    int granted = (inode->mode >> shift) & 7;
    return (granted & want) == want ? 0 : -EACCES;
}
int vfs_normalize(const char *path, const char *cwd, char *out, size_t size) {
    char combined[512];
    if (!path || !path[0]) return -ENOENT;
    if (path[0] == '/') {
        strncpy(combined, path, sizeof(combined) - 1);
    } else {
        const char *base = cwd && cwd[0] ? cwd : "/";
        ksnprintf(combined, sizeof(combined), "%s/%s", base, path);
    }
    combined[sizeof(combined) - 1] = 0;
    char *components[64];
    int count = 0;
    char *p = combined;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        char *start = p;
        while (*p && *p != '/') p++;
        if (*p) *p++ = 0;
        if (strcmp(start, ".") == 0) continue;
        if (strcmp(start, "..") == 0) {
            if (count > 0) count--;
            continue;
        }
        if (count >= 64) return -ENAMETOOLONG;
        components[count++] = start;
    }
    size_t pos = 0;
    if (size < 2) return -ENAMETOOLONG;
    out[pos++] = '/';
    out[pos] = 0;
    for (int i = 0; i < count; i++) {
        size_t len = strlen(components[i]);
        if (pos + len + 2 > size) return -ENAMETOOLONG;
        if (i > 0) out[pos++] = '/';
        memcpy(out + pos, components[i], len);
        pos += len;
        out[pos] = 0;
    }
    return 0;
}
static struct mount *find_mount(const char *normalized, const char **remainder) {
    struct mount *best = NULL;
    size_t best_len = 0;
    for (struct mount *mount = mount_list; mount; mount = mount->next) {
        size_t len = strlen(mount->path);
        if (len == 1) {
            if (!best) { best = mount; best_len = 0; }
            continue;
        }
        if (strncmp(normalized, mount->path, len) == 0 &&
            (normalized[len] == 0 || normalized[len] == '/') && len > best_len) {
            best = mount;
            best_len = len;
        }
    }
    if (best && remainder) *remainder = normalized + best_len;
    return best;
}
static struct inode *resolve_normalized(const char *normalized_in, int follow_final) {
    char normalized[512];
    strncpy(normalized, normalized_in, sizeof(normalized) - 1);
    normalized[sizeof(normalized) - 1] = 0;
    for (int links = 0; links < 9; links++) {
        const char *remainder = NULL;
        struct mount *mount = find_mount(normalized, &remainder);
        if (!mount) return NULL;
        struct inode *current = mount->root;
        inode_get(current);
        char path_copy[512];
        strncpy(path_copy, remainder, sizeof(path_copy) - 1);
        path_copy[sizeof(path_copy) - 1] = 0;
        char *components[64];
        int count = 0;
        char *p = path_copy;
        while (*p && count < 64) {
            while (*p == '/') p++;
            if (!*p) break;
            components[count++] = p;
            while (*p && *p != '/') p++;
            if (*p) *p++ = 0;
        }
        int restarted = 0;
        for (int i = 0; i < count; i++) {
            if (!S_ISDIR(current->mode)) {
                inode_put(current);
                return NULL;
            }
            if (!current->ops || !current->ops->lookup) {
                inode_put(current);
                return NULL;
            }
            struct inode *next = current->ops->lookup(current, components[i]);
            inode_put(current);
            if (!next) return NULL;
            current = next;
            int is_final = i == count - 1;
            if (S_ISLNK(current->mode) && (!is_final || follow_final)) {
                char target[256];
                if (!current->ops->readlink || current->ops->readlink(current, target, sizeof(target)) < 0) {
                    inode_put(current);
                    return NULL;
                }
                inode_put(current);
                char rebuilt[512];
                if (target[0] == '/') {
                    strncpy(rebuilt, target, sizeof(rebuilt) - 1);
                } else {
                    char prefix[512];
                    size_t prefix_len = 0;
                    prefix[0] = 0;
                    const char *mount_path = mount->path;
                    if (strcmp(mount_path, "/") != 0) {
                        strncpy(prefix, mount_path, sizeof(prefix) - 1);
                        prefix_len = strlen(prefix);
                    }
                    for (int j = 0; j < i; j++) {
                        prefix_len += (size_t)ksnprintf(prefix + prefix_len, sizeof(prefix) - prefix_len,
                                                         "/%s", components[j]);
                    }
                    ksnprintf(rebuilt, sizeof(rebuilt), "%s/%s", prefix[0] ? prefix : "", target);
                }
                rebuilt[sizeof(rebuilt) - 1] = 0;
                for (int j = i + 1; j < count; j++) {
                    size_t len = strlen(rebuilt);
                    ksnprintf(rebuilt + len, sizeof(rebuilt) - len, "/%s", components[j]);
                }
                char again[512];
                if (vfs_normalize(rebuilt, "/", again, sizeof(again)) != 0) return NULL;
                strncpy(normalized, again, sizeof(normalized) - 1);
                restarted = 1;
                break;
            }
        }
        if (!restarted) return current;
    }
    return NULL;
}
struct inode *vfs_resolve(const char *path, int follow_final) {
    char normalized[512];
    const char *cwd = current_task ? current_task->cwd : "/";
    if (vfs_normalize(path, cwd, normalized, sizeof(normalized)) != 0) return NULL;
    return resolve_normalized(normalized, follow_final);
}
struct inode *vfs_resolve_parent(const char *path, char *name_out, size_t name_size) {
    char normalized[512];
    const char *cwd = current_task ? current_task->cwd : "/";
    if (vfs_normalize(path, cwd, normalized, sizeof(normalized)) != 0) return NULL;
    if (strcmp(normalized, "/") == 0) return NULL;
    char *slash = strrchr(normalized, '/');
    const char *name = slash + 1;
    if (strlen(name) + 1 > name_size) return NULL;
    strcpy(name_out, name);
    char parent_path[512];
    if (slash == normalized) strcpy(parent_path, "/");
    else {
        size_t len = (size_t)(slash - normalized);
        memcpy(parent_path, normalized, len);
        parent_path[len] = 0;
    }
    return resolve_normalized(parent_path, 1);
}
void vfs_init(void) {
    struct inode *root = ramfs_create_root();
    vfs_mount("/", root, "tarfs", "initrd");
    kprintf("vfs: root filesystem mounted\n");
}
int vfs_mount(const char *target, struct inode *root, const char *type, const char *source) {
    char normalized[512];
    const char *cwd = current_task ? current_task->cwd : "/";
    if (vfs_normalize(target, cwd, normalized, sizeof(normalized)) != 0) return -EINVAL;
    if (strcmp(normalized, "/") != 0) {
        struct inode *existing = resolve_normalized(normalized, 1);
        if (!existing) return -ENOENT;
        int is_dir = S_ISDIR(existing->mode);
        inode_put(existing);
        if (!is_dir) return -ENOTDIR;
    }
    struct mount *mount = kmalloc(sizeof(*mount));
    if (!mount) return -ENOMEM;
    memset(mount, 0, sizeof(*mount));
    strncpy(mount->path, normalized, sizeof(mount->path) - 1);
    strncpy(mount->type, type, sizeof(mount->type) - 1);
    strncpy(mount->source, source ? source : "none", sizeof(mount->source) - 1);
    mount->root = root;
    mount->next = mount_list;
    mount_list = mount;
    return 0;
}
int vfs_umount(const char *target) {
    char normalized[512];
    const char *cwd = current_task ? current_task->cwd : "/";
    if (vfs_normalize(target, cwd, normalized, sizeof(normalized)) != 0) return -EINVAL;
    if (strcmp(normalized, "/") == 0) return -EBUSY;
    struct mount **link = &mount_list;
    while (*link) {
        if (strcmp((*link)->path, normalized) == 0) {
            struct mount *dead = *link;
            *link = dead->next;
            inode_put(dead->root);
            kfree(dead);
            return 0;
        }
        link = &(*link)->next;
    }
    return -EINVAL;
}
int vfs_switch_root(const char *target) {
    char normalized[512];
    const char *cwd = current_task ? current_task->cwd : "/";
    if (vfs_normalize(target, cwd, normalized, sizeof(normalized)) != 0) return -EINVAL;
    if (strcmp(normalized, "/") == 0) return -EINVAL;
    struct mount *root_mount = NULL;
    struct mount *target_mount = NULL;
    struct mount **target_link = NULL;
    for (struct mount **link = &mount_list; *link; link = &(*link)->next) {
        if (strcmp((*link)->path, "/") == 0) root_mount = *link;
        if (strcmp((*link)->path, normalized) == 0) {
            target_mount = *link;
            target_link = link;
        }
    }
    if (!root_mount || !target_mount || root_mount == target_mount) return -EINVAL;
    struct inode *new_root = target_mount->root;
    inode_get(new_root);
    if (!S_ISDIR(new_root->mode)) {
        inode_put(new_root);
        return -ENOTDIR;
    }
    *target_link = target_mount->next;
    struct inode *old_root = root_mount->root;
    strncpy(root_mount->type, target_mount->type, sizeof(root_mount->type) - 1);
    root_mount->type[sizeof(root_mount->type) - 1] = 0;
    strncpy(root_mount->source, target_mount->source, sizeof(root_mount->source) - 1);
    root_mount->source[sizeof(root_mount->source) - 1] = 0;
    root_mount->root = new_root;
    inode_put(target_mount->root);
    kfree(target_mount);
    inode_put(old_root);
    size_t target_len = strlen(normalized);
    for (struct mount *mount = mount_list; mount; mount = mount->next) {
        if (mount == root_mount) continue;
        if (strncmp(mount->path, normalized, target_len) == 0 &&
            (mount->path[target_len] == '/' || mount->path[target_len] == 0)) {
            char adjusted[256];
            if (mount->path[target_len] == 0) strcpy(adjusted, "/");
            else strncpy(adjusted, mount->path + target_len, sizeof(adjusted) - 1);
            adjusted[sizeof(adjusted) - 1] = 0;
            strncpy(mount->path, adjusted, sizeof(mount->path) - 1);
            mount->path[sizeof(mount->path) - 1] = 0;
        }
    }
    for (struct task *task = task_list; task; task = task->next) {
        if (strncmp(task->cwd, normalized, target_len) == 0 &&
            (task->cwd[target_len] == '/' || task->cwd[target_len] == 0)) {
            char adjusted[256];
            if (task->cwd[target_len] == 0) strcpy(adjusted, "/");
            else strncpy(adjusted, task->cwd + target_len, sizeof(adjusted) - 1);
            adjusted[sizeof(adjusted) - 1] = 0;
            strncpy(task->cwd, adjusted, sizeof(task->cwd) - 1);
            task->cwd[sizeof(task->cwd) - 1] = 0;
        } else if (strcmp(task->cwd, "/proc") != 0 && strcmp(task->cwd, "/dev") != 0 &&
                   strcmp(task->cwd, "/tmp") != 0 &&
                   strncmp(task->cwd, "/proc/", 6) != 0 &&
                   strncmp(task->cwd, "/dev/", 5) != 0 &&
                   strncmp(task->cwd, "/tmp/", 5) != 0) {
            strcpy(task->cwd, "/");
        }
    }
    kprintf("vfs: root switched to %s (%s on /)\n", normalized, root_mount->source);
    return 0;
}
void vfs_list_mounts(char *buf, size_t size) {
    size_t pos = 0;
    if (size) buf[0] = 0;
    for (struct mount *mount = mount_list; mount; mount = mount->next) {
        pos += (size_t)ksnprintf(buf + pos, pos < size ? size - pos : 0,
                                  "%s on %s type %s (rw)\n", mount->source, mount->path, mount->type);
    }
}
uint64_t vfs_mount_count(void) {
    uint64_t count = 0;
    for (struct mount *mount = mount_list; mount; mount = mount->next) count++;
    return count;
}
void inode_to_stat(struct inode *inode, struct stat *st) {
    memset(st, 0, sizeof(*st));
    st->st_dev = inode->dev_id;
    st->st_ino = inode->ino;
    st->st_mode = inode->mode;
    st->st_nlink = inode->nlink;
    st->st_uid = inode->uid;
    st->st_gid = inode->gid;
    st->st_size = inode->size;
    st->st_atime = inode->atime;
    st->st_mtime = inode->mtime;
    st->st_ctime = inode->ctime;
    st->st_blksize = 4096;
    st->st_blocks = (inode->size + 511) / 512;
}
int vfs_stat_path(const char *path, struct stat *st, int follow) {
    struct inode *inode = vfs_resolve(path, follow);
    if (!inode) return -ENOENT;
    inode_to_stat(inode, st);
    inode_put(inode);
    return 0;
}
int vfs_open(const char *path, int flags, uint32_t mode, struct file **out) {
    struct inode *inode = vfs_resolve(path, 1);
    if (!inode) {
        if (!(flags & O_CREAT)) return -ENOENT;
        char name[256];
        struct inode *parent = vfs_resolve_parent(path, name, sizeof(name));
        if (!parent) return -ENOENT;
        if (vfs_access_check(parent, 3) != 0) {
            inode_put(parent);
            return -EACCES;
        }
        if (!parent->ops || !parent->ops->create) {
            inode_put(parent);
            return -EROFS;
        }
        inode = parent->ops->create(parent, name, S_IFREG | (mode & 0777));
        inode_put(parent);
        if (!inode) return -EIO;
    } else if ((flags & O_CREAT) && (flags & O_EXCL)) {
        inode_put(inode);
        return -EEXIST;
    }
    int access = flags & 3;
    if (S_ISDIR(inode->mode) && access != O_RDONLY) {
        inode_put(inode);
        return -EISDIR;
    }
    if ((flags & O_DIRECTORY) && !S_ISDIR(inode->mode)) {
        inode_put(inode);
        return -ENOTDIR;
    }
    int want = access == O_RDONLY ? 4 : access == O_WRONLY ? 2 : 6;
    if (!S_ISCHR(inode->mode) && !S_ISBLK(inode->mode) && vfs_access_check(inode, want) != 0) {
        inode_put(inode);
        return -EACCES;
    }
    if ((flags & O_TRUNC) && S_ISREG(inode->mode)) {
        if (inode->ops && inode->ops->truncate) inode->ops->truncate(inode, 0);
    }
    struct file *f = file_alloc(inode, flags);
    if (!f) {
        inode_put(inode);
        return -ENOMEM;
    }
    if (flags & O_APPEND) f->offset = inode->size;
    *out = f;
    return 0;
}
static int parent_op_check(const char *path, struct inode **parent_out, char *name, size_t name_size) {
    struct inode *parent = vfs_resolve_parent(path, name, name_size);
    if (!parent) return -ENOENT;
    if (!S_ISDIR(parent->mode)) {
        inode_put(parent);
        return -ENOTDIR;
    }
    if (vfs_access_check(parent, 3) != 0) {
        inode_put(parent);
        return -EACCES;
    }
    *parent_out = parent;
    return 0;
}
int vfs_mkdir(const char *path, uint32_t mode) {
    char name[256];
    struct inode *parent = NULL;
    int result = parent_op_check(path, &parent, name, sizeof(name));
    if (result != 0) return result;
    if (!parent->ops || !parent->ops->mkdir) result = -EROFS;
    else result = parent->ops->mkdir(parent, name, S_IFDIR | (mode & 0777));
    inode_put(parent);
    return result;
}
int vfs_unlink(const char *path) {
    char name[256];
    struct inode *parent = NULL;
    int result = parent_op_check(path, &parent, name, sizeof(name));
    if (result != 0) return result;
    if (!parent->ops || !parent->ops->unlink) result = -EROFS;
    else result = parent->ops->unlink(parent, name);
    inode_put(parent);
    return result;
}
int vfs_rmdir(const char *path) {
    char name[256];
    struct inode *parent = NULL;
    int result = parent_op_check(path, &parent, name, sizeof(name));
    if (result != 0) return result;
    if (!parent->ops || !parent->ops->rmdir) result = -EROFS;
    else result = parent->ops->rmdir(parent, name);
    inode_put(parent);
    return result;
}
int vfs_rename(const char *oldpath, const char *newpath) {
    char oldname[256], newname[256];
    struct inode *oldparent = NULL, *newparent = NULL;
    int result = parent_op_check(oldpath, &oldparent, oldname, sizeof(oldname));
    if (result != 0) return result;
    result = parent_op_check(newpath, &newparent, newname, sizeof(newname));
    if (result != 0) {
        inode_put(oldparent);
        return result;
    }
    if (oldparent->ops != newparent->ops) result = -EXDEV;
    else if (!oldparent->ops || !oldparent->ops->rename) result = -EROFS;
    else result = oldparent->ops->rename(oldparent, oldname, newparent, newname);
    inode_put(oldparent);
    inode_put(newparent);
    return result;
}
int vfs_link(const char *oldpath, const char *newpath) {
    struct inode *target = vfs_resolve(oldpath, 0);
    if (!target) return -ENOENT;
    char name[256];
    struct inode *parent = NULL;
    int result = parent_op_check(newpath, &parent, name, sizeof(name));
    if (result == 0) {
        if (!parent->ops || !parent->ops->link) result = -EROFS;
        else result = parent->ops->link(parent, name, target);
        inode_put(parent);
    }
    inode_put(target);
    return result;
}
int vfs_symlink(const char *target, const char *path) {
    char name[256];
    struct inode *parent = NULL;
    int result = parent_op_check(path, &parent, name, sizeof(name));
    if (result != 0) return result;
    if (!parent->ops || !parent->ops->symlink) result = -EROFS;
    else result = parent->ops->symlink(parent, name, target);
    inode_put(parent);
    return result;
}
int vfs_readlink(const char *path, char *buf, size_t size) {
    struct inode *inode = vfs_resolve(path, 0);
    if (!inode) return -ENOENT;
    int result;
    if (!S_ISLNK(inode->mode)) result = -EINVAL;
    else if (!inode->ops || !inode->ops->readlink) result = -EINVAL;
    else result = inode->ops->readlink(inode, buf, size);
    inode_put(inode);
    return result;
}
int vfs_chmod(const char *path, uint32_t mode) {
    struct inode *inode = vfs_resolve(path, 1);
    if (!inode) return -ENOENT;
    int result = 0;
    if (current_task && current_task->euid != 0 && current_task->euid != inode->uid) result = -EPERM;
    else if (inode->ops && inode->ops->chmod) result = inode->ops->chmod(inode, mode);
    else inode->mode = (inode->mode & S_IFMT) | (mode & 07777);
    inode_put(inode);
    return result;
}
int vfs_chown(const char *path, uint32_t uid, uint32_t gid) {
    struct inode *inode = vfs_resolve(path, 1);
    if (!inode) return -ENOENT;
    int result = 0;
    if (current_task && current_task->euid != 0) result = -EPERM;
    else if (inode->ops && inode->ops->chown) result = inode->ops->chown(inode, uid, gid);
    else {
        if (uid != 0xffffffffU) inode->uid = uid;
        if (gid != 0xffffffffU) inode->gid = gid;
    }
    inode_put(inode);
    return result;
}
