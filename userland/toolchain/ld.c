#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define PAGE_SIZE 0x1000ULL
#define DEFAULT_BASE 0x8000000000ULL
#define SHF_WRITE 0x1ULL
#define SHF_ALLOC 0x2ULL
#define SHF_EXECINSTR 0x4ULL
#define SHF_TLS 0x400ULL
#define SHT_NULL 0
#define SHT_PROGBITS 1
#define SHT_SYMTAB 2
#define SHT_STRTAB 3
#define SHT_RELA 4
#define SHT_NOBITS 8
#define SHN_UNDEF 0
#define SHN_ABS 0xfff1
#define SHN_COMMON 0xfff2
#define SHN_XINDEX 0xffff
#define STB_LOCAL 0
#define STB_GLOBAL 1
#define STB_WEAK 2
#define STB_GNU_UNIQUE 10
#define STT_NOTYPE 0
#define STT_OBJECT 1
#define STT_FUNC 2
#define STT_SECTION 3
#define STT_FILE 4
#define OC_NONE 0
#define OC_TEXT 1
#define OC_RODATA 2
#define OC_DATA 3
#define OC_BSS 4

static const char *output_path;
static int output_explicit;

static void die(const char *message) {
    fprintf(stderr, "ld: %s\n", message);
    if (output_explicit && output_path) remove(output_path);
    exit(1);
}

static void die2(const char *a, const char *b) {
    fprintf(stderr, "ld: %s%s\n", a, b);
    if (output_explicit && output_path) remove(output_path);
    exit(1);
}

static void *xmalloc(size_t size) {
    void *p = malloc(size ? size : 1);
    if (!p) die("out of memory");
    return p;
}

static void *xcalloc(size_t count, size_t size) {
    void *p = calloc(count ? count : 1, size ? size : 1);
    if (!p) die("out of memory");
    return p;
}

static void *xrealloc(void *p, size_t size) {
    void *q = realloc(p, size ? size : 1);
    if (!q) die("out of memory");
    return q;
}

static char *xstrdup(const char *s) {
    size_t len = strlen(s) + 1;
    char *p = xmalloc(len);
    memcpy(p, s, len);
    return p;
}

static char *xstrndup(const char *s, size_t len) {
    char *p = xmalloc(len + 1);
    memcpy(p, s, len);
    p[len] = 0;
    return p;
}

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static void wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void wr64(uint8_t *p, uint64_t v) {
    wr32(p, (uint32_t)v);
    wr32(p + 4, (uint32_t)(v >> 32));
}

static uint64_t align_up(uint64_t v, uint64_t align) {
    if (align <= 1) return v;
    return (v + align - 1) & ~(align - 1);
}

struct buf {
    uint8_t *data;
    size_t len;
    size_t cap;
};

static void buf_reserve(struct buf *b, size_t extra) {
    if (b->len + extra <= b->cap) return;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < b->len + extra) cap *= 2;
    b->data = xrealloc(b->data, cap);
    b->cap = cap;
}

static void buf_put(struct buf *b, const void *data, size_t len) {
    buf_reserve(b, len);
    memcpy(b->data + b->len, data, len);
    b->len += len;
}

static void buf_zeros(struct buf *b, size_t len) {
    buf_reserve(b, len);
    memset(b->data + b->len, 0, len);
    b->len += len;
}

static void buf_align(struct buf *b, size_t align) {
    size_t target = (size_t)align_up(b->len, align);
    if (target > b->len) buf_zeros(b, target - b->len);
}

static uint32_t buf_str(struct buf *b, const char *s) {
    uint32_t off = (uint32_t)b->len;
    buf_put(b, s, strlen(s) + 1);
    return off;
}

struct object;
struct gsym;

struct section {
    char *name;
    uint32_t type;
    uint64_t flags;
    uint64_t offset;
    uint64_t size;
    uint32_t link;
    uint32_t info;
    uint64_t align;
    uint64_t entsize;
    int out_class;
    int discarded;
    uint64_t addr;
    uint64_t file_off;
    struct object *obj;
    int index;
};

struct symbol {
    char *name;
    uint8_t info;
    uint8_t other;
    uint16_t shndx;
    uint64_t value;
    uint64_t size;
    struct gsym *gsym;
    uint64_t common_addr;
};

struct object {
    char *display;
    const uint8_t *data;
    size_t len;
    struct section *secs;
    int nsec;
    struct symbol *syms;
    int nsym;
    int included;
};

struct gsym {
    char *name;
    int defined;
    int weak_def;
    struct object *def_obj;
    int def_sym;
    uint64_t def_value;
    uint64_t size;
    uint8_t type;
    int common;
    uint64_t common_size;
    uint64_t common_align;
    uint64_t common_addr;
    int undef_strong;
    int undef_weak;
    char *undef_ref;
};

struct archive {
    char *path;
    struct object **members;
    int nmembers;
    int cap;
};

struct got_entry {
    struct object *obj;
    int sym;
    uint64_t addr;
};

static struct object **included;
static int nincluded;
static int included_cap;
static struct archive **archives;
static int narchives;
static int archives_cap;
static struct got_entry *got_entries;
static int ngot;
static int got_cap;
static struct gsym **gsym_table;
static size_t gsym_cap;
static size_t gsym_count;

static void push_included(struct object *obj) {
    if (nincluded == included_cap) {
        included_cap = included_cap ? included_cap * 2 : 64;
        included = xrealloc(included, (size_t)included_cap * sizeof(*included));
    }
    included[nincluded++] = obj;
}

static uint64_t hash_name(const char *s) {
    uint64_t h = 1469598103934665603ULL;
    while (*s) {
        h ^= (uint8_t)*s++;
        h *= 1099511628211ULL;
    }
    return h;
}

static struct gsym *gsym_lookup(const char *name, int create) {
    if (!gsym_table) {
        gsym_cap = 1024;
        gsym_table = xcalloc(gsym_cap, sizeof(*gsym_table));
    }
    if (create && (gsym_count + 1) * 10 > gsym_cap * 7) {
        struct gsym **old = gsym_table;
        size_t old_cap = gsym_cap;
        gsym_cap *= 2;
        gsym_table = xcalloc(gsym_cap, sizeof(*gsym_table));
        for (size_t i = 0; i < old_cap; i++) {
            if (!old[i]) continue;
            size_t j = (size_t)(hash_name(old[i]->name) & (gsym_cap - 1));
            while (gsym_table[j]) j = (j + 1) & (gsym_cap - 1);
            gsym_table[j] = old[i];
        }
        free(old);
    }
    size_t i = (size_t)(hash_name(name) & (gsym_cap - 1));
    while (gsym_table[i]) {
        if (!strcmp(gsym_table[i]->name, name)) return gsym_table[i];
        i = (i + 1) & (gsym_cap - 1);
    }
    if (!create) return NULL;
    struct gsym *g = xcalloc(1, sizeof(*g));
    g->name = xstrdup(name);
    g->def_sym = -1;
    gsym_table[i] = g;
    gsym_count++;
    return g;
}

static const char *special_names[] = {
    "__bss_start", "__bss_end", "_end", "end", "_edata", "edata",
    "__data_start", "_data_start", "data_start", "_GLOBAL_OFFSET_TABLE_",
    "__ehdr_start", "_etext", "etext", NULL
};

static int is_special(const char *name) {
    for (int i = 0; special_names[i]; i++)
        if (!strcmp(name, special_names[i])) return 1;
    return 0;
}

static uint8_t *read_file(const char *path, size_t *len_out) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "ld: cannot open %s\n", path);
        if (output_explicit && output_path) remove(output_path);
        exit(1);
    }
    struct buf b = {0};
    uint8_t chunk[65536];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0) buf_put(&b, chunk, n);
    if (ferror(f)) {
        fclose(f);
        die2("cannot read ", path);
    }
    fclose(f);
    *len_out = b.len;
    return b.data;
}

static void bad_file(const char *path, const char *why) {
    fprintf(stderr, "ld: %s: %s\n", path, why);
    if (output_explicit && output_path) remove(output_path);
    exit(1);
}

static int range_ok(size_t total, uint64_t off, uint64_t len) {
    return off <= total && len <= total - off;
}

static const char *str_at(const uint8_t *tab, uint64_t tab_size, uint32_t off,
                          const char *path) {
    if (off >= tab_size) bad_file(path, "string table offset out of range");
    const char *s = (const char *)tab + off;
    if (!memchr(s, 0, (size_t)(tab_size - off)))
        bad_file(path, "unterminated string in string table");
    return s;
}

static struct object *parse_object(const char *display, const uint8_t *data, size_t len) {
    if (len < 64 || data[0] != 0x7f || data[1] != 'E' || data[2] != 'L' || data[3] != 'F')
        bad_file(display, "not an ELF object file");
    if (data[4] != 2 || data[5] != 1)
        bad_file(display, "not a 64-bit little-endian ELF object");
    uint16_t type = rd16(data + 16);
    uint16_t machine = rd16(data + 18);
    if (type != 1) bad_file(display, "not a relocatable object (ET_REL expected)");
    if (machine != 62) bad_file(display, "not an x86-64 object");
    uint64_t shoff = rd64(data + 40);
    uint16_t shentsize = rd16(data + 58);
    uint32_t shnum = rd16(data + 60);
    uint32_t shstrndx = rd16(data + 62);
    if (shoff == 0 || shentsize < 64) bad_file(display, "missing section headers");
    if (!range_ok(len, shoff, 64)) bad_file(display, "section headers out of range");
    if (shnum == 0) shnum = (uint32_t)rd64(data + shoff + 32);
    if (shstrndx == SHN_XINDEX) shstrndx = rd32(data + shoff + 40);
    if (shnum == 0 || shnum > 100000) bad_file(display, "invalid section count");
    if (!range_ok(len, shoff, (uint64_t)shnum * shentsize))
        bad_file(display, "section headers out of range");
    if (shstrndx >= shnum) bad_file(display, "invalid section name string table index");
    struct object *obj = xcalloc(1, sizeof(*obj));
    obj->display = xstrdup(display);
    obj->data = data;
    obj->len = len;
    obj->nsec = (int)shnum;
    obj->secs = xcalloc((size_t)shnum, sizeof(*obj->secs));
    for (uint32_t i = 0; i < shnum; i++) {
        const uint8_t *sh = data + shoff + (uint64_t)i * shentsize;
        struct section *sec = &obj->secs[i];
        sec->obj = obj;
        sec->index = (int)i;
        sec->type = rd32(sh + 4);
        sec->flags = rd64(sh + 8);
        sec->offset = rd64(sh + 24);
        sec->size = rd64(sh + 32);
        sec->link = rd32(sh + 40);
        sec->info = rd32(sh + 44);
        sec->align = rd64(sh + 48);
        sec->entsize = rd64(sh + 56);
        sec->out_class = OC_NONE;
        if (sec->type != SHT_NOBITS && sec->size > 0 &&
            !range_ok(len, sec->offset, sec->size))
            bad_file(display, "section contents out of range");
        if (sec->align > (1ULL << 21))
            bad_file(display, "section alignment is too large");
        if (sec->align && (sec->align & (sec->align - 1)))
            bad_file(display, "section alignment is not a power of two");
    }
    struct section *shstr = &obj->secs[shstrndx];
    if (shstr->type != SHT_STRTAB) bad_file(display, "invalid section name string table");
    for (uint32_t i = 0; i < shnum; i++) {
        const uint8_t *sh = data + shoff + (uint64_t)i * shentsize;
        uint32_t name_off = rd32(sh);
        obj->secs[i].name =
            xstrdup(str_at(data + shstr->offset, shstr->size, name_off, display));
    }
    int symtab_index = -1;
    for (uint32_t i = 0; i < shnum; i++) {
        if (obj->secs[i].type == SHT_SYMTAB) {
            symtab_index = (int)i;
            break;
        }
    }
    if (symtab_index < 0) return obj;
    struct section *symtab = &obj->secs[symtab_index];
    if (symtab->link >= shnum || obj->secs[symtab->link].type != SHT_STRTAB)
        bad_file(display, "invalid symbol string table");
    if (symtab->entsize < 24 || symtab->size % symtab->entsize)
        bad_file(display, "invalid symbol table entry size");
    struct section *strtab = &obj->secs[symtab->link];
    obj->nsym = (int)(symtab->size / symtab->entsize);
    obj->syms = xcalloc((size_t)(obj->nsym ? obj->nsym : 1), sizeof(*obj->syms));
    for (int i = 0; i < obj->nsym; i++) {
        const uint8_t *sp = data + symtab->offset + (uint64_t)i * symtab->entsize;
        struct symbol *sym = &obj->syms[i];
        uint32_t name_off = rd32(sp);
        sym->info = sp[4];
        sym->other = sp[5];
        sym->shndx = rd16(sp + 6);
        sym->value = rd64(sp + 8);
        sym->size = rd64(sp + 16);
        sym->name = xstrdup(str_at(data + strtab->offset, strtab->size, name_off, display));
        if (sym->shndx != SHN_UNDEF && sym->shndx != SHN_ABS &&
            sym->shndx != SHN_COMMON && sym->shndx >= shnum)
            bad_file(display, "symbol section index out of range");
    }
    return obj;
}

static int starts_with(const char *s, const char *prefix) {
    return !strncmp(s, prefix, strlen(prefix));
}

static void classify_sections(struct object *obj) {
    for (int i = 1; i < obj->nsec; i++) {
        struct section *sec = &obj->secs[i];
        sec->discarded = 1;
        sec->out_class = OC_NONE;
        if (!(sec->flags & SHF_ALLOC)) continue;
        if (starts_with(sec->name, ".note") || starts_with(sec->name, ".eh_frame") ||
            starts_with(sec->name, ".debug") || starts_with(sec->name, ".comment") ||
            starts_with(sec->name, ".llvm_"))
            continue;
        if (sec->flags & SHF_TLS) {
            fprintf(stderr,
                    "ld: %s: TLS section %s is not supported (JapOS has no TLS runtime)\n",
                    obj->display, sec->name);
            if (output_explicit && output_path) remove(output_path);
            exit(1);
        }
        if (!strcmp(sec->name, ".init_array") || !strcmp(sec->name, ".fini_array") ||
            !strcmp(sec->name, ".preinit_array") || !strcmp(sec->name, ".ctors") ||
            !strcmp(sec->name, ".dtors") || starts_with(sec->name, ".init_array.") ||
            starts_with(sec->name, ".fini_array.")) {
            if (sec->size == 0) continue;
            fprintf(stderr,
                    "ld: %s: section %s is not supported (crt0 runs no constructors)\n",
                    obj->display, sec->name);
            if (output_explicit && output_path) remove(output_path);
            exit(1);
        }
        if (sec->type != SHT_PROGBITS && sec->type != SHT_NOBITS) {
            fprintf(stderr, "ld: %s: unsupported allocatable section %s of type %u\n",
                    obj->display, sec->name, sec->type);
            if (output_explicit && output_path) remove(output_path);
            exit(1);
        }
        int write = (sec->flags & SHF_WRITE) != 0;
        int exec = (sec->flags & SHF_EXECINSTR) != 0;
        if (exec && write) {
            fprintf(stderr, "ld: %s: writable executable section %s is not supported\n",
                    obj->display, sec->name);
            if (output_explicit && output_path) remove(output_path);
            exit(1);
        }
        sec->discarded = 0;
        if (exec) sec->out_class = OC_TEXT;
        else if (!write) sec->out_class = OC_RODATA;
        else if (sec->type == SHT_NOBITS) sec->out_class = OC_BSS;
        else sec->out_class = OC_DATA;
    }
}

static void register_global(struct object *obj, int index) {
    struct symbol *sym = &obj->syms[index];
    int bind = sym->info >> 4;
    if (bind == STB_LOCAL || !sym->name[0]) return;
    if (bind != STB_GLOBAL && bind != STB_WEAK && bind != STB_GNU_UNIQUE) {
        fprintf(stderr, "ld: %s: symbol %s has unsupported binding %d\n", obj->display,
                sym->name, bind);
        if (output_explicit && output_path) remove(output_path);
        exit(1);
    }
    struct gsym *g = gsym_lookup(sym->name, 1);
    sym->gsym = g;
    int weak = bind == STB_WEAK;
    if (sym->shndx == SHN_COMMON) {
        if (g->defined) return;
        uint64_t align = sym->value ? sym->value : 1;
        if (align > (1ULL << 21) || (align & (align - 1)))
            bad_file(obj->display, "common symbol alignment is invalid");
        g->common = 1;
        if (sym->size > g->common_size) g->common_size = sym->size;
        if (align > g->common_align) g->common_align = align;
        if (sym->size > g->size) g->size = sym->size;
        g->type = sym->info & 15;
        return;
    }
    if (sym->shndx != SHN_UNDEF) {
        if (sym->shndx != SHN_ABS && obj->secs[sym->shndx].discarded) {
            if (!g->defined && !g->common) {
                g->undef_weak = 1;
                if (!g->undef_ref) g->undef_ref = obj->display;
            }
            return;
        }
        if (g->defined && !g->weak_def && !weak) {
            fprintf(stderr, "ld: multiple definition of %s: %s and %s\n", sym->name,
                    g->def_obj->display, obj->display);
            if (output_explicit && output_path) remove(output_path);
            exit(1);
        }
        if (g->defined && weak) return;
        if (g->defined && g->weak_def && weak) return;
        g->defined = 1;
        g->weak_def = weak;
        g->common = 0;
        g->def_obj = obj;
        g->def_sym = index;
        g->def_value = sym->value;
        g->size = sym->size;
        g->type = sym->info & 15;
        return;
    }
    if (g->defined || g->common) return;
    if (weak) {
        g->undef_weak = 1;
    } else {
        g->undef_strong = 1;
    }
    if (!g->undef_ref || !weak) g->undef_ref = obj->display;
}

static void include_object(struct object *obj) {
    if (obj->included) return;
    obj->included = 1;
    classify_sections(obj);
    push_included(obj);
    for (int i = 0; i < obj->nsym; i++) register_global(obj, i);
}

static int archive_member_needed(struct object *obj) {
    for (int i = 0; i < obj->nsym; i++) {
        struct symbol *sym = &obj->syms[i];
        int bind = sym->info >> 4;
        if (bind == STB_LOCAL || !sym->name[0]) continue;
        if (sym->shndx == SHN_UNDEF || sym->shndx == SHN_COMMON) continue;
        struct gsym *g = gsym_lookup(sym->name, 0);
        if (g && !g->defined && (g->undef_strong || g->common)) return 1;
    }
    return 0;
}

static void extract_archives(void) {
    int changed = 1;
    while (changed) {
        changed = 0;
        for (int i = 0; i < narchives; i++) {
            struct archive *ar = archives[i];
            for (int j = 0; j < ar->nmembers; j++) {
                struct object *member = ar->members[j];
                if (!member->included && archive_member_needed(member)) {
                    include_object(member);
                    changed = 1;
                }
            }
        }
    }
}

static struct archive *parse_archive(const char *path, const uint8_t *data, size_t len) {
    struct archive *ar = xcalloc(1, sizeof(*ar));
    ar->path = xstrdup(path);
    const uint8_t *long_names = NULL;
    size_t long_names_len = 0;
    size_t pos = 8;
    while (pos + 60 <= len) {
        const uint8_t *hdr = data + pos;
        if (hdr[58] != '`' || hdr[59] != '\n')
            bad_file(path, "corrupt archive member header");
        char size_text[11];
        memcpy(size_text, hdr + 48, 10);
        size_text[10] = 0;
        char *end = NULL;
        long member_size = strtol(size_text, &end, 10);
        if (end == size_text || member_size < 0 || pos + 60 + (size_t)member_size > len)
            bad_file(path, "corrupt archive member size");
        const uint8_t *member = hdr + 60;
        size_t member_len = (size_t)member_size;
        char raw_name[17];
        memcpy(raw_name, hdr, 16);
        raw_name[16] = 0;
        for (int i = 15; i >= 0 && raw_name[i] == ' '; i--) raw_name[i] = 0;
        if (!strcmp(raw_name, "/") || !strcmp(raw_name, "/SYM64/")) {
        } else if (!strcmp(raw_name, "//")) {
            long_names = member;
            long_names_len = member_len;
        } else {
            char *name = NULL;
            const uint8_t *obj_data = member;
            size_t obj_len = member_len;
            if (raw_name[0] == '/' && raw_name[1] >= '0' && raw_name[1] <= '9') {
                long off = strtol(raw_name + 1, NULL, 10);
                if (!long_names || off < 0 || (size_t)off >= long_names_len)
                    bad_file(path, "archive long name offset out of range");
                const char *start = (const char *)long_names + off;
                size_t max = long_names_len - (size_t)off;
                size_t nlen = 0;
                while (nlen < max && start[nlen] != '\n' && start[nlen] != 0) nlen++;
                if (nlen > 0 && start[nlen - 1] == '/') nlen--;
                name = xstrndup(start, nlen);
            } else if (!strncmp(raw_name, "#1/", 3)) {
                long nlen = strtol(raw_name + 3, NULL, 10);
                if (nlen < 0 || (size_t)nlen > member_len)
                    bad_file(path, "corrupt BSD archive member name");
                name = xstrndup((const char *)member, (size_t)nlen);
                obj_data = member + nlen;
                obj_len = member_len - (size_t)nlen;
            } else {
                name = xstrdup(raw_name);
                size_t nlen = strlen(name);
                if (nlen > 0 && name[nlen - 1] == '/') name[nlen - 1] = 0;
            }
            size_t display_len = strlen(path) + strlen(name) + 3;
            char *display = xmalloc(display_len);
            snprintf(display, display_len, "%s(%s)", path, name);
            struct object *obj = parse_object(display, obj_data, obj_len);
            if (ar->nmembers == ar->cap) {
                ar->cap = ar->cap ? ar->cap * 2 : 32;
                ar->members = xrealloc(ar->members, (size_t)ar->cap * sizeof(*ar->members));
            }
            ar->members[ar->nmembers++] = obj;
            free(name);
            free(display);
        }
        pos += 60 + (size_t)member_size;
        if (pos & 1) pos++;
    }
    if (narchives == archives_cap) {
        archives_cap = archives_cap ? archives_cap * 2 : 16;
        archives = xrealloc(archives, (size_t)archives_cap * sizeof(*archives));
    }
    archives[narchives++] = ar;
    return ar;
}

static void add_input_file(const char *path) {
    size_t len = 0;
    uint8_t *data = read_file(path, &len);
    if (len >= 8 && !memcmp(data, "!<arch>\n", 8)) {
        parse_archive(path, data, len);
        extract_archives();
        return;
    }
    if (len >= 8 && !memcmp(data, "!<thin>\n", 8))
        bad_file(path, "thin archives are not supported");
    struct object *obj = parse_object(path, data, len);
    include_object(obj);
    extract_archives();
}

static uint64_t image_base = DEFAULT_BASE;
static uint64_t rx_end_off;
static uint64_t rw_start_off;
static uint64_t data_end_off;
static uint64_t mem_end_off;
static uint64_t got_addr;
static uint64_t bss_addr;
static int have_rw;

static uint64_t symbol_value(struct object *obj, int index, const char *context);

static struct got_entry *got_for(struct object *obj, int sym) {
    struct symbol *s = &obj->syms[sym];
    for (int i = 0; i < ngot; i++) {
        struct got_entry *e = &got_entries[i];
        struct symbol *es = &e->obj->syms[e->sym];
        if ((s->info >> 4) != STB_LOCAL && (es->info >> 4) != STB_LOCAL) {
            if (!strcmp(s->name, es->name)) return e;
        } else if (e->obj == obj && e->sym == sym) {
            return e;
        }
    }
    if (ngot == got_cap) {
        got_cap = got_cap ? got_cap * 2 : 64;
        got_entries = xrealloc(got_entries, (size_t)got_cap * sizeof(*got_entries));
    }
    struct got_entry *e = &got_entries[ngot++];
    e->obj = obj;
    e->sym = sym;
    e->addr = 0;
    return e;
}

static int is_got_reloc(uint32_t type) {
    return type == 9 || type == 41 || type == 42;
}

static int is_tls_reloc(uint32_t type) {
    return type == 16 || type == 17 || type == 18 || type == 19 || type == 20 ||
           type == 21 || type == 22 || type == 23 || type == 34 || type == 35 ||
           type == 36;
}

static const char *reloc_name(uint32_t type) {
    switch (type) {
    case 0: return "R_X86_64_NONE";
    case 1: return "R_X86_64_64";
    case 2: return "R_X86_64_PC32";
    case 4: return "R_X86_64_PLT32";
    case 9: return "R_X86_64_GOTPCREL";
    case 10: return "R_X86_64_32";
    case 11: return "R_X86_64_32S";
    case 16: return "R_X86_64_DTPMOD64";
    case 17: return "R_X86_64_DTPOFF64";
    case 18: return "R_X86_64_TPOFF64";
    case 19: return "R_X86_64_TLSGD";
    case 20: return "R_X86_64_TLSLD";
    case 21: return "R_X86_64_DTPOFF32";
    case 22: return "R_X86_64_GOTTPOFF";
    case 23: return "R_X86_64_TPOFF32";
    case 24: return "R_X86_64_PC64";
    case 32: return "R_X86_64_GOTPC64";
    case 38: return "R_X86_64_SIZE32";
    case 39: return "R_X86_64_SIZE64";
    case 41: return "R_X86_64_GOTPCRELX";
    case 42: return "R_X86_64_REX_GOTPCRELX";
    default: return "unknown";
    }
}

static void scan_got_relocations(void) {
    for (int i = 0; i < nincluded; i++) {
        struct object *obj = included[i];
        for (int j = 1; j < obj->nsec; j++) {
            struct section *sec = &obj->secs[j];
            if (sec->type != SHT_RELA) continue;
            if (sec->info >= (uint32_t)obj->nsec) continue;
            if (obj->secs[sec->info].discarded) continue;
            if (sec->entsize < 24) bad_file(obj->display, "invalid relocation entry size");
            uint64_t count = sec->size / sec->entsize;
            for (uint64_t k = 0; k < count; k++) {
                const uint8_t *rp = obj->data + sec->offset + k * sec->entsize;
                uint64_t info = rd64(rp + 8);
                uint32_t type = (uint32_t)info;
                uint32_t sym = (uint32_t)(info >> 32);
                if (!is_got_reloc(type)) continue;
                if (sym >= (uint32_t)obj->nsym)
                    bad_file(obj->display, "relocation symbol index out of range");
                got_for(obj, (int)sym);
            }
        }
    }
}

static int compare_gsym(const void *a, const void *b) {
    const struct gsym *ga = *(struct gsym *const *)a;
    const struct gsym *gb = *(struct gsym *const *)b;
    if (ga->common_align != gb->common_align)
        return ga->common_align > gb->common_align ? -1 : 1;
    return strcmp(ga->name, gb->name);
}

static struct gsym **all_gsyms(int *count_out) {
    struct gsym **list = xmalloc((gsym_count ? gsym_count : 1) * sizeof(*list));
    int count = 0;
    for (size_t i = 0; i < gsym_cap; i++)
        if (gsym_table[i]) list[count++] = gsym_table[i];
    *count_out = count;
    return list;
}

static uint64_t layout_class(int out_class, uint64_t cursor) {
    for (int i = 0; i < nincluded; i++) {
        struct object *obj = included[i];
        for (int j = 1; j < obj->nsec; j++) {
            struct section *sec = &obj->secs[j];
            if (sec->discarded || sec->out_class != out_class) continue;
            cursor = align_up(cursor, sec->align ? sec->align : 1);
            sec->file_off = cursor;
            sec->addr = image_base + cursor;
            cursor += sec->size;
        }
    }
    return cursor;
}

static void layout(uint64_t header_size) {
    scan_got_relocations();
    uint64_t cursor = align_up(header_size, 16);
    cursor = layout_class(OC_TEXT, cursor);
    cursor = layout_class(OC_RODATA, cursor);
    rx_end_off = cursor;
    int count = 0;
    struct gsym **list = all_gsyms(&count);
    int have_common = 0;
    for (int i = 0; i < count; i++)
        if (list[i]->common && !list[i]->defined) have_common = 1;
    int have_data = 0;
    int have_bss = 0;
    for (int i = 0; i < nincluded; i++) {
        struct object *obj = included[i];
        for (int j = 1; j < obj->nsec; j++) {
            struct section *sec = &obj->secs[j];
            if (sec->discarded || sec->size == 0) continue;
            if (sec->out_class == OC_DATA) have_data = 1;
            if (sec->out_class == OC_BSS) have_bss = 1;
        }
        for (int j = 0; j < obj->nsym; j++) {
            struct symbol *sym = &obj->syms[j];
            if ((sym->info >> 4) == STB_LOCAL && sym->shndx == SHN_COMMON)
                have_bss = 1;
        }
    }
    have_rw = have_data || have_bss || have_common || ngot > 0;
    if (!have_rw) {
        rw_start_off = rx_end_off;
        data_end_off = rx_end_off;
        mem_end_off = rx_end_off;
        got_addr = image_base + rx_end_off;
        bss_addr = image_base + rx_end_off;
        free(list);
        return;
    }
    rw_start_off = align_up(rx_end_off, PAGE_SIZE);
    cursor = layout_class(OC_DATA, rw_start_off);
    cursor = align_up(cursor, 8);
    got_addr = image_base + cursor;
    for (int i = 0; i < ngot; i++) {
        got_entries[i].addr = image_base + cursor;
        cursor += 8;
    }
    data_end_off = cursor;
    bss_addr = image_base + cursor;
    cursor = layout_class(OC_BSS, cursor);
    qsort(list, (size_t)count, sizeof(*list), compare_gsym);
    for (int i = 0; i < count; i++) {
        struct gsym *g = list[i];
        if (!g->common || g->defined) continue;
        cursor = align_up(cursor, g->common_align ? g->common_align : 1);
        g->common_addr = image_base + cursor;
        cursor += g->common_size;
    }
    for (int i = 0; i < nincluded; i++) {
        struct object *obj = included[i];
        for (int j = 0; j < obj->nsym; j++) {
            struct symbol *sym = &obj->syms[j];
            if ((sym->info >> 4) != STB_LOCAL || sym->shndx != SHN_COMMON) continue;
            uint64_t align = sym->value ? sym->value : 1;
            if (align > (1ULL << 21) || (align & (align - 1)))
                bad_file(obj->display, "local common symbol alignment is invalid");
            cursor = align_up(cursor, align);
            sym->common_addr = image_base + cursor;
            cursor += sym->size;
        }
    }
    mem_end_off = cursor;
    free(list);
}

static uint64_t special_value(const char *name) {
    if (!strcmp(name, "__bss_start")) return bss_addr;
    if (!strcmp(name, "__bss_end") || !strcmp(name, "_end") || !strcmp(name, "end"))
        return image_base + mem_end_off;
    if (!strcmp(name, "_edata") || !strcmp(name, "edata"))
        return image_base + data_end_off;
    if (!strcmp(name, "__data_start") || !strcmp(name, "_data_start") ||
        !strcmp(name, "data_start"))
        return image_base + rw_start_off;
    if (!strcmp(name, "_GLOBAL_OFFSET_TABLE_")) return got_addr;
    if (!strcmp(name, "__ehdr_start")) return image_base;
    if (!strcmp(name, "_etext") || !strcmp(name, "etext"))
        return image_base + rx_end_off;
    return 0;
}

static uint64_t gsym_value(struct gsym *g, const char *context) {
    if (g->defined) {
        struct symbol *sym = &g->def_obj->syms[g->def_sym];
        if (sym->shndx == SHN_ABS) return sym->value;
        struct section *sec = &g->def_obj->secs[sym->shndx];
        return sec->addr + sym->value;
    }
    if (g->common) return g->common_addr;
    if (is_special(g->name)) return special_value(g->name);
    if (g->undef_weak && !g->undef_strong) return 0;
    fprintf(stderr, "ld: undefined symbol %s referenced by %s\n", g->name, context);
    if (output_explicit && output_path) remove(output_path);
    exit(1);
}

static uint64_t symbol_value(struct object *obj, int index, const char *context) {
    if (index == 0) return 0;
    if (index < 0 || index >= obj->nsym)
        bad_file(obj->display, "symbol index out of range");
    struct symbol *sym = &obj->syms[index];
    int bind = sym->info >> 4;
    if (bind != STB_LOCAL) {
        if (!sym->gsym) sym->gsym = gsym_lookup(sym->name, 1);
        return gsym_value(sym->gsym, context);
    }
    if (sym->shndx == SHN_ABS) return sym->value;
    if (sym->shndx == SHN_COMMON) return sym->common_addr;
    if (sym->shndx == SHN_UNDEF) return 0;
    struct section *sec = &obj->secs[sym->shndx];
    if (sec->discarded) {
        fprintf(stderr, "ld: %s: symbol %s is defined in discarded section %s\n",
                obj->display, sym->name, sec->name);
        if (output_explicit && output_path) remove(output_path);
        exit(1);
    }
    return sec->addr + sym->value;
}

static uint64_t symbol_size(struct object *obj, int index) {
    if (index <= 0 || index >= obj->nsym) return 0;
    struct symbol *sym = &obj->syms[index];
    if ((sym->info >> 4) != STB_LOCAL && sym->gsym) return sym->gsym->size;
    return sym->size;
}

static void check_undefined(void) {
    int count = 0;
    struct gsym **list = all_gsyms(&count);
    qsort(list, (size_t)count, sizeof(*list), compare_gsym);
    int errors = 0;
    for (int i = 0; i < count; i++) {
        struct gsym *g = list[i];
        if (g->defined || g->common || !g->undef_strong) continue;
        if (is_special(g->name)) continue;
        fprintf(stderr, "ld: undefined symbol %s referenced by %s\n", g->name,
                g->undef_ref ? g->undef_ref : "unknown object");
        errors++;
    }
    free(list);
    if (errors) {
        if (output_explicit && output_path) remove(output_path);
        exit(1);
    }
}

static void reloc_error(struct object *obj, struct section *target, uint32_t type,
                        const char *sym_name, const char *why) {
    fprintf(stderr, "ld: %s: %s relocation %s (%u) against %s in %s\n", obj->display, why,
            reloc_name(type), type, sym_name, target->name);
    if (output_explicit && output_path) remove(output_path);
    exit(1);
}

static void apply_relocations(uint8_t *image) {
    for (int i = 0; i < nincluded; i++) {
        struct object *obj = included[i];
        for (int j = 1; j < obj->nsec; j++) {
            struct section *sec = &obj->secs[j];
            if (sec->type != SHT_RELA) continue;
            if (sec->info >= (uint32_t)obj->nsec)
                bad_file(obj->display, "relocation target section out of range");
            struct section *target = &obj->secs[sec->info];
            if (target->discarded) continue;
            if (target->type == SHT_NOBITS) {
                if (sec->size)
                    bad_file(obj->display, "relocations against a NOBITS section");
                continue;
            }
            if (sec->entsize < 24) bad_file(obj->display, "invalid relocation entry size");
            uint64_t count = sec->size / sec->entsize;
            for (uint64_t k = 0; k < count; k++) {
                const uint8_t *rp = obj->data + sec->offset + k * sec->entsize;
                uint64_t off = rd64(rp);
                uint64_t info = rd64(rp + 8);
                int64_t addend = (int64_t)rd64(rp + 16);
                uint32_t type = (uint32_t)info;
                uint32_t sym_index = (uint32_t)(info >> 32);
                if (type == 0) continue;
                if (sym_index >= (uint32_t)obj->nsym)
                    bad_file(obj->display, "relocation symbol index out of range");
                const char *sym_name = obj->syms[sym_index].name;
                if (is_tls_reloc(type)) {
                    fprintf(stderr,
                            "ld: %s: TLS relocation %s (%u) against %s is not supported "
                            "(JapOS has no TLS runtime)\n",
                            obj->display, reloc_name(type), type, sym_name);
                    if (output_explicit && output_path) remove(output_path);
                    exit(1);
                }
                uint64_t width;
                if (type == 1 || type == 24 || type == 39) width = 8;
                else if (type == 2 || type == 4 || type == 9 || type == 10 ||
                         type == 11 || type == 38 || type == 41 || type == 42) width = 4;
                else {
                    reloc_error(obj, target, type, sym_name, "unsupported");
                    width = 4;
                }
                if (off > target->size || width > target->size - off)
                    bad_file(obj->display, "relocation offset out of range");
                uint64_t s = symbol_value(obj, (int)sym_index, obj->display);
                uint64_t p = target->addr + off;
                uint8_t *dst = image + target->file_off + off;
                if (type == 1) {
                    wr64(dst, s + (uint64_t)addend);
                } else if (type == 24) {
                    wr64(dst, s + (uint64_t)addend - p);
                } else if (type == 39) {
                    wr64(dst, symbol_size(obj, (int)sym_index) + (uint64_t)addend);
                } else if (type == 38) {
                    uint64_t v = symbol_size(obj, (int)sym_index) + (uint64_t)addend;
                    if (v > 0xffffffffULL)
                        reloc_error(obj, target, type, sym_name, "overflow in");
                    wr32(dst, (uint32_t)v);
                } else if (type == 10) {
                    uint64_t v = s + (uint64_t)addend;
                    if (v > 0xffffffffULL)
                        reloc_error(obj, target, type, sym_name, "overflow in");
                    wr32(dst, (uint32_t)v);
                } else if (type == 11) {
                    int64_t v = (int64_t)(s + (uint64_t)addend);
                    if (v < INT32_MIN || v > INT32_MAX)
                        reloc_error(obj, target, type, sym_name, "overflow in");
                    wr32(dst, (uint32_t)v);
                } else {
                    uint64_t base_value = s;
                    if (is_got_reloc(type))
                        base_value = got_for(obj, (int)sym_index)->addr;
                    int64_t v = (int64_t)(base_value + (uint64_t)addend - p);
                    if (v < INT32_MIN || v > INT32_MAX)
                        reloc_error(obj, target, type, sym_name, "overflow in");
                    wr32(dst, (uint32_t)v);
                }
            }
        }
    }
}

struct out_section {
    const char *name;
    uint32_t type;
    uint64_t flags;
    uint64_t addr;
    uint64_t offset;
    uint64_t size;
    uint32_t link;
    uint32_t info;
    uint64_t align;
    uint64_t entsize;
    int index;
};

struct out_symbol {
    const char *name;
    uint8_t info;
    uint8_t other;
    uint16_t shndx;
    uint64_t value;
    uint64_t size;
};

static int compare_gsym_name(const void *a, const void *b) {
    const struct gsym *ga = *(struct gsym *const *)a;
    const struct gsym *gb = *(struct gsym *const *)b;
    return strcmp(ga->name, gb->name);
}

static void class_range(int out_class, uint64_t *start, uint64_t *end, uint64_t *align) {
    *start = 0;
    *end = 0;
    *align = 1;
    int found = 0;
    for (int i = 0; i < nincluded; i++) {
        struct object *obj = included[i];
        for (int j = 1; j < obj->nsec; j++) {
            struct section *sec = &obj->secs[j];
            if (sec->discarded || sec->out_class != out_class) continue;
            if (!found || sec->addr < *start) *start = sec->addr;
            if (!found || sec->addr + sec->size > *end) *end = sec->addr + sec->size;
            if (sec->align > *align) *align = sec->align;
            found = 1;
        }
    }
    if (!found) {
        *start = image_base + rx_end_off;
        *end = *start;
    }
}

static void write_output(uint64_t entry, int strip) {
    struct out_section out[16];
    int nout = 0;
    memset(out, 0, sizeof(out));
    out[nout].name = "";
    out[nout].type = SHT_NULL;
    out[nout].index = nout;
    nout++;
    int class_index[5] = {0, 0, 0, 0, 0};
    const char *class_names[5] = {NULL, ".text", ".rodata", ".data", ".bss"};
    uint64_t class_flags[5] = {0, SHF_ALLOC | SHF_EXECINSTR, SHF_ALLOC,
                               SHF_ALLOC | SHF_WRITE, SHF_ALLOC | SHF_WRITE};
    for (int cls = OC_TEXT; cls <= OC_BSS; cls++) {
        uint64_t start, end, align;
        class_range(cls, &start, &end, &align);
        if (cls == OC_BSS && have_rw) {
            if (bss_addr < start || end == start) start = bss_addr;
            if (image_base + mem_end_off > end) end = image_base + mem_end_off;
        }
        if (end == start && cls != OC_TEXT) continue;
        struct out_section *o = &out[nout];
        o->name = class_names[cls];
        o->type = cls == OC_BSS ? SHT_NOBITS : SHT_PROGBITS;
        o->flags = class_flags[cls];
        o->addr = start;
        o->offset = start - image_base;
        o->size = end - start;
        o->align = align;
        o->index = nout;
        class_index[cls] = nout;
        nout++;
        if (cls == OC_DATA && ngot > 0) {
            struct out_section *g = &out[nout];
            g->name = ".got";
            g->type = SHT_PROGBITS;
            g->flags = SHF_ALLOC | SHF_WRITE;
            g->addr = got_addr;
            g->offset = got_addr - image_base;
            g->size = (uint64_t)ngot * 8;
            g->align = 8;
            g->index = nout;
            nout++;
        }
    }
    if (ngot > 0 && !class_index[OC_DATA]) {
        struct out_section *g = &out[nout];
        g->name = ".got";
        g->type = SHT_PROGBITS;
        g->flags = SHF_ALLOC | SHF_WRITE;
        g->addr = got_addr;
        g->offset = got_addr - image_base;
        g->size = (uint64_t)ngot * 8;
        g->align = 8;
        g->index = nout;
        nout++;
    }
    int symtab_index = 0;
    int strtab_index = 0;
    struct buf strtab = {0};
    struct buf symtab = {0};
    if (!strip) {
        struct out_symbol *syms = NULL;
        int nsyms = 0;
        int syms_cap = 0;
        #define PUSH_SYM(s)                                                        \
            do {                                                                   \
                if (nsyms == syms_cap) {                                           \
                    syms_cap = syms_cap ? syms_cap * 2 : 256;                     \
                    syms = xrealloc(syms, (size_t)syms_cap * sizeof(*syms));      \
                }                                                                  \
                syms[nsyms++] = (s);                                               \
            } while (0)
        struct out_symbol null_sym = {"", 0, 0, 0, 0, 0};
        PUSH_SYM(null_sym);
        for (int i = 1; i < nout; i++) {
            struct out_symbol s = {out[i].name, STT_SECTION, 0,
                                   (uint16_t)out[i].index, out[i].addr, 0};
            PUSH_SYM(s);
        }
        for (int i = 0; i < nincluded; i++) {
            struct object *obj = included[i];
            for (int j = 1; j < obj->nsym; j++) {
                struct symbol *sym = &obj->syms[j];
                if ((sym->info >> 4) != STB_LOCAL) continue;
                int type = sym->info & 15;
                if (type == STT_SECTION) continue;
                struct out_symbol s;
                s.name = sym->name;
                s.info = sym->info;
                s.other = sym->other;
                s.size = sym->size;
                if (sym->shndx == SHN_ABS) {
                    s.shndx = SHN_ABS;
                    s.value = sym->value;
                } else if (sym->shndx == SHN_COMMON) {
                    s.shndx = (uint16_t)class_index[OC_BSS];
                    s.value = sym->common_addr;
                } else if (sym->shndx == SHN_UNDEF) {
                    continue;
                } else {
                    struct section *sec = &obj->secs[sym->shndx];
                    if (sec->discarded) continue;
                    s.shndx = (uint16_t)class_index[sec->out_class];
                    s.value = sec->addr + sym->value;
                }
                PUSH_SYM(s);
            }
        }
        int first_global = nsyms;
        int count = 0;
        struct gsym **list = all_gsyms(&count);
        qsort(list, (size_t)count, sizeof(*list), compare_gsym_name);
        for (int i = 0; i < count; i++) {
            struct gsym *g = list[i];
            struct out_symbol s;
            s.name = g->name;
            s.other = 0;
            s.size = g->size;
            if (g->defined) {
                struct symbol *sym = &g->def_obj->syms[g->def_sym];
                s.info = (uint8_t)(((g->weak_def ? STB_WEAK : STB_GLOBAL) << 4) | g->type);
                s.other = sym->other;
                if (sym->shndx == SHN_ABS) {
                    s.shndx = SHN_ABS;
                    s.value = sym->value;
                } else {
                    struct section *sec = &g->def_obj->secs[sym->shndx];
                    s.shndx = (uint16_t)class_index[sec->out_class];
                    s.value = sec->addr + sym->value;
                }
            } else if (g->common) {
                s.info = (uint8_t)((STB_GLOBAL << 4) | (g->type ? g->type : STT_OBJECT));
                s.shndx = (uint16_t)class_index[OC_BSS];
                s.value = g->common_addr;
                s.size = g->common_size;
            } else if (is_special(g->name)) {
                s.info = (uint8_t)((STB_GLOBAL << 4) | STT_NOTYPE);
                s.shndx = SHN_ABS;
                s.value = special_value(g->name);
            } else if (g->undef_weak) {
                s.info = (uint8_t)((STB_WEAK << 4) | g->type);
                s.shndx = SHN_UNDEF;
                s.value = 0;
            } else {
                continue;
            }
            PUSH_SYM(s);
        }
        free(list);
        buf_zeros(&strtab, 1);
        for (int i = 0; i < nsyms; i++) {
            uint32_t name_off = i == 0 ? 0 : buf_str(&strtab, syms[i].name);
            uint8_t entry_bytes[24];
            memset(entry_bytes, 0, sizeof(entry_bytes));
            wr32(entry_bytes, name_off);
            entry_bytes[4] = syms[i].info;
            entry_bytes[5] = syms[i].other;
            wr16(entry_bytes + 6, syms[i].shndx);
            wr64(entry_bytes + 8, syms[i].value);
            wr64(entry_bytes + 16, syms[i].size);
            buf_put(&symtab, entry_bytes, sizeof(entry_bytes));
        }
        free(syms);
        symtab_index = nout;
        struct out_section *st = &out[nout++];
        st->name = ".symtab";
        st->type = SHT_SYMTAB;
        st->align = 8;
        st->entsize = 24;
        st->info = (uint32_t)first_global;
        st->index = symtab_index;
        strtab_index = nout;
        struct out_section *str = &out[nout++];
        str->name = ".strtab";
        str->type = SHT_STRTAB;
        str->align = 1;
        str->index = strtab_index;
        out[symtab_index].link = (uint32_t)strtab_index;
        #undef PUSH_SYM
    }
    int shstrtab_index = nout;
    struct buf shstrtab = {0};
    buf_zeros(&shstrtab, 1);
    uint32_t out_name_off[16];
    for (int i = 0; i < nout; i++)
        out_name_off[i] = i == 0 ? 0 : buf_str(&shstrtab, out[i].name);
    out_name_off[shstrtab_index] = buf_str(&shstrtab, ".shstrtab");
    struct out_section *shstr = &out[nout++];
    shstr->name = ".shstrtab";
    shstr->type = SHT_STRTAB;
    shstr->align = 1;
    shstr->index = shstrtab_index;

    struct buf image = {0};
    buf_zeros(&image, (size_t)data_end_off);
    for (int i = 0; i < nincluded; i++) {
        struct object *obj = included[i];
        for (int j = 1; j < obj->nsec; j++) {
            struct section *sec = &obj->secs[j];
            if (sec->discarded || sec->type == SHT_NOBITS || sec->size == 0) continue;
            memcpy(image.data + sec->file_off, obj->data + sec->offset, (size_t)sec->size);
        }
    }
    for (int i = 0; i < ngot; i++) {
        uint64_t value = symbol_value(got_entries[i].obj, got_entries[i].sym,
                                      got_entries[i].obj->display);
        wr64(image.data + (got_entries[i].addr - image_base), value);
    }
    apply_relocations(image.data);
    uint8_t *eh = image.data;
    eh[0] = 0x7f;
    eh[1] = 'E';
    eh[2] = 'L';
    eh[3] = 'F';
    eh[4] = 2;
    eh[5] = 1;
    eh[6] = 1;
    eh[7] = 0;
    wr16(eh + 16, 2);
    wr16(eh + 18, 62);
    wr32(eh + 20, 1);
    wr64(eh + 24, entry);
    wr64(eh + 32, 64);
    wr32(eh + 48, 0);
    wr16(eh + 52, 64);
    wr16(eh + 54, 56);
    wr16(eh + 56, 3);
    wr16(eh + 58, 64);
    uint8_t *ph = eh + 64;
    wr32(ph, 1);
    wr32(ph + 4, 5);
    wr64(ph + 8, 0);
    wr64(ph + 16, image_base);
    wr64(ph + 24, image_base);
    wr64(ph + 32, rx_end_off);
    wr64(ph + 40, rx_end_off);
    wr64(ph + 48, PAGE_SIZE);
    ph += 56;
    wr32(ph, 1);
    wr32(ph + 4, 6);
    wr64(ph + 8, rw_start_off);
    wr64(ph + 16, image_base + rw_start_off);
    wr64(ph + 24, image_base + rw_start_off);
    wr64(ph + 32, have_rw ? data_end_off - rw_start_off : 0);
    wr64(ph + 40, have_rw ? mem_end_off - rw_start_off : 0);
    wr64(ph + 48, PAGE_SIZE);
    ph += 56;
    wr32(ph, 0x6474e551);
    wr32(ph + 4, 6);
    wr64(ph + 48, 16);
    if (!strip) {
        buf_align(&image, 8);
        out[symtab_index].offset = image.len;
        out[symtab_index].size = symtab.len;
        buf_put(&image, symtab.data, symtab.len);
        out[strtab_index].offset = image.len;
        out[strtab_index].size = strtab.len;
        buf_put(&image, strtab.data, strtab.len);
    }
    out[shstrtab_index].offset = image.len;
    out[shstrtab_index].size = shstrtab.len;
    buf_put(&image, shstrtab.data, shstrtab.len);
    buf_align(&image, 8);
    uint64_t shoff = image.len;
    for (int i = 0; i < nout; i++) {
        uint8_t sh[64];
        memset(sh, 0, sizeof(sh));
        wr32(sh, out_name_off[i]);
        wr32(sh + 4, out[i].type);
        wr64(sh + 8, out[i].flags);
        wr64(sh + 16, out[i].addr);
        wr64(sh + 24, out[i].offset);
        wr64(sh + 32, out[i].size);
        wr32(sh + 40, out[i].link);
        wr32(sh + 44, out[i].info);
        wr64(sh + 48, out[i].align);
        wr64(sh + 56, out[i].entsize);
        buf_put(&image, sh, sizeof(sh));
    }
    wr64(image.data + 40, shoff);
    wr16(image.data + 60, (uint16_t)nout);
    wr16(image.data + 62, (uint16_t)shstrtab_index);
    FILE *f = fopen(output_path, "wb");
    if (!f) die2("cannot create output file ", output_path);
    if (fwrite(image.data, 1, image.len, f) != image.len) {
        fclose(f);
        die2("cannot write output file ", output_path);
    }
    if (fclose(f) != 0) die2("cannot write output file ", output_path);
    chmod(output_path, 0755);
}

struct input_item {
    int is_library;
    char *arg;
};

static void print_help(void) {
    printf("Usage: ld [options] file...\n");
    printf("  -o FILE            write output to FILE (default a.out)\n");
    printf("  -L DIR             add DIR to the library search path\n");
    printf("  -l NAME            search for libNAME.a in the library paths\n");
    printf("  -e SYMBOL          use SYMBOL (or an address) as the entry point\n");
    printf("  -s                 omit the symbol table\n");
    printf("  --image-base=ADDR  load address (default 0x8000000000)\n");
    printf("  --version          print version and exit\n");
    printf("  --help             print this help and exit\n");
    printf("Static x86-64 ELF linker for JapOS: ET_REL objects and ar archives\n");
    printf("in, one static ET_EXEC out. No shared libraries, no TLS.\n");
}

static uint64_t parse_number(const char *text, const char *option) {
    char *end = NULL;
    unsigned long long value = strtoull(text, &end, 0);
    if (end == text || *end) {
        fprintf(stderr, "ld: invalid number for %s: %s\n", option, text);
        if (output_explicit && output_path) remove(output_path);
        exit(1);
    }
    return (uint64_t)value;
}

int main(int argc, char **argv) {
    output_path = "a.out";
    const char *entry_name = "_start";
    int strip = 0;
    struct input_item *items = NULL;
    int nitems = 0;
    int items_cap = 0;
    char **search_dirs = NULL;
    int ndirs = 0;
    int dirs_cap = 0;
    #define PUSH_ITEM(lib, value)                                                  \
        do {                                                                       \
            if (nitems == items_cap) {                                             \
                items_cap = items_cap ? items_cap * 2 : 32;                        \
                items = xrealloc(items, (size_t)items_cap * sizeof(*items));       \
            }                                                                      \
            items[nitems].is_library = (lib);                                      \
            items[nitems].arg = (value);                                           \
            nitems++;                                                              \
        } while (0)
    #define PUSH_DIR(value)                                                        \
        do {                                                                       \
            if (ndirs == dirs_cap) {                                               \
                dirs_cap = dirs_cap ? dirs_cap * 2 : 16;                           \
                search_dirs = xrealloc(search_dirs, (size_t)dirs_cap * sizeof(*search_dirs)); \
            }                                                                      \
            search_dirs[ndirs++] = (value);                                        \
        } while (0)
    for (int i = 1; i < argc; i++) {
        char *arg = argv[i];
        if (!strcmp(arg, "--help") || !strcmp(arg, "-h")) {
            print_help();
            return 0;
        } else if (!strcmp(arg, "--version") || !strcmp(arg, "-v")) {
            printf("JapOS ld 1.0 (static x86-64 ELF linker)\n");
            return 0;
        } else if (!strcmp(arg, "-o")) {
            if (++i >= argc) die("missing argument for -o");
            output_path = argv[i];
            output_explicit = 1;
        } else if (!strncmp(arg, "-o", 2) && arg[2]) {
            output_path = arg + 2;
            output_explicit = 1;
        } else if (!strncmp(arg, "--output=", 9)) {
            output_path = arg + 9;
            output_explicit = 1;
        } else if (!strcmp(arg, "-L")) {
            if (++i >= argc) die("missing argument for -L");
            PUSH_DIR(argv[i]);
        } else if (!strncmp(arg, "-L", 2) && arg[2]) {
            PUSH_DIR(arg + 2);
        } else if (!strncmp(arg, "--library-path=", 15)) {
            PUSH_DIR(arg + 15);
        } else if (!strcmp(arg, "-l")) {
            if (++i >= argc) die("missing argument for -l");
            PUSH_ITEM(1, argv[i]);
        } else if (!strncmp(arg, "-l", 2) && arg[2]) {
            PUSH_ITEM(1, arg + 2);
        } else if (!strcmp(arg, "-e") || !strcmp(arg, "--entry")) {
            if (++i >= argc) die("missing argument for -e");
            entry_name = argv[i];
        } else if (!strncmp(arg, "-e", 2) && arg[2]) {
            entry_name = arg + 2;
        } else if (!strncmp(arg, "--entry=", 8)) {
            entry_name = arg + 8;
        } else if (!strcmp(arg, "-s") || !strcmp(arg, "--strip-all")) {
            strip = 1;
        } else if (!strncmp(arg, "--image-base=", 13)) {
            image_base = parse_number(arg + 13, "--image-base");
        } else if (!strcmp(arg, "--image-base")) {
            if (++i >= argc) die("missing argument for --image-base");
            image_base = parse_number(argv[i], "--image-base");
        } else if (!strncmp(arg, "-Ttext-segment=", 15)) {
            image_base = parse_number(arg + 15, "-Ttext-segment");
        } else if (!strcmp(arg, "-Ttext-segment")) {
            if (++i >= argc) die("missing argument for -Ttext-segment");
            image_base = parse_number(argv[i], "-Ttext-segment");
        } else if (!strncmp(arg, "-Ttext=", 7)) {
            image_base = parse_number(arg + 7, "-Ttext");
        } else if (!strcmp(arg, "-static") || !strcmp(arg, "--no-undefined") ||
                   !strcmp(arg, "--eh-frame-hdr") || !strcmp(arg, "--start-group") ||
                   !strcmp(arg, "--end-group") || !strcmp(arg, "-(") ||
                   !strcmp(arg, "-)") || !strcmp(arg, "--gc-sections") ||
                   !strncmp(arg, "--build-id", 10)) {
        } else if (!strcmp(arg, "-z")) {
            if (++i >= argc) die("missing argument for -z");
        } else if (!strncmp(arg, "-z", 2) && arg[2]) {
        } else if (!strcmp(arg, "-m")) {
            if (++i >= argc) die("missing argument for -m");
        } else if (!strncmp(arg, "-m", 2) && arg[2]) {
        } else if (!strcmp(arg, "-shared") || !strcmp(arg, "--shared") ||
                   !strcmp(arg, "-pie") || !strcmp(arg, "--pie")) {
            die("shared libraries and PIE output are not supported");
        } else if (arg[0] == '-' && arg[1]) {
            fprintf(stderr, "ld: unknown option %s\n", arg);
            if (output_explicit && output_path) remove(output_path);
            return 1;
        } else {
            PUSH_ITEM(0, arg);
        }
    }
    #undef PUSH_ITEM
    #undef PUSH_DIR
    if (nitems == 0) die("no input files");
    if (image_base == 0 || (image_base & (PAGE_SIZE - 1)))
        die("image base must be a nonzero page-aligned address");
    int entry_is_number = entry_name[0] >= '0' && entry_name[0] <= '9';
    if (!entry_is_number) {
        struct gsym *g = gsym_lookup(entry_name, 1);
        g->undef_strong = 1;
        g->undef_ref = "entry point";
    }
    for (int i = 0; i < nitems; i++) {
        if (!items[i].is_library) {
            add_input_file(items[i].arg);
            continue;
        }
        char *found = NULL;
        for (int d = 0; d < ndirs && !found; d++) {
            size_t len = strlen(search_dirs[d]) + strlen(items[i].arg) + 16;
            char *candidate = xmalloc(len);
            snprintf(candidate, len, "%s/lib%s.a", search_dirs[d], items[i].arg);
            FILE *probe = fopen(candidate, "rb");
            if (probe) {
                fclose(probe);
                found = candidate;
            } else {
                free(candidate);
            }
        }
        if (!found) {
            fprintf(stderr, "ld: cannot find -l%s\n", items[i].arg);
            if (output_explicit && output_path) remove(output_path);
            return 1;
        }
        add_input_file(found);
    }
    extract_archives();
    if (nincluded == 0) die("no objects were linked");
    check_undefined();
    layout(64 + 3 * 56);
    uint64_t entry;
    if (entry_is_number) {
        entry = parse_number(entry_name, "-e");
    } else {
        struct gsym *g = gsym_lookup(entry_name, 0);
        entry = gsym_value(g, "entry point");
    }
    write_output(entry, strip);
    return 0;
}
