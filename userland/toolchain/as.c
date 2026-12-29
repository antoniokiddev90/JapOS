#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SHT_PROGBITS 1
#define SHT_NOBITS 8
#define SHF_WRITE 1
#define SHF_ALLOC 2
#define SHF_EXECINSTR 4
#define SHF_TLS 1024
#define STB_LOCAL 0
#define STB_GLOBAL 1
#define STB_WEAK 2
#define STT_NOTYPE 0
#define STT_OBJECT 1
#define STT_FUNC 2
#define STT_SECTION 3
#define SHN_UNDEF 0
#define SHN_ABS 0xfff1
#define SHN_COMMON 0xfff2
#define R_64 1
#define R_PC32 2
#define R_GOT32 3
#define R_PLT32 4
#define R_32S 11
#define R_TLSGD 19
#define R_TPOFF32 23
#define R_GOTPCRELX 41

typedef struct {
    unsigned char *data;
    size_t len;
    size_t cap;
} Buf;

typedef struct {
    size_t off;
    int sym;
    int type;
    int64_t addend;
} Reloc;

typedef struct {
    char *name;
    int type;
    uint64_t flags;
    uint64_t align;
    Buf data;
    size_t size;
    size_t off;
    Reloc *relocs;
    int nrel;
    int caprel;
    int index;
    size_t file_off;
    int symtab_index;
} Section;

typedef struct {
    char *name;
    int bind;
    int bind_explicit;
    int type;
    int section;
    uint64_t value;
    uint64_t size;
    int defined;
    int is_common;
    uint64_t common_size;
    uint64_t common_align;
    int symtab_index;
} Symbol;

typedef struct {
    int digit;
    int section;
    uint64_t value;
    long seq;
} NumericLabel;

enum { OP_NONE, OP_REG, OP_IMM, OP_MEM, OP_LABEL };
enum { RK_GP, RK_XMM, RK_ST, RK_SEG, RK_RIP };

typedef struct {
    int kind;
    int reg;
    int regsize;
    int regkind;
    int high_byte;
    uint64_t imm;
    int imm_sym;
    int imm_kind;
    int base;
    int index;
    int scale;
    int64_t disp;
    int disp_sym;
    int disp_reloc;
    int seg;
    int star;
    char *label;
    int numeric;
    int numeric_dir;
} Operand;

static const char *input_name;
static int cur_line;
static int pass;
static long seq_counter;
static Section *sections;
static int nsections;
static int capsections;
static int cur_section;
static Symbol *symbols;
static int nsymbols;
static int capsymbols;
static int *sym_hash;
static int sym_hash_size;
static NumericLabel *numeric_labels;
static int nnumeric;
static int capnumeric;
static int pend_lock;
static int pend_rep;
static int pend_repne;
static int pend_data16;
static int pend_rex64;

static void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "as: %s:%d: ", input_name, cur_line);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(1);
}

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) die("out of memory");
    return p;
}

static void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) die("out of memory");
    return q;
}

static char *xstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = xmalloc(n);
    memcpy(p, s, n);
    return p;
}

static char *xstrndup(const char *s, size_t n) {
    char *p = xmalloc(n + 1);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

static void buf_reserve(Buf *b, size_t need) {
    if (b->cap >= need) return;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < need) cap *= 2;
    b->data = xrealloc(b->data, cap);
    memset(b->data + b->cap, 0, cap - b->cap);
    b->cap = cap;
}

static void buf_put(Buf *b, unsigned char v) {
    buf_reserve(b, b->len + 1);
    b->data[b->len++] = v;
}

static void buf_putn(Buf *b, const void *p, size_t n) {
    buf_reserve(b, b->len + n);
    memcpy(b->data + b->len, p, n);
    b->len += n;
}

static void buf_u16(Buf *b, uint64_t v) {
    buf_put(b, v & 0xff);
    buf_put(b, (v >> 8) & 0xff);
}

static void buf_u32(Buf *b, uint64_t v) {
    buf_u16(b, v & 0xffff);
    buf_u16(b, (v >> 16) & 0xffff);
}

static void buf_u64(Buf *b, uint64_t v) {
    buf_u32(b, v & 0xffffffffULL);
    buf_u32(b, v >> 32);
}

static void buf_pad_to(Buf *b, size_t off) {
    while (b->len < off) buf_put(b, 0);
}

static uint64_t align_up(uint64_t v, uint64_t a) {
    if (a <= 1) return v;
    return (v + a - 1) / a * a;
}

static int get_section(const char *name, int type, uint64_t flags) {
    for (int i = 0; i < nsections; i++) {
        if (!strcmp(sections[i].name, name)) return i;
    }
    if (nsections == capsections) {
        capsections = capsections ? capsections * 2 : 16;
        sections = xrealloc(sections, capsections * sizeof(Section));
    }
    Section *s = &sections[nsections];
    memset(s, 0, sizeof(*s));
    s->name = xstrdup(name);
    s->type = type;
    s->flags = flags;
    s->align = 1;
    s->symtab_index = -1;
    return nsections++;
}

static unsigned hash_name(const char *s) {
    unsigned h = 2166136261U;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 16777619U;
    }
    return h;
}

static void sym_hash_grow(void) {
    int nsize = sym_hash_size ? sym_hash_size * 2 : 1024;
    int *table = xmalloc(nsize * sizeof(int));
    for (int i = 0; i < nsize; i++) table[i] = -1;
    for (int i = 0; i < nsymbols; i++) {
        unsigned h = hash_name(symbols[i].name) & (nsize - 1);
        while (table[h] >= 0) h = (h + 1) & (nsize - 1);
        table[h] = i;
    }
    free(sym_hash);
    sym_hash = table;
    sym_hash_size = nsize;
}

static int get_symbol(const char *name) {
    if (!sym_hash_size || nsymbols * 2 >= sym_hash_size) sym_hash_grow();
    unsigned h = hash_name(name) & (sym_hash_size - 1);
    while (sym_hash[h] >= 0) {
        if (!strcmp(symbols[sym_hash[h]].name, name)) return sym_hash[h];
        h = (h + 1) & (sym_hash_size - 1);
    }
    if (nsymbols == capsymbols) {
        capsymbols = capsymbols ? capsymbols * 2 : 256;
        symbols = xrealloc(symbols, capsymbols * sizeof(Symbol));
    }
    Symbol *s = &symbols[nsymbols];
    memset(s, 0, sizeof(*s));
    s->name = xstrdup(name);
    s->bind = STB_GLOBAL;
    s->section = -1;
    s->symtab_index = -1;
    sym_hash[h] = nsymbols;
    return nsymbols++;
}

static void add_reloc(int type, int sym, int64_t addend) {
    if (pass != 2) return;
    Section *s = &sections[cur_section];
    if (s->nrel == s->caprel) {
        s->caprel = s->caprel ? s->caprel * 2 : 64;
        s->relocs = xrealloc(s->relocs, s->caprel * sizeof(Reloc));
    }
    Reloc *r = &s->relocs[s->nrel++];
    r->off = s->off;
    r->sym = sym;
    r->type = type;
    r->addend = addend;
}

static void emit_byte(unsigned char v) {
    Section *s = &sections[cur_section];
    if (pass == 2 && s->type != SHT_NOBITS) {
        buf_reserve(&s->data, s->off + 1);
        if (s->data.len < s->off + 1) s->data.len = s->off + 1;
        s->data.data[s->off] = v;
    }
    s->off++;
    if (s->off > s->size) s->size = s->off;
}

static void emit_bytes(const unsigned char *p, int n) {
    for (int i = 0; i < n; i++) emit_byte(p[i]);
}

static void emit_u16(uint64_t v) {
    emit_byte(v & 0xff);
    emit_byte((v >> 8) & 0xff);
}

static void emit_u32(uint64_t v) {
    emit_u16(v & 0xffff);
    emit_u16((v >> 16) & 0xffff);
}

static void emit_u64(uint64_t v) {
    emit_u32(v & 0xffffffffULL);
    emit_u32(v >> 32);
}

static void emit_imm_field(uint64_t v, int bytes, const Operand *op) {
    if (op && op->imm_sym >= 0) {
        int type = R_32S;
        if (op->imm_kind == 2) type = R_TPOFF32;
        else if (bytes == 8) type = R_64;
        else if (bytes == 4) type = R_32S;
        else die("symbolic immediate does not fit in %d bytes", bytes);
        add_reloc(type, op->imm_sym, (int64_t)op->imm);
        v = 0;
    }
    if (bytes == 1) emit_byte(v & 0xff);
    else if (bytes == 2) emit_u16(v);
    else if (bytes == 4) emit_u32(v);
    else if (bytes == 8) emit_u64(v);
    else die("internal immediate size %d", bytes);
}

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) *--end = 0;
    return s;
}

static int ident_start(int c) {
    return isalpha(c) || c == '_' || c == '.' || c == '$';
}

static int ident_char(int c) {
    return isalnum(c) || c == '_' || c == '.' || c == '$';
}

static const char *reg64_names[] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                                    "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
static const char *reg32_names[] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
                                    "r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"};
static const char *reg16_names[] = {"ax", "cx", "dx", "bx", "sp", "bp", "si", "di",
                                    "r8w", "r9w", "r10w", "r11w", "r12w", "r13w", "r14w", "r15w"};
static const char *reg8_names[] = {"al", "cl", "dl", "bl", "spl", "bpl", "sil", "dil",
                                   "r8b", "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b"};
static const char *reg8_high_names[] = {"ah", "ch", "dh", "bh"};

static int parse_register(const char *name, Operand *op) {
    op->kind = OP_REG;
    op->regkind = RK_GP;
    op->high_byte = 0;
    for (int i = 0; i < 16; i++) {
        if (!strcmp(name, reg64_names[i])) { op->reg = i; op->regsize = 8; return 1; }
        if (!strcmp(name, reg32_names[i])) { op->reg = i; op->regsize = 4; return 1; }
        if (!strcmp(name, reg16_names[i])) { op->reg = i; op->regsize = 2; return 1; }
        if (!strcmp(name, reg8_names[i])) { op->reg = i; op->regsize = 1; return 1; }
    }
    for (int i = 0; i < 4; i++) {
        if (!strcmp(name, reg8_high_names[i])) {
            op->reg = i + 4;
            op->regsize = 1;
            op->high_byte = 1;
            return 1;
        }
    }
    if (name[0] == 'x' && name[1] == 'm' && name[2] == 'm' && isdigit((unsigned char)name[3])) {
        char *end;
        long n = strtol(name + 3, &end, 10);
        if (!*end && n >= 0 && n < 16) {
            op->reg = (int)n;
            op->regsize = 16;
            op->regkind = RK_XMM;
            return 1;
        }
    }
    if (!strcmp(name, "rip") || !strcmp(name, "eip")) {
        op->reg = 5;
        op->regsize = 8;
        op->regkind = RK_RIP;
        return 1;
    }
    if (!strcmp(name, "st")) {
        op->reg = 0;
        op->regsize = 10;
        op->regkind = RK_ST;
        return 1;
    }
    static const char *seg_names[] = {"es", "cs", "ss", "ds", "fs", "gs"};
    for (int i = 0; i < 6; i++) {
        if (!strcmp(name, seg_names[i])) {
            op->reg = i;
            op->regsize = 2;
            op->regkind = RK_SEG;
            return 1;
        }
    }
    return 0;
}

static int parse_number(const char *s, uint64_t *out, const char **rest) {
    if (!*s) return 0;
    char *end;
    if (s[0] == '-' || s[0] == '+') {
        long long v = strtoll(s, &end, 0);
        if (end == s) return 0;
        *out = (uint64_t)v;
    } else {
        unsigned long long v = strtoull(s, &end, 0);
        if (end == s) return 0;
        *out = v;
    }
    if (rest) *rest = end;
    return 1;
}

static void parse_expr(const char *s, Operand *op, int for_imm) {
    while (isspace((unsigned char)*s)) s++;
    op->imm = 0;
    op->imm_sym = -1;
    op->imm_kind = 0;
    op->disp = 0;
    op->disp_sym = -1;
    op->disp_reloc = 0;
    if (!*s) return;
    if (ident_start((unsigned char)*s) && !(isdigit((unsigned char)*s))) {
        const char *start = s;
        while (ident_char((unsigned char)*s)) s++;
        char *name = xstrndup(start, s - start);
        int sym = get_symbol(name);
        free(name);
        int reloc = R_PC32;
        int imm_kind = 1;
        if (*s == '@') {
            s++;
            const char *rstart = s;
            while (isalnum((unsigned char)*s)) s++;
            char *rname = xstrndup(rstart, s - rstart);
            if (!strcmp(rname, "GOTPCREL")) reloc = R_GOTPCRELX;
            else if (!strcmp(rname, "tlsgd")) reloc = R_TLSGD;
            else if (!strcmp(rname, "tpoff")) { reloc = R_TPOFF32; imm_kind = 2; }
            else if (!strcmp(rname, "PLT")) reloc = R_PLT32;
            else if (!strcmp(rname, "GOT")) reloc = R_GOT32;
            else die("unsupported symbol suffix @%s", rname);
            free(rname);
        }
        int64_t addend = 0;
        if (*s == '+' || *s == '-') {
            uint64_t v;
            const char *rest;
            if (!parse_number(s, &v, &rest)) die("bad addend in expression '%s'", start);
            addend = (int64_t)v;
            s = rest;
        }
        while (isspace((unsigned char)*s)) s++;
        if (*s) die("trailing characters in expression '%s'", start);
        if (for_imm) {
            op->imm_sym = sym;
            op->imm_kind = imm_kind;
            op->imm = (uint64_t)addend;
        } else {
            op->disp_sym = sym;
            op->disp_reloc = reloc;
            op->disp = addend;
        }
        return;
    }
    uint64_t v;
    const char *rest;
    if (!parse_number(s, &v, &rest)) die("bad expression '%s'", s);
    while (isspace((unsigned char)*rest)) rest++;
    if (*rest) die("trailing characters in expression '%s'", s);
    if (for_imm) op->imm = v;
    else op->disp = (int64_t)v;
}

static void parse_operand(char *text, Operand *op) {
    memset(op, 0, sizeof(*op));
    op->kind = OP_NONE;
    op->base = -1;
    op->index = -1;
    op->scale = 1;
    op->imm_sym = -1;
    op->disp_sym = -1;
    op->seg = -1;
    op->numeric = -1;
    char *s = trim(text);
    if (!*s) die("empty operand");
    if (*s == '*') {
        op->star = 1;
        s = trim(s + 1);
    }
    if (*s == '$') {
        op->kind = OP_IMM;
        parse_expr(s + 1, op, 1);
        return;
    }
    if (*s == '%') {
        char *colon = strchr(s, ':');
        char *paren = strchr(s, '(');
        if (colon && (!paren || colon < paren)) {
            char *segname = xstrndup(s + 1, colon - (s + 1));
            Operand segop;
            memset(&segop, 0, sizeof(segop));
            if (!parse_register(segname, &segop) || segop.regkind != RK_SEG)
                die("bad segment register %%%s", segname);
            int seg = segop.reg;
            free(segname);
            parse_operand(colon + 1, op);
            if (op->kind == OP_IMM) die("bad segment operand");
            if (op->kind == OP_LABEL) {
                Operand mem;
                memset(&mem, 0, sizeof(mem));
                mem.kind = OP_MEM;
                mem.base = -1;
                mem.index = -1;
                mem.scale = 1;
                mem.disp_sym = get_symbol(op->label);
                mem.disp_reloc = R_32S;
                mem.seg = seg;
                *op = mem;
                return;
            }
            if (op->kind != OP_MEM) {
                if (op->kind == OP_REG) die("segment override needs a memory operand");
                Operand mem;
                memset(&mem, 0, sizeof(mem));
                mem.kind = OP_MEM;
                mem.base = -1;
                mem.index = -1;
                mem.scale = 1;
                mem.disp = (int64_t)op->imm;
                mem.disp_sym = -1;
                mem.seg = seg;
                *op = mem;
                return;
            }
            op->seg = seg;
            return;
        }
        if (!strncmp(s, "%st(", 4)) {
            char *end;
            long n = strtol(s + 4, &end, 10);
            if (end[0] != ')' || end[1] != 0 || n < 0 || n > 7) die("bad x87 register '%s'", s);
            op->kind = OP_REG;
            op->regkind = RK_ST;
            op->reg = (int)n;
            op->regsize = 10;
            return;
        }
        if (!parse_register(s + 1, op)) die("unknown register '%s'", s);
        return;
    }
    char *open = strchr(s, '(');
    if (open) {
        char *close = strrchr(s, ')');
        if (!close || close[1] != 0) die("bad memory operand '%s'", s);
        op->kind = OP_MEM;
        char *disp_text = xstrndup(s, open - s);
        char *disp_trim = trim(disp_text);
        if (*disp_trim) parse_expr(disp_trim, op, 0);
        free(disp_text);
        char *inside = xstrndup(open + 1, close - open - 1);
        char *parts[3];
        int nparts = 0;
        char *p = inside;
        while (1) {
            if (nparts >= 3) die("bad memory operand '%s'", s);
            char *comma = strchr(p, ',');
            if (comma) *comma = 0;
            parts[nparts++] = trim(p);
            if (!comma) break;
            p = comma + 1;
        }
        if (nparts >= 1 && *parts[0]) {
            if (parts[0][0] != '%') die("bad base register in '%s'", s);
            Operand reg;
            memset(&reg, 0, sizeof(reg));
            if (!parse_register(parts[0] + 1, &reg)) die("unknown register '%s'", parts[0]);
            if (reg.regkind == RK_RIP) {
                op->base = -2;
                if (op->disp_sym >= 0 && op->disp_reloc == R_PC32) {
                } else if (op->disp_sym < 0) {
                    die("RIP-relative operand needs a symbol");
                }
            } else if (reg.regkind == RK_GP && reg.regsize == 8) {
                op->base = reg.reg;
            } else die("base register must be 64-bit in '%s'", s);
        }
        if (nparts >= 2 && *parts[1]) {
            if (parts[1][0] != '%') die("bad index register in '%s'", s);
            Operand reg;
            memset(&reg, 0, sizeof(reg));
            if (!parse_register(parts[1] + 1, &reg) || reg.regkind != RK_GP || reg.regsize != 8)
                die("index register must be 64-bit in '%s'", s);
            if (reg.reg == 4) die("%%rsp cannot be an index register");
            op->index = reg.reg;
        }
        if (nparts >= 3 && *parts[2]) {
            uint64_t v;
            if (!parse_number(parts[2], &v, NULL) || !(v == 1 || v == 2 || v == 4 || v == 8))
                die("bad scale in '%s'", s);
            op->scale = (int)v;
        }
        free(inside);
        if (op->base == -2 && op->index >= 0) die("RIP-relative operand cannot have an index");
        return;
    }
    if (isdigit((unsigned char)s[0]) && (s[1] == 'f' || s[1] == 'b') && s[2] == 0) {
        op->kind = OP_LABEL;
        op->numeric = s[0] - '0';
        op->numeric_dir = s[1];
        return;
    }
    if (ident_start((unsigned char)*s)) {
        const char *p = s;
        while (ident_char((unsigned char)*p)) p++;
        if (*p == '@' || *p == '+' || *p == '-' || *p == 0) {
            op->kind = OP_LABEL;
            Operand expr;
            memset(&expr, 0, sizeof(expr));
            parse_expr(s, &expr, 0);
            op->disp_sym = expr.disp_sym;
            op->disp_reloc = expr.disp_reloc;
            op->disp = expr.disp;
            op->label = xstrdup(symbols[expr.disp_sym].name);
            return;
        }
        die("bad operand '%s'", s);
    }
    uint64_t v;
    const char *rest;
    if (parse_number(s, &v, &rest) && !*trim((char *)rest)) {
        op->kind = OP_MEM;
        op->disp = (int64_t)v;
        return;
    }
    die("bad operand '%s'", s);
}

static int split_operands(char *text, Operand *ops, int max_ops) {
    char *s = trim(text);
    if (!*s) return 0;
    int count = 0;
    int depth = 0;
    char *start = s;
    for (char *p = s;; p++) {
        if (*p == '(') depth++;
        else if (*p == ')') depth--;
        if ((*p == ',' && depth == 0) || *p == 0) {
            int last = *p == 0;
            *p = 0;
            if (count >= max_ops) die("too many operands");
            parse_operand(start, &ops[count++]);
            if (last) break;
            start = p + 1;
        }
    }
    return count;
}

static int fits_i8(int64_t v) { return v >= -128 && v <= 127; }
static int fits_i32(int64_t v) { return v >= -2147483648LL && v <= 2147483647LL; }
static int imm_fits_i8(const Operand *op) {
    return op->imm_sym < 0 && fits_i8((int64_t)op->imm);
}
static int imm_fits_i32(const Operand *op) {
    return op->imm_sym < 0 && fits_i32((int64_t)op->imm);
}

static void emit_prefixes(int mandatory, const Operand *mem) {
    if (pend_lock) emit_byte(0xf0);
    if (pend_rep) emit_byte(0xf3);
    if (pend_repne) emit_byte(0xf2);
    if (pend_data16) emit_byte(0x66);
    if (mandatory) emit_byte((unsigned char)mandatory);
    if (mem && mem->kind == OP_MEM && mem->seg >= 0) {
        static const unsigned char seg_prefix[] = {0x26, 0x2e, 0x36, 0x3e, 0x64, 0x65};
        emit_byte(seg_prefix[mem->seg]);
    }
    pend_lock = pend_rep = pend_repne = pend_data16 = 0;
}

static void check_high_byte(const Operand *op, int rex_needed) {
    if (op && op->kind == OP_REG && op->high_byte && rex_needed)
        die("high byte register cannot be used with a REX prefix");
}

static void emit_rex(int w, int r, int x, int b, const Operand *byte_reg) {
    int need = w || r || x || b || pend_rex64;
    if (byte_reg && byte_reg->kind == OP_REG && byte_reg->regsize == 1 && !byte_reg->high_byte &&
        byte_reg->reg >= 4 && byte_reg->reg <= 7)
        need = 1;
    check_high_byte(byte_reg, need);
    if (need) emit_byte(0x40 | (w ? 8 : 0) | (r ? 4 : 0) | (x ? 2 : 0) | (b ? 1 : 0));
    pend_rex64 = 0;
}

static int scale_bits(int scale) {
    if (scale == 1) return 0;
    if (scale == 2) return 1;
    if (scale == 4) return 2;
    return 3;
}

static void emit_modrm(int reg_field, const Operand *rm) {
    int reg_bits = reg_field & 7;
    if (rm->kind == OP_REG) {
        emit_byte(0xc0 | (reg_bits << 3) | (rm->reg & 7));
        return;
    }
    if (rm->kind == OP_LABEL) {
        Operand mem;
        memset(&mem, 0, sizeof(mem));
        mem.kind = OP_MEM;
        mem.base = -1;
        mem.index = -1;
        mem.scale = 1;
        mem.disp = rm->disp;
        mem.disp_sym = rm->disp_sym;
        mem.disp_reloc = R_32S;
        mem.seg = rm->seg;
        emit_modrm(reg_field, &mem);
        return;
    }
    if (rm->kind != OP_MEM) die("expected a register or memory operand");
    if (rm->base == -2) {
        emit_byte((reg_bits << 3) | 5);
        if (rm->disp_sym >= 0) {
            int type = rm->disp_reloc ? rm->disp_reloc : R_PC32;
            add_reloc(type, rm->disp_sym, rm->disp - 4);
        }
        emit_u32(0);
        return;
    }
    int base = rm->base;
    int index = rm->index;
    if (base < 0 && index < 0) {
        emit_byte((reg_bits << 3) | 4);
        emit_byte(0x25);
        if (rm->disp_sym >= 0) add_reloc(R_32S, rm->disp_sym, rm->disp);
        emit_u32((uint64_t)rm->disp);
        return;
    }
    int need_sib = index >= 0 || (base >= 0 && (base & 7) == 4);
    int mod = 0;
    int disp_bytes = 0;
    if (base < 0) {
        mod = 0;
        disp_bytes = 4;
    } else if (rm->disp_sym >= 0) {
        die("symbolic displacement with a base register is not supported");
    } else if (rm->disp == 0 && (base & 7) != 5) {
        mod = 0;
        disp_bytes = 0;
    } else if (fits_i8(rm->disp)) {
        mod = 1;
        disp_bytes = 1;
    } else {
        mod = 2;
        disp_bytes = 4;
    }
    if (need_sib) {
        emit_byte((mod << 6) | (reg_bits << 3) | 4);
        int index_bits = index >= 0 ? (index & 7) : 4;
        int base_bits = base >= 0 ? (base & 7) : 5;
        emit_byte((scale_bits(rm->scale) << 6) | (index_bits << 3) | base_bits);
    } else {
        emit_byte((mod << 6) | (reg_bits << 3) | (base & 7));
    }
    if (disp_bytes == 1) emit_byte((unsigned char)rm->disp);
    else if (disp_bytes == 4) {
        if (base < 0 && rm->disp_sym >= 0) add_reloc(R_32S, rm->disp_sym, rm->disp);
        emit_u32((uint64_t)rm->disp);
    }
}

static void emit_rrm(int mandatory, int rex_w, const unsigned char *opcode, int opcode_len,
                     int reg_field, const Operand *rm, const Operand *byte_reg) {
    emit_prefixes(mandatory, rm);
    int r = reg_field >= 8;
    int x = rm->kind == OP_MEM && rm->index >= 8;
    int b = (rm->kind == OP_REG && rm->reg >= 8) ||
            (rm->kind == OP_MEM && rm->base >= 8);
    emit_rex(rex_w, r, x, b, byte_reg);
    emit_bytes(opcode, opcode_len);
    emit_modrm(reg_field, rm);
}

static int operand_size(const Operand *a, const Operand *b, int suffix_size) {
    if (a && a->kind == OP_REG && a->regkind == RK_GP) return a->regsize;
    if (b && b->kind == OP_REG && b->regkind == RK_GP) return b->regsize;
    if (suffix_size) return suffix_size;
    return 0;
}

static void require_gp(const Operand *op, const char *what) {
    if (op->kind != OP_REG || op->regkind != RK_GP) die("expected a general register for %s", what);
}

static void require_rm(const Operand *op, const char *what) {
    if (op->kind != OP_REG && op->kind != OP_MEM && op->kind != OP_LABEL)
        die("expected a register or memory operand for %s", what);
    if (op->kind == OP_REG && op->regkind != RK_GP)
        die("expected a general register or memory operand for %s", what);
}

static void emit_branch_target(const Operand *op, long seq) {
    Section *s = &sections[cur_section];
    size_t field_off = s->off;
    if (op->numeric >= 0) {
        NumericLabel *best = NULL;
        for (int i = 0; i < nnumeric; i++) {
            NumericLabel *nl = &numeric_labels[i];
            if (nl->digit != op->numeric) continue;
            if (op->numeric_dir == 'f' && nl->seq > seq) {
                if (!best || nl->seq < best->seq) best = nl;
            }
            if (op->numeric_dir == 'b' && nl->seq < seq) {
                if (!best || nl->seq > best->seq) best = nl;
            }
        }
        if (pass == 2 && !best) die("undefined numeric label %d%c", op->numeric, op->numeric_dir);
        if (best && best->section != cur_section) die("numeric label is in another section");
        int64_t rel = best ? (int64_t)best->value - (int64_t)(field_off + 4) : 0;
        emit_u32((uint64_t)rel);
        return;
    }
    if (op->kind != OP_LABEL) die("branch target must be a label");
    Symbol *sym = &symbols[op->disp_sym];
    if (sym->defined && !sym->is_common && sym->section == cur_section) {
        int64_t rel = (int64_t)sym->value - (int64_t)(field_off + 4) + op->disp;
        emit_u32((uint64_t)rel);
        return;
    }
    int type = op->disp_reloc == R_PLT32 ? R_PLT32 : R_PC32;
    add_reloc(type, op->disp_sym, op->disp - 4);
    emit_u32(0);
}

static int condition_code(const char *s) {
    static const char *names[] = {"o", "no", "b", "ae", "e", "ne", "be", "a",
                                  "s", "ns", "p", "np", "l", "ge", "le", "g"};
    static const char *aliases[] = {"c", "nc", "z", "nz", "na", "nae", "nb", "nbe",
                                    "nge", "nl", "ng", "nle", "pe", "po", NULL};
    static const int alias_codes[] = {2, 3, 4, 5, 6, 2, 3, 7, 12, 13, 14, 15, 10, 11};
    for (int i = 0; i < 16; i++) if (!strcmp(s, names[i])) return i;
    for (int i = 0; aliases[i]; i++) if (!strcmp(s, aliases[i])) return alias_codes[i];
    return -1;
}

static int alu_index(const char *m) {
    static const char *names[] = {"add", "or", "adc", "sbb", "and", "sub", "xor", "cmp"};
    for (int i = 0; i < 8; i++) if (!strcmp(m, names[i])) return i;
    return -1;
}

static void encode_mov(Operand *ops, int n, int suffix_size) {
    if (n != 2) die("mov needs two operands");
    Operand *src = &ops[0];
    Operand *dst = &ops[1];
    if (src->kind == OP_REG && src->regkind == RK_XMM && dst->kind == OP_REG && dst->regkind == RK_GP) {
        if (dst->regsize != 4 && dst->regsize != 8) die("bad mov from xmm register");
        unsigned char op[] = {0x0f, 0x7e};
        emit_rrm(0x66, dst->regsize == 8, op, 2, src->reg, dst, NULL);
        return;
    }
    if (dst->kind == OP_REG && dst->regkind == RK_XMM && src->kind == OP_REG && src->regkind == RK_GP) {
        if (src->regsize != 4 && src->regsize != 8) die("bad mov to xmm register");
        unsigned char op[] = {0x0f, 0x6e};
        emit_rrm(0x66, src->regsize == 8, op, 2, dst->reg, src, NULL);
        return;
    }
    if (src->kind == OP_REG && src->regkind == RK_SEG) {
        require_rm(dst, "mov segment");
        unsigned char op[] = {0x8c};
        emit_rrm(0, dst->kind == OP_REG && dst->regsize == 8, op, 1, src->reg, dst, NULL);
        return;
    }
    if (dst->kind == OP_REG && dst->regkind == RK_SEG) {
        require_rm(src, "mov segment");
        unsigned char op[] = {0x8e};
        emit_rrm(0, 0, op, 1, dst->reg, src, NULL);
        return;
    }
    int size = operand_size(src, dst, suffix_size);
    if (!size) die("cannot determine mov operand size");
    if (src->kind == OP_IMM) {
        require_rm(dst, "mov destination");
        if (dst->kind == OP_REG) {
            if (size == 1) {
                emit_prefixes(0, NULL);
                emit_rex(0, 0, 0, dst->reg >= 8, dst);
                emit_byte(0xb0 + (dst->reg & 7));
                emit_imm_field(src->imm, 1, src);
            } else if (size == 2) {
                emit_prefixes(0x66, NULL);
                emit_rex(0, 0, 0, dst->reg >= 8, NULL);
                emit_byte(0xb8 + (dst->reg & 7));
                emit_imm_field(src->imm, 2, src);
            } else if (size == 4) {
                emit_prefixes(0, NULL);
                emit_rex(0, 0, 0, dst->reg >= 8, NULL);
                emit_byte(0xb8 + (dst->reg & 7));
                emit_imm_field(src->imm, 4, src);
            } else if (src->imm_sym >= 0 || !imm_fits_i32(src)) {
                emit_prefixes(0, NULL);
                emit_rex(1, 0, 0, dst->reg >= 8, NULL);
                emit_byte(0xb8 + (dst->reg & 7));
                emit_imm_field(src->imm, 8, src);
            } else {
                unsigned char op[] = {0xc7};
                emit_rrm(0, 1, op, 1, 0, dst, NULL);
                emit_imm_field(src->imm, 4, src);
            }
            return;
        }
        unsigned char op[] = {(unsigned char)(size == 1 ? 0xc6 : 0xc7)};
        emit_rrm(size == 2 ? 0x66 : 0, size == 8, op, 1, 0, dst, NULL);
        emit_imm_field(src->imm, size == 8 ? 4 : size, src);
        return;
    }
    require_rm(src, "mov source");
    require_rm(dst, "mov destination");
    if (src->kind == OP_REG && dst->kind != OP_REG) {
        unsigned char op[] = {(unsigned char)(size == 1 ? 0x88 : 0x89)};
        emit_rrm(size == 2 ? 0x66 : 0, size == 8, op, 1, src->reg, dst, size == 1 ? src : NULL);
    } else if (dst->kind == OP_REG) {
        unsigned char op[] = {(unsigned char)(size == 1 ? 0x8a : 0x8b)};
        emit_rrm(size == 2 ? 0x66 : 0, size == 8, op, 1, dst->reg, src, size == 1 ? dst : NULL);
    } else die("mov cannot move memory to memory");
}

static void encode_extend(const char *m, Operand *ops, int n) {
    if (n != 2) die("%s needs two operands", m);
    Operand *src = &ops[0];
    Operand *dst = &ops[1];
    require_gp(dst, m);
    require_rm(src, m);
    int src_size = 0;
    int sign = 0;
    if (!strcmp(m, "movsbl") || !strcmp(m, "movsbq") || !strcmp(m, "movsbw")) { src_size = 1; sign = 1; }
    else if (!strcmp(m, "movswl") || !strcmp(m, "movswq")) { src_size = 2; sign = 1; }
    else if (!strcmp(m, "movzbl") || !strcmp(m, "movzbq") || !strcmp(m, "movzbw")) { src_size = 1; sign = 0; }
    else if (!strcmp(m, "movzwl") || !strcmp(m, "movzwq")) { src_size = 2; sign = 0; }
    else if (!strcmp(m, "movzb")) { src_size = 1; sign = 0; }
    else if (!strcmp(m, "movzw")) { src_size = 2; sign = 0; }
    else if (!strcmp(m, "movsb")) { src_size = 1; sign = 1; }
    else if (!strcmp(m, "movsw")) { src_size = 2; sign = 1; }
    else if (!strcmp(m, "movzx") || !strcmp(m, "movsx")) {
        sign = m[3] == 's';
        if (src->kind == OP_REG) src_size = src->regsize;
        else die("%s from memory needs a size suffix", m);
    } else if (!strcmp(m, "movsxd")) {
        src_size = 4;
        sign = 1;
        unsigned char op[] = {0x63};
        emit_rrm(dst->regsize == 2 ? 0x66 : 0, dst->regsize == 8, op, 1, dst->reg, src, NULL);
        return;
    } else die("unsupported instruction '%s'", m);
    if (src_size != 1 && src_size != 2) die("bad source size for %s", m);
    unsigned char op[] = {0x0f, (unsigned char)(sign ? (src_size == 1 ? 0xbe : 0xbf)
                                                    : (src_size == 1 ? 0xb6 : 0xb7))};
    emit_rrm(dst->regsize == 2 ? 0x66 : 0, dst->regsize == 8, op, 2, dst->reg, src,
             src->kind == OP_REG && src_size == 1 ? src : NULL);
}

static void encode_alu(int idx, Operand *ops, int n, int suffix_size) {
    if (n != 2) die("arithmetic instruction needs two operands");
    Operand *src = &ops[0];
    Operand *dst = &ops[1];
    int size = operand_size(src, dst, suffix_size);
    if (!size) die("cannot determine arithmetic operand size");
    if (src->kind == OP_IMM) {
        require_rm(dst, "arithmetic destination");
        if (size == 1) {
            unsigned char op[] = {0x80};
            emit_rrm(0, 0, op, 1, idx, dst, dst->kind == OP_REG ? dst : NULL);
            emit_imm_field(src->imm, 1, src);
        } else if (imm_fits_i8(src)) {
            unsigned char op[] = {0x83};
            emit_rrm(size == 2 ? 0x66 : 0, size == 8, op, 1, idx, dst, NULL);
            emit_imm_field(src->imm, 1, src);
        } else {
            unsigned char op[] = {0x81};
            emit_rrm(size == 2 ? 0x66 : 0, size == 8, op, 1, idx, dst, NULL);
            emit_imm_field(src->imm, size == 2 ? 2 : 4, src);
        }
        return;
    }
    require_rm(src, "arithmetic source");
    require_rm(dst, "arithmetic destination");
    if (src->kind == OP_REG && dst->kind != OP_REG) {
        unsigned char op[] = {(unsigned char)(idx * 8 + (size == 1 ? 0 : 1))};
        emit_rrm(size == 2 ? 0x66 : 0, size == 8, op, 1, src->reg, dst, size == 1 ? src : NULL);
    } else if (dst->kind == OP_REG) {
        unsigned char op[] = {(unsigned char)(idx * 8 + (size == 1 ? 2 : 3))};
        emit_rrm(size == 2 ? 0x66 : 0, size == 8, op, 1, dst->reg, src, size == 1 ? dst : NULL);
    } else die("arithmetic instruction cannot use memory to memory");
}

static void encode_test(Operand *ops, int n, int suffix_size) {
    if (n != 2) die("test needs two operands");
    Operand *src = &ops[0];
    Operand *dst = &ops[1];
    int size = operand_size(src, dst, suffix_size);
    if (!size) die("cannot determine test operand size");
    if (src->kind == OP_IMM) {
        require_rm(dst, "test destination");
        unsigned char op[] = {(unsigned char)(size == 1 ? 0xf6 : 0xf7)};
        emit_rrm(size == 2 ? 0x66 : 0, size == 8, op, 1, 0, dst,
                 size == 1 && dst->kind == OP_REG ? dst : NULL);
        emit_imm_field(src->imm, size == 8 ? 4 : size, src);
        return;
    }
    require_gp(src, "test source");
    require_rm(dst, "test destination");
    unsigned char op[] = {(unsigned char)(size == 1 ? 0x84 : 0x85)};
    emit_rrm(size == 2 ? 0x66 : 0, size == 8, op, 1, src->reg, dst, size == 1 ? src : NULL);
}

static void encode_unary(const char *m, Operand *ops, int n, int suffix_size) {
    if (n != 1) die("%s needs one operand", m);
    Operand *op = &ops[0];
    require_rm(op, m);
    int size = operand_size(op, NULL, suffix_size);
    if (!size) die("cannot determine operand size for %s", m);
    int ext = 0;
    if (!strcmp(m, "inc")) ext = 0;
    else if (!strcmp(m, "dec")) ext = 1;
    else if (!strcmp(m, "not")) ext = 2;
    else if (!strcmp(m, "neg")) ext = 3;
    else if (!strcmp(m, "mul")) ext = 4;
    else if (!strcmp(m, "imul")) ext = 5;
    else if (!strcmp(m, "div")) ext = 6;
    else if (!strcmp(m, "idiv")) ext = 7;
    else die("unsupported instruction '%s'", m);
    int group = (!strcmp(m, "inc") || !strcmp(m, "dec")) ? 0xfe : 0xf6;
    unsigned char opcode[] = {(unsigned char)(size == 1 ? group : group + 1)};
    emit_rrm(size == 2 ? 0x66 : 0, size == 8, opcode, 1, ext, op,
             size == 1 && op->kind == OP_REG ? op : NULL);
}

static void encode_shift(const char *m, Operand *ops, int n, int suffix_size) {
    int ext = 0;
    if (!strcmp(m, "rol")) ext = 0;
    else if (!strcmp(m, "ror")) ext = 1;
    else if (!strcmp(m, "rcl")) ext = 2;
    else if (!strcmp(m, "rcr")) ext = 3;
    else if (!strcmp(m, "shl") || !strcmp(m, "sal")) ext = 4;
    else if (!strcmp(m, "shr")) ext = 5;
    else if (!strcmp(m, "sar")) ext = 7;
    else die("unsupported instruction '%s'", m);
    Operand *count = NULL;
    Operand *dst = NULL;
    if (n == 1) dst = &ops[0];
    else if (n == 2) { count = &ops[0]; dst = &ops[1]; }
    else die("%s needs one or two operands", m);
    require_rm(dst, m);
    int size = operand_size(dst, NULL, suffix_size);
    if (!size) die("cannot determine operand size for %s", m);
    if (!count) {
        unsigned char op[] = {(unsigned char)(size == 1 ? 0xd0 : 0xd1)};
        emit_rrm(size == 2 ? 0x66 : 0, size == 8, op, 1, ext, dst,
                 size == 1 && dst->kind == OP_REG ? dst : NULL);
    } else if (count->kind == OP_REG && count->reg == 1 && count->regsize == 1 && !count->high_byte) {
        unsigned char op[] = {(unsigned char)(size == 1 ? 0xd2 : 0xd3)};
        emit_rrm(size == 2 ? 0x66 : 0, size == 8, op, 1, ext, dst,
                 size == 1 && dst->kind == OP_REG ? dst : NULL);
    } else if (count->kind == OP_IMM) {
        unsigned char op[] = {(unsigned char)(size == 1 ? 0xc0 : 0xc1)};
        emit_rrm(size == 2 ? 0x66 : 0, size == 8, op, 1, ext, dst,
                 size == 1 && dst->kind == OP_REG ? dst : NULL);
        emit_imm_field(count->imm, 1, count);
    } else die("shift count must be an immediate or %%cl");
}

static void encode_sse(const char *m, Operand *ops, int n) {
    if (n != 2) die("%s needs two operands", m);
    Operand *src = &ops[0];
    Operand *dst = &ops[1];
    int prefix = 0;
    unsigned char opcode[2] = {0x0f, 0};
    if (!strcmp(m, "movss") || !strcmp(m, "movsd")) {
        prefix = m[4] == 's' ? 0xf3 : 0xf2;
        if (dst->kind == OP_REG && dst->regkind == RK_XMM) {
            opcode[1] = 0x10;
            emit_rrm(prefix, 0, opcode, 2, dst->reg, src, NULL);
        } else if (src->kind == OP_REG && src->regkind == RK_XMM) {
            opcode[1] = 0x11;
            emit_rrm(prefix, 0, opcode, 2, src->reg, dst, NULL);
        } else die("bad %s operands", m);
        return;
    }
    if (!strcmp(m, "movaps") || !strcmp(m, "movups") || !strcmp(m, "movapd") ||
        !strcmp(m, "movupd") || !strcmp(m, "movdqa") || !strcmp(m, "movdqu")) {
        prefix = (!strcmp(m, "movapd") || !strcmp(m, "movupd") || !strcmp(m, "movdqa")) ? 0x66
                 : !strcmp(m, "movdqu") ? 0xf3 : 0;
        if (dst->kind == OP_REG && dst->regkind == RK_XMM) {
            opcode[1] = 0x28;
            if (!strcmp(m, "movdqa") || !strcmp(m, "movdqu")) opcode[1] = 0x6f;
            emit_rrm(prefix, 0, opcode, 2, dst->reg, src, NULL);
        } else if (src->kind == OP_REG && src->regkind == RK_XMM) {
            opcode[1] = 0x29;
            if (!strcmp(m, "movdqa") || !strcmp(m, "movdqu")) opcode[1] = 0x7f;
            emit_rrm(prefix, 0, opcode, 2, src->reg, dst, NULL);
        } else die("bad %s operands", m);
        return;
    }
    static const char *arith[] = {"add", "mul", "sub", "div"};
    static const unsigned char arith_op[] = {0x58, 0x59, 0x5c, 0x5e};
    for (int i = 0; i < 4; i++) {
        char name_ss[16];
        char name_sd[16];
        snprintf(name_ss, sizeof(name_ss), "%sss", arith[i]);
        snprintf(name_sd, sizeof(name_sd), "%ssd", arith[i]);
        if (!strcmp(m, name_ss) || !strcmp(m, name_sd)) {
            if (dst->kind != OP_REG || dst->regkind != RK_XMM) die("bad %s destination", m);
            opcode[1] = arith_op[i];
            emit_rrm(m[3] == 's' && m[4] == 's' ? 0xf3 : 0xf2, 0, opcode, 2, dst->reg, src, NULL);
            return;
        }
    }
    if (!strcmp(m, "ucomiss") || !strcmp(m, "ucomisd") || !strcmp(m, "comiss") || !strcmp(m, "comisd")) {
        if (dst->kind != OP_REG || dst->regkind != RK_XMM) die("bad %s destination", m);
        opcode[1] = m[0] == 'u' ? 0x2e : 0x2f;
        int is_double = m[strlen(m) - 1] == 'd';
        emit_rrm(is_double ? 0x66 : 0, 0, opcode, 2, dst->reg, src, NULL);
        return;
    }
    if (!strcmp(m, "xorps") || !strcmp(m, "xorpd") || !strcmp(m, "pxor") ||
        !strcmp(m, "andps") || !strcmp(m, "andpd") || !strcmp(m, "orps") || !strcmp(m, "orpd")) {
        if (dst->kind != OP_REG || dst->regkind != RK_XMM) die("bad %s destination", m);
        if (!strcmp(m, "pxor")) { prefix = 0x66; opcode[1] = 0xef; }
        else {
            prefix = m[strlen(m) - 2] == 'p' && m[strlen(m) - 1] == 'd' ? 0x66 : 0;
            opcode[1] = m[0] == 'x' ? 0x57 : m[0] == 'a' ? 0x54 : 0x56;
        }
        emit_rrm(prefix, 0, opcode, 2, dst->reg, src, NULL);
        return;
    }
    if (!strcmp(m, "cvtss2sd") || !strcmp(m, "cvtsd2ss")) {
        if (dst->kind != OP_REG || dst->regkind != RK_XMM) die("bad %s destination", m);
        opcode[1] = 0x5a;
        emit_rrm(!strcmp(m, "cvtss2sd") ? 0xf3 : 0xf2, 0, opcode, 2, dst->reg, src, NULL);
        return;
    }
    if (!strncmp(m, "cvtsi2", 6)) {
        if (dst->kind != OP_REG || dst->regkind != RK_XMM) die("bad %s destination", m);
        int is_double = strstr(m, "2sd") != NULL;
        int rex_w = m[strlen(m) - 1] == 'q' ||
                    (src->kind == OP_REG && src->regsize == 8);
        opcode[1] = 0x2a;
        emit_rrm(is_double ? 0xf2 : 0xf3, rex_w, opcode, 2, dst->reg, src, NULL);
        return;
    }
    if (!strncmp(m, "cvttss2si", 9) || !strncmp(m, "cvttsd2si", 9) ||
        !strncmp(m, "cvtss2si", 8) || !strncmp(m, "cvtsd2si", 8)) {
        require_gp(dst, m);
        int is_double = strstr(m, "sd2si") != NULL;
        int truncating = m[3] == 't';
        int rex_w = m[strlen(m) - 1] == 'q' || dst->regsize == 8;
        opcode[1] = truncating ? 0x2c : 0x2d;
        emit_rrm(is_double ? 0xf2 : 0xf3, rex_w, opcode, 2, dst->reg, src, NULL);
        return;
    }
    die("unsupported instruction '%s'", m);
}

static void encode_x87(const char *m, Operand *ops, int n) {
    if (!strcmp(m, "fldz")) { emit_prefixes(0, NULL); emit_byte(0xd9); emit_byte(0xee); return; }
    if (!strcmp(m, "fld1")) { emit_prefixes(0, NULL); emit_byte(0xd9); emit_byte(0xe8); return; }
    if (!strcmp(m, "fchs")) { emit_prefixes(0, NULL); emit_byte(0xd9); emit_byte(0xe0); return; }
    if (!strcmp(m, "faddp")) { emit_prefixes(0, NULL); emit_byte(0xde); emit_byte(0xc1); return; }
    if (!strcmp(m, "fmulp")) { emit_prefixes(0, NULL); emit_byte(0xde); emit_byte(0xc9); return; }
    if (!strcmp(m, "fsubrp")) { emit_prefixes(0, NULL); emit_byte(0xde); emit_byte(0xe9); return; }
    if (!strcmp(m, "fdivrp")) { emit_prefixes(0, NULL); emit_byte(0xde); emit_byte(0xf9); return; }
    if (!strcmp(m, "fcomip") || !strcmp(m, "fucomip")) {
        int i = 1;
        if (n == 1 && ops[0].kind == OP_REG && ops[0].regkind == RK_ST) i = ops[0].reg;
        else if (n != 0) die("bad %s operand", m);
        emit_prefixes(0, NULL);
        emit_byte(0xdf);
        emit_byte((unsigned char)((!strcmp(m, "fcomip") ? 0xf0 : 0xe8) + i));
        return;
    }
    if (!strcmp(m, "fstp") && n == 1 && ops[0].kind == OP_REG && ops[0].regkind == RK_ST) {
        emit_prefixes(0, NULL);
        emit_byte(0xdd);
        emit_byte((unsigned char)(0xd8 + ops[0].reg));
        return;
    }
    if (n != 1) die("%s needs one memory operand", m);
    Operand *op = &ops[0];
    if (op->kind != OP_MEM && op->kind != OP_LABEL) die("%s needs a memory operand", m);
    int first = -1;
    int ext = -1;
    if (!strcmp(m, "flds")) { first = 0xd9; ext = 0; }
    else if (!strcmp(m, "fldl")) { first = 0xdd; ext = 0; }
    else if (!strcmp(m, "fldt")) { first = 0xdb; ext = 5; }
    else if (!strcmp(m, "fstps")) { first = 0xd9; ext = 3; }
    else if (!strcmp(m, "fstpl")) { first = 0xdd; ext = 3; }
    else if (!strcmp(m, "fstpt")) { first = 0xdb; ext = 7; }
    else if (!strcmp(m, "fsts")) { first = 0xd9; ext = 2; }
    else if (!strcmp(m, "fstl")) { first = 0xdd; ext = 2; }
    else if (!strcmp(m, "fildl")) { first = 0xdb; ext = 0; }
    else if (!strcmp(m, "fildq") || !strcmp(m, "fildll")) { first = 0xdf; ext = 5; }
    else if (!strcmp(m, "filds")) { first = 0xdf; ext = 0; }
    else if (!strcmp(m, "fistps")) { first = 0xdf; ext = 3; }
    else if (!strcmp(m, "fistpl")) { first = 0xdb; ext = 3; }
    else if (!strcmp(m, "fistpq")) { first = 0xdf; ext = 7; }
    else if (!strcmp(m, "fadds")) { first = 0xd8; ext = 0; }
    else if (!strcmp(m, "faddl")) { first = 0xdc; ext = 0; }
    else if (!strcmp(m, "fsubs")) { first = 0xd8; ext = 4; }
    else if (!strcmp(m, "fsubl")) { first = 0xdc; ext = 4; }
    else if (!strcmp(m, "fmuls")) { first = 0xd8; ext = 1; }
    else if (!strcmp(m, "fmull")) { first = 0xdc; ext = 1; }
    else if (!strcmp(m, "fdivs")) { first = 0xd8; ext = 6; }
    else if (!strcmp(m, "fdivl")) { first = 0xdc; ext = 6; }
    else if (!strcmp(m, "fnstcw")) { first = 0xd9; ext = 7; }
    else if (!strcmp(m, "fldcw")) { first = 0xd9; ext = 5; }
    else die("unsupported instruction '%s'", m);
    unsigned char opcode[] = {(unsigned char)first};
    emit_rrm(0, 0, opcode, 1, ext, op, NULL);
}

static void encode_instruction(char *mnemonic, Operand *ops, int n, long seq) {
    char m[32];
    if (strlen(mnemonic) >= sizeof(m)) die("instruction name too long");
    strcpy(m, mnemonic);
    for (char *p = m; *p; p++) *p = tolower((unsigned char)*p);
    if (!strcmp(m, "ret") || !strcmp(m, "retq")) {
        if (n == 0) { emit_prefixes(0, NULL); emit_byte(0xc3); return; }
        if (n == 1 && ops[0].kind == OP_IMM) {
            emit_prefixes(0, NULL);
            emit_byte(0xc2);
            emit_imm_field(ops[0].imm, 2, &ops[0]);
            return;
        }
        die("bad ret operand");
    }
    if (!strcmp(m, "leave")) { emit_prefixes(0, NULL); emit_byte(0xc9); return; }
    if (!strcmp(m, "nop")) { emit_prefixes(0, NULL); emit_byte(0x90); return; }
    if (!strcmp(m, "hlt")) { emit_prefixes(0, NULL); emit_byte(0xf4); return; }
    if (!strcmp(m, "int3")) { emit_prefixes(0, NULL); emit_byte(0xcc); return; }
    if (!strcmp(m, "syscall")) { emit_prefixes(0, NULL); emit_byte(0x0f); emit_byte(0x05); return; }
    if (!strcmp(m, "cdq")) { emit_prefixes(0, NULL); emit_byte(0x99); return; }
    if (!strcmp(m, "cqo")) { emit_prefixes(0, NULL); emit_rex(1, 0, 0, 0, NULL); emit_byte(0x99); return; }
    if (!strcmp(m, "cwd")) { emit_prefixes(0x66, NULL); emit_byte(0x99); return; }
    if (!strcmp(m, "cbw")) { emit_prefixes(0x66, NULL); emit_byte(0x98); return; }
    if (!strcmp(m, "cwde")) { emit_prefixes(0, NULL); emit_byte(0x98); return; }
    if (!strcmp(m, "cltq") || !strcmp(m, "cdqe")) {
        emit_prefixes(0, NULL); emit_rex(1, 0, 0, 0, NULL); emit_byte(0x98); return;
    }
    if (!strcmp(m, "pushf") || !strcmp(m, "pushfq")) { emit_prefixes(0, NULL); emit_byte(0x9c); return; }
    if (!strcmp(m, "popf") || !strcmp(m, "popfq")) { emit_prefixes(0, NULL); emit_byte(0x9d); return; }
    if (!strcmp(m, "cld")) { emit_prefixes(0, NULL); emit_byte(0xfc); return; }
    if (!strcmp(m, "std")) { emit_prefixes(0, NULL); emit_byte(0xfd); return; }
    if (!strcmp(m, "cli")) { emit_prefixes(0, NULL); emit_byte(0xfa); return; }
    if (!strcmp(m, "sti")) { emit_prefixes(0, NULL); emit_byte(0xfb); return; }
    if (!strcmp(m, "pause")) { emit_prefixes(0, NULL); emit_byte(0xf3); emit_byte(0x90); return; }
    if (!strcmp(m, "lfence")) { emit_prefixes(0, NULL); emit_bytes((unsigned char[]){0x0f, 0xae, 0xe8}, 3); return; }
    if (!strcmp(m, "mfence")) { emit_prefixes(0, NULL); emit_bytes((unsigned char[]){0x0f, 0xae, 0xf0}, 3); return; }
    if (!strcmp(m, "sfence")) { emit_prefixes(0, NULL); emit_bytes((unsigned char[]){0x0f, 0xae, 0xf8}, 3); return; }
    if (!strcmp(m, "rdtsc")) { emit_prefixes(0, NULL); emit_byte(0x0f); emit_byte(0x31); return; }
    if (!strcmp(m, "cpuid")) { emit_prefixes(0, NULL); emit_byte(0x0f); emit_byte(0xa2); return; }
    if (!strcmp(m, "int")) {
        if (n != 1 || ops[0].kind != OP_IMM) die("int needs an immediate operand");
        emit_prefixes(0, NULL);
        emit_byte(0xcd);
        emit_imm_field(ops[0].imm, 1, &ops[0]);
        return;
    }
    if (!strcmp(m, "stosb") || !strcmp(m, "stosw") || !strcmp(m, "stosl") || !strcmp(m, "stosq") ||
        !strcmp(m, "lodsb") || !strcmp(m, "lodsw") || !strcmp(m, "lodsl") || !strcmp(m, "lodsq") ||
        !strcmp(m, "movsb") || !strcmp(m, "movsw") || !strcmp(m, "movsl") || !strcmp(m, "movsq") ||
        !strcmp(m, "scasb") || !strcmp(m, "scasw") || !strcmp(m, "scasl") || !strcmp(m, "scasq") ||
        !strcmp(m, "cmpsb") || !strcmp(m, "cmpsw") || !strcmp(m, "cmpsl") || !strcmp(m, "cmpsq")) {
        if (n != 0) die("%s takes no operands here", m);
        int size = m[4] == 'b' ? 1 : m[4] == 'w' ? 2 : m[4] == 'l' ? 4 : 8;
        int base = !strncmp(m, "stos", 4) ? 0xaa : !strncmp(m, "lods", 4) ? 0xac
                   : !strncmp(m, "movs", 4) ? 0xa4 : !strncmp(m, "scas", 4) ? 0xae : 0xa6;
        emit_prefixes(size == 2 ? 0x66 : 0, NULL);
        if (size == 8) emit_rex(1, 0, 0, 0, NULL);
        emit_byte((unsigned char)(base + (size == 1 ? 0 : 1)));
        return;
    }
    if (m[0] == 'j' && m[1]) {
        if (n != 1) die("%s needs one operand", m);
        Operand *op = &ops[0];
        if (!strcmp(m, "jmp")) {
            if (op->star) {
                unsigned char opcode[] = {0xff};
                emit_rrm(0, 0, opcode, 1, 4, op, NULL);
            } else {
                emit_prefixes(0, NULL);
                emit_byte(0xe9);
                emit_branch_target(op, seq);
            }
            return;
        }
        int cc = condition_code(m + 1);
        if (cc >= 0) {
            emit_prefixes(0, NULL);
            emit_byte(0x0f);
            emit_byte((unsigned char)(0x80 + cc));
            emit_branch_target(op, seq);
            return;
        }
    }
    if (!strcmp(m, "call") || !strcmp(m, "callq")) {
        if (n != 1) die("call needs one operand");
        Operand *op = &ops[0];
        if (op->star) {
            unsigned char opcode[] = {0xff};
            emit_rrm(0, 0, opcode, 1, 2, op, NULL);
        } else {
            emit_prefixes(0, NULL);
            emit_byte(0xe8);
            emit_branch_target(op, seq);
        }
        return;
    }
    if (!strncmp(m, "set", 3) && condition_code(m + 3) >= 0) {
        if (n != 1) die("%s needs one operand", m);
        require_rm(&ops[0], m);
        unsigned char opcode[] = {0x0f, (unsigned char)(0x90 + condition_code(m + 3))};
        emit_rrm(0, 0, opcode, 2, 0, &ops[0], ops[0].kind == OP_REG ? &ops[0] : NULL);
        return;
    }
    if (!strncmp(m, "cmov", 4) && condition_code(m + 4) >= 0) {
        if (n != 2) die("%s needs two operands", m);
        require_gp(&ops[1], m);
        require_rm(&ops[0], m);
        unsigned char opcode[] = {0x0f, (unsigned char)(0x40 + condition_code(m + 4))};
        emit_rrm(ops[1].regsize == 2 ? 0x66 : 0, ops[1].regsize == 8, opcode, 2, ops[1].reg, &ops[0], NULL);
        return;
    }
    if (m[0] == 'f' && m[1]) {
        encode_x87(m, ops, n);
        return;
    }
    if (!strncmp(m, "movs", 4) && strcmp(m, "movss") && strcmp(m, "movsd") &&
        (!strncmp(m, "movsb", 5) || !strncmp(m, "movsw", 5) || !strcmp(m, "movsxd") ||
         !strcmp(m, "movsx"))) {
        encode_extend(m, ops, n);
        return;
    }
    if (!strncmp(m, "movz", 4)) {
        encode_extend(m, ops, n);
        return;
    }
    if (!strncmp(m, "movs", 4) || !strncmp(m, "movu", 4) || !strncmp(m, "movap", 5) ||
        !strncmp(m, "movup", 5) || !strncmp(m, "movdq", 5) ||
        !strncmp(m, "addss", 5) || !strncmp(m, "addsd", 5) || !strncmp(m, "subss", 5) ||
        !strncmp(m, "subsd", 5) || !strncmp(m, "mulss", 5) || !strncmp(m, "mulsd", 5) ||
        !strncmp(m, "divss", 5) || !strncmp(m, "divsd", 5) ||
        !strncmp(m, "ucomi", 5) || !strncmp(m, "comi", 4) ||
        !strncmp(m, "xorps", 5) || !strncmp(m, "xorpd", 5) || !strcmp(m, "pxor") ||
        !strncmp(m, "andps", 5) || !strncmp(m, "andpd", 5) ||
        !strncmp(m, "orps", 4) || !strncmp(m, "orpd", 4) ||
        !strncmp(m, "cvt", 3)) {
        encode_sse(m, ops, n);
        return;
    }
    int suffix_size = 0;
    char base[32];
    strcpy(base, m);
    size_t len = strlen(base);
    if (len > 1) {
        char last = base[len - 1];
        char candidate[32];
        strcpy(candidate, base);
        candidate[len - 1] = 0;
        static const char *generic[] = {"mov", "add", "or", "adc", "sbb", "and", "sub", "xor",
                                        "cmp", "test", "imul", "mul", "div", "idiv", "neg", "not",
                                        "inc", "dec", "shl", "shr", "sar", "rol", "ror", "push",
                                        "pop", "lea", "xchg", "cmpxchg", NULL};
        for (int i = 0; generic[i]; i++) {
            if (!strcmp(candidate, generic[i]) &&
                (last == 'b' || last == 'w' || last == 'l' || last == 'q')) {
                suffix_size = last == 'b' ? 1 : last == 'w' ? 2 : last == 'l' ? 4 : 8;
                strcpy(base, candidate);
                break;
            }
        }
    }
    if (!strcmp(base, "mov") || !strcmp(base, "movabs")) {
        encode_mov(ops, n, suffix_size);
        return;
    }
    if (!strcmp(base, "lea")) {
        if (n != 2) die("lea needs two operands");
        require_gp(&ops[1], "lea");
        if (ops[0].kind == OP_LABEL) {
            Operand mem;
            memset(&mem, 0, sizeof(mem));
            mem.kind = OP_MEM;
            mem.base = -2;
            mem.index = -1;
            mem.scale = 1;
            mem.disp = ops[0].disp;
            mem.disp_sym = ops[0].disp_sym;
            mem.disp_reloc = ops[0].disp_reloc ? ops[0].disp_reloc : R_PC32;
            mem.seg = -1;
            unsigned char opcode[] = {0x8d};
            emit_rrm(ops[1].regsize == 2 ? 0x66 : 0, ops[1].regsize == 8, opcode, 1, ops[1].reg, &mem, NULL);
            return;
        }
        if (ops[0].kind != OP_MEM) die("lea source must be a memory operand");
        unsigned char opcode[] = {0x8d};
        emit_rrm(ops[1].regsize == 2 ? 0x66 : 0, ops[1].regsize == 8, opcode, 1, ops[1].reg, &ops[0], NULL);
        return;
    }
    if (!strcmp(base, "push")) {
        if (n != 1) die("push needs one operand");
        Operand *op = &ops[0];
        if (op->kind == OP_REG && op->regkind == RK_GP) {
            if (op->regsize == 2) emit_prefixes(0x66, NULL);
            else emit_prefixes(0, NULL);
            emit_rex(0, 0, 0, op->reg >= 8, NULL);
            emit_byte((unsigned char)(0x50 + (op->reg & 7)));
        } else if (op->kind == OP_REG && op->regkind == RK_SEG) {
            emit_prefixes(0, NULL);
            if (op->reg >= 4) emit_byte(0x0f);
            emit_byte((unsigned char)(op->reg >= 4 ? 0xa0 + (op->reg - 4) * 8 : 0x06 + op->reg * 8));
        } else if (op->kind == OP_IMM) {
            emit_prefixes(0, NULL);
            if (imm_fits_i8(op)) {
                emit_byte(0x6a);
                emit_imm_field(op->imm, 1, op);
            } else {
                emit_byte(0x68);
                emit_imm_field(op->imm, 4, op);
            }
        } else {
            require_rm(op, "push");
            unsigned char opcode[] = {0xff};
            emit_rrm(0, 0, opcode, 1, 6, op, NULL);
        }
        return;
    }
    if (!strcmp(base, "pop")) {
        if (n != 1) die("pop needs one operand");
        Operand *op = &ops[0];
        if (op->kind == OP_REG && op->regkind == RK_GP) {
            if (op->regsize == 2) emit_prefixes(0x66, NULL);
            else emit_prefixes(0, NULL);
            emit_rex(0, 0, 0, op->reg >= 8, NULL);
            emit_byte((unsigned char)(0x58 + (op->reg & 7)));
        } else if (op->kind == OP_REG && op->regkind == RK_SEG && op->reg != 1) {
            emit_prefixes(0, NULL);
            if (op->reg >= 4) emit_byte(0x0f);
            emit_byte((unsigned char)(op->reg >= 4 ? 0xa1 + (op->reg - 4) * 8 : 0x07 + op->reg * 8));
        } else {
            require_rm(op, "pop");
            unsigned char opcode[] = {0x8f};
            emit_rrm(0, 0, opcode, 1, 0, op, NULL);
        }
        return;
    }
    if (!strcmp(base, "xchg")) {
        if (n != 2) die("xchg needs two operands");
        int size = operand_size(&ops[0], &ops[1], suffix_size);
        if (!size) die("cannot determine xchg operand size");
        require_rm(&ops[0], "xchg");
        require_rm(&ops[1], "xchg");
        if (ops[0].kind == OP_REG && ops[1].kind != OP_REG) {
            unsigned char opcode[] = {(unsigned char)(size == 1 ? 0x86 : 0x87)};
            emit_rrm(size == 2 ? 0x66 : 0, size == 8, opcode, 1, ops[0].reg, &ops[1],
                     size == 1 ? &ops[0] : NULL);
        } else if (ops[1].kind == OP_REG) {
            unsigned char opcode[] = {(unsigned char)(size == 1 ? 0x86 : 0x87)};
            emit_rrm(size == 2 ? 0x66 : 0, size == 8, opcode, 1, ops[1].reg, &ops[0],
                     size == 1 ? &ops[1] : NULL);
        } else die("xchg needs a register operand");
        return;
    }
    if (!strcmp(base, "cmpxchg")) {
        if (n != 2) die("cmpxchg needs two operands");
        require_gp(&ops[0], "cmpxchg");
        require_rm(&ops[1], "cmpxchg");
        int size = ops[0].regsize;
        unsigned char opcode[] = {0x0f, (unsigned char)(size == 1 ? 0xb0 : 0xb1)};
        emit_rrm(size == 2 ? 0x66 : 0, size == 8, opcode, 2, ops[0].reg, &ops[1],
                 size == 1 ? &ops[0] : NULL);
        return;
    }
    int ai = alu_index(base);
    if (ai >= 0) {
        encode_alu(ai, ops, n, suffix_size);
        return;
    }
    if (!strcmp(base, "test")) {
        encode_test(ops, n, suffix_size);
        return;
    }
    if (!strcmp(base, "imul") && n >= 2) {
        if (n == 2 && ops[0].kind != OP_IMM) {
            require_gp(&ops[1], "imul");
            require_rm(&ops[0], "imul");
            unsigned char opcode[] = {0x0f, 0xaf};
            emit_rrm(ops[1].regsize == 2 ? 0x66 : 0, ops[1].regsize == 8, opcode, 2, ops[1].reg, &ops[0], NULL);
            return;
        }
        Operand *imm = NULL;
        Operand *src = NULL;
        Operand *dst = NULL;
        if (n == 2 && ops[0].kind == OP_IMM) {
            imm = &ops[0];
            dst = &ops[1];
            src = &ops[1];
        } else if (n == 3 && ops[0].kind == OP_IMM) {
            imm = &ops[0];
            src = &ops[1];
            dst = &ops[2];
        } else die("bad imul operands");
        require_gp(dst, "imul");
        require_rm(src, "imul");
        if (imm_fits_i8(imm)) {
            unsigned char opcode[] = {0x6b};
            emit_rrm(dst->regsize == 2 ? 0x66 : 0, dst->regsize == 8, opcode, 1, dst->reg, src, NULL);
            emit_imm_field(imm->imm, 1, imm);
        } else {
            unsigned char opcode[] = {0x69};
            emit_rrm(dst->regsize == 2 ? 0x66 : 0, dst->regsize == 8, opcode, 1, dst->reg, src, NULL);
            emit_imm_field(imm->imm, dst->regsize == 2 ? 2 : 4, imm);
        }
        return;
    }
    if (!strcmp(base, "inc") || !strcmp(base, "dec") || !strcmp(base, "neg") ||
        !strcmp(base, "not") || !strcmp(base, "mul") || !strcmp(base, "imul") ||
        !strcmp(base, "div") || !strcmp(base, "idiv")) {
        encode_unary(base, ops, n, suffix_size);
        return;
    }
    if (!strcmp(base, "shl") || !strcmp(base, "shr") || !strcmp(base, "sar") ||
        !strcmp(base, "sal") || !strcmp(base, "rol") || !strcmp(base, "ror") ||
        !strcmp(base, "rcl") || !strcmp(base, "rcr")) {
        encode_shift(base, ops, n, suffix_size);
        return;
    }
    die("unsupported instruction '%s'", mnemonic);
}

static void switch_section(int idx) {
    cur_section = idx;
}

static int section_by_name(const char *name) {
    if (!strcmp(name, ".text")) return get_section(name, SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR);
    if (!strcmp(name, ".data")) return get_section(name, SHT_PROGBITS, SHF_ALLOC | SHF_WRITE);
    if (!strcmp(name, ".bss")) return get_section(name, SHT_NOBITS, SHF_ALLOC | SHF_WRITE);
    if (!strcmp(name, ".rodata")) return get_section(name, SHT_PROGBITS, SHF_ALLOC);
    if (!strcmp(name, ".tdata")) return get_section(name, SHT_PROGBITS, SHF_ALLOC | SHF_WRITE | SHF_TLS);
    if (!strcmp(name, ".tbss")) return get_section(name, SHT_NOBITS, SHF_ALLOC | SHF_WRITE | SHF_TLS);
    return -1;
}

static void align_current(uint64_t alignment) {
    if (alignment == 0 || (alignment & (alignment - 1)) != 0)
        die("alignment %llu is not a power of two", (unsigned long long)alignment);
    Section *s = &sections[cur_section];
    if (alignment > s->align) s->align = alignment;
    uint64_t target = align_up(s->off, alignment);
    while (s->off < target) emit_byte(0);
}

static char *next_token(char **cursor) {
    char *s = *cursor;
    while (isspace((unsigned char)*s)) s++;
    if (!*s) {
        *cursor = s;
        return NULL;
    }
    char *start = s;
    int depth = 0;
    int quote = 0;
    while (*s) {
        if (quote) {
            if (*s == '\\') s++;
            else if (*s == '"') quote = 0;
        } else if (*s == '"') quote = 1;
        else if (*s == '(') depth++;
        else if (*s == ')') depth--;
        else if (*s == ',' && depth == 0) break;
        s++;
    }
    int last = *s == 0;
    *s = 0;
    *cursor = last ? s : s + 1;
    return trim(start);
}

static uint64_t parse_directive_number(char *text) {
    Operand op;
    memset(&op, 0, sizeof(op));
    parse_expr(trim(text), &op, 1);
    if (op.imm_sym >= 0) die("expected a number, got a symbol");
    return op.imm;
}

static void emit_data_value(char *text, int bytes) {
    Operand op;
    memset(&op, 0, sizeof(op));
    op.imm_sym = -1;
    parse_expr(trim(text), &op, 0);
    if (op.disp_sym >= 0) {
        int type = bytes == 8 ? R_64 : bytes == 4 ? R_32S : -1;
        if (type < 0) die("symbolic value does not fit in %d bytes", bytes);
        add_reloc(type, op.disp_sym, op.disp);
        for (int i = 0; i < bytes; i++) emit_byte(0);
        return;
    }
    uint64_t v = (uint64_t)op.disp;
    for (int i = 0; i < bytes; i++) emit_byte((v >> (8 * i)) & 0xff);
}

static void define_label(const char *name, long seq) {
    (void)seq;
    if (pass != 1) return;
    int id = get_symbol(name);
    Symbol *s = &symbols[id];
    if (s->defined && !s->is_common) die("duplicate label '%s'", name);
    if (s->is_common) die("label '%s' conflicts with a common symbol", name);
    s->defined = 1;
    s->section = cur_section;
    s->value = sections[cur_section].off;
}

static void define_numeric(int digit, long seq) {
    if (pass != 1) return;
    if (nnumeric == capnumeric) {
        capnumeric = capnumeric ? capnumeric * 2 : 64;
        numeric_labels = xrealloc(numeric_labels, capnumeric * sizeof(NumericLabel));
    }
    NumericLabel *nl = &numeric_labels[nnumeric++];
    nl->digit = digit;
    nl->section = cur_section;
    nl->value = sections[cur_section].off;
    nl->seq = seq;
}

static void process_directive(char *text) {
    char *p = text + 1;
    char *start = p;
    while (isalnum((unsigned char)*p) || *p == '_') p++;
    char *name = xstrndup(start, p - start);
    char *args = trim(p);
    if (!strcmp(name, "file") || !strcmp(name, "loc") || !strcmp(name, "ident") ||
        !strcmp(name, "intel_syntax")) {
        if (!strcmp(name, "intel_syntax")) die("Intel syntax is not supported");
    } else if (!strcmp(name, "text") || !strcmp(name, "data") || !strcmp(name, "bss") ||
               !strcmp(name, "rodata")) {
        char secname[16];
        snprintf(secname, sizeof(secname), ".%s", name);
        switch_section(section_by_name(secname));
    } else if (!strcmp(name, "section")) {
        char *cursor = args;
        char *secname = next_token(&cursor);
        if (!secname) die(".section needs a name");
        int idx = section_by_name(secname);
        if (idx < 0) {
            uint64_t flags = SHF_ALLOC;
            int type = SHT_PROGBITS;
            char *flagtext = next_token(&cursor);
            char *typetext = next_token(&cursor);
            if (flagtext) {
                char *f = flagtext;
                if (*f == '"') f++;
                for (; *f && *f != '"'; f++) {
                    if (*f == 'w') flags |= SHF_WRITE;
                    else if (*f == 'x') flags |= SHF_EXECINSTR;
                    else if (*f == 'T') flags |= SHF_TLS;
                    else if (*f == 'a' || *f == 'R' || *f == 'G' || *f == 'M' || *f == 'S') {
                    } else die("unsupported section flag '%c'", *f);
                }
            }
            if (typetext && strstr(typetext, "nobits")) type = SHT_NOBITS;
            else if (typetext && !strstr(typetext, "progbits"))
                die("unsupported section type '%s'", typetext);
            idx = get_section(secname, type, flags);
        } else {
            char *flagtext = next_token(&cursor);
            char *typetext = next_token(&cursor);
            (void)flagtext;
            if (typetext && strstr(typetext, "nobits") && sections[idx].type != SHT_NOBITS)
                die("section %s type mismatch", secname);
        }
        switch_section(idx);
    } else if (!strcmp(name, "globl") || !strcmp(name, "global") || !strcmp(name, "local") ||
               !strcmp(name, "weak")) {
        char *cursor = args;
        char *symname;
        while ((symname = next_token(&cursor)) != NULL) {
            if (!*symname) continue;
            int id = get_symbol(symname);
            symbols[id].bind = !strcmp(name, "local") ? STB_LOCAL
                               : !strcmp(name, "weak") ? STB_WEAK : STB_GLOBAL;
            symbols[id].bind_explicit = 1;
        }
    } else if (!strcmp(name, "type")) {
        char *cursor = args;
        char *symname = next_token(&cursor);
        char *type = next_token(&cursor);
        if (!symname || !type) die("bad .type directive");
        int id = get_symbol(symname);
        if (!strcmp(type, "@function") || !strcmp(type, "%function")) symbols[id].type = STT_FUNC;
        else if (!strcmp(type, "@object") || !strcmp(type, "%object")) symbols[id].type = STT_OBJECT;
        else if (!strcmp(type, "@notype") || !strcmp(type, "%notype")) symbols[id].type = STT_NOTYPE;
        else if (!strcmp(type, "@tls_object") || !strcmp(type, "%tls_object")) symbols[id].type = 6;
        else if (!strcmp(type, "@gnu_indirect_function")) symbols[id].type = 10;
        else die("unsupported symbol type '%s'", type);
    } else if (!strcmp(name, "size")) {
        char *cursor = args;
        char *symname = next_token(&cursor);
        char *size = next_token(&cursor);
        if (!symname || !size) die("bad .size directive");
        symbols[get_symbol(symname)].size = parse_directive_number(size);
    } else if (!strcmp(name, "align") || !strcmp(name, "balign")) {
        align_current(parse_directive_number(args));
    } else if (!strcmp(name, "p2align")) {
        uint64_t n = parse_directive_number(args);
        if (n > 20) die(".p2align exponent too large");
        align_current(1ULL << n);
    } else if (!strcmp(name, "byte") || !strcmp(name, "word") || !strcmp(name, "value") ||
               !strcmp(name, "short") || !strcmp(name, "long") || !strcmp(name, "int") ||
               !strcmp(name, "quad") || !strcmp(name, "hword")) {
        int bytes = !strcmp(name, "byte") ? 1
                    : (!strcmp(name, "word") || !strcmp(name, "value") ||
                       !strcmp(name, "short") || !strcmp(name, "hword")) ? 2
                    : (!strcmp(name, "long") || !strcmp(name, "int")) ? 4 : 8;
        char *cursor = args;
        char *value;
        int any = 0;
        while ((value = next_token(&cursor)) != NULL) {
            if (!*value) continue;
            emit_data_value(value, bytes);
            any = 1;
        }
        if (!any) die(".%s needs a value", name);
    } else if (!strcmp(name, "zero") || !strcmp(name, "space") || !strcmp(name, "skip")) {
        uint64_t n = parse_directive_number(args);
        for (uint64_t i = 0; i < n; i++) emit_byte(0);
    } else if (!strcmp(name, "comm")) {
        char *cursor = args;
        char *symname = next_token(&cursor);
        char *sizetext = next_token(&cursor);
        char *aligntext = next_token(&cursor);
        if (!symname || !sizetext) die("bad .comm directive");
        uint64_t size = parse_directive_number(sizetext);
        uint64_t alignment = aligntext ? parse_directive_number(aligntext) : 1;
        if (alignment == 0 || (alignment & (alignment - 1)) != 0)
            die(".comm alignment is not a power of two");
        if (pass == 1) {
            int id = get_symbol(symname);
            Symbol *s = &symbols[id];
            if (s->defined && !s->is_common) die(".comm '%s' is already defined", symname);
            s->defined = 1;
            s->is_common = 1;
            if (size > s->common_size) s->common_size = size;
            if (alignment > s->common_align) s->common_align = alignment;
            if (!s->type) s->type = STT_OBJECT;
        }
    } else if (!strcmp(name, "ascii") || !strcmp(name, "asciz") || !strcmp(name, "string")) {
        char *p2 = args;
        while (isspace((unsigned char)*p2)) p2++;
        if (*p2 != '"') die(".%s needs a quoted string", name);
        p2++;
        while (*p2 && *p2 != '"') {
            unsigned char c = (unsigned char)*p2++;
            if (c == '\\') {
                if (!*p2) die("bad string escape");
                char e = *p2++;
                if (e == 'n') c = '\n';
                else if (e == 't') c = '\t';
                else if (e == 'r') c = '\r';
                else if (e == '0') c = 0;
                else if (e == 'x') {
                    int v = 0;
                    int digits = 0;
                    while (isxdigit((unsigned char)*p2) && digits < 2) {
                        v = v * 16 + (isdigit((unsigned char)*p2) ? *p2 - '0'
                                       : tolower((unsigned char)*p2) - 'a' + 10);
                        p2++;
                        digits++;
                    }
                    c = (unsigned char)v;
                } else c = (unsigned char)e;
            }
            emit_byte(c);
        }
        if (*p2 != '"') die("unterminated string");
        if (strcmp(name, "ascii")) emit_byte(0);
    } else if (!strcmp(name, "org")) {
        die(".org is not supported");
    } else {
        die("unsupported directive '.%s'", name);
    }
    free(name);
}

static void process_statement(char *text, long seq) {
    char *s = trim(text);
    while (1) {
        if (isdigit((unsigned char)s[0]) && s[1] == ':') {
            define_numeric(s[0] - '0', seq);
            s = trim(s + 2);
            continue;
        }
        if (ident_start((unsigned char)*s)) {
            char *p = s;
            while (ident_char((unsigned char)*p)) p++;
            if (*p == ':') {
                char *name = xstrndup(s, p - s);
                define_label(name, seq);
                free(name);
                s = trim(p + 1);
                continue;
            }
        }
        break;
    }
    if (!*s) return;
    if (*s == '.') {
        process_directive(s);
        return;
    }
    while (1) {
        char *p = s;
        while (isalnum((unsigned char)*p)) p++;
        size_t len = p - s;
        char word[32];
        if (len >= sizeof(word)) die("instruction name too long");
        memcpy(word, s, len);
        word[len] = 0;
        for (char *q = word; *q; q++) *q = tolower((unsigned char)*q);
        int is_prefix = 1;
        if (!strcmp(word, "lock")) pend_lock = 1;
        else if (!strcmp(word, "rep") || !strcmp(word, "repe") || !strcmp(word, "repz")) pend_rep = 1;
        else if (!strcmp(word, "repne") || !strcmp(word, "repnz")) pend_repne = 1;
        else if (!strcmp(word, "data16")) pend_data16 = 1;
        else if (!strcmp(word, "rex64")) pend_rex64 = 1;
        else is_prefix = 0;
        if (!is_prefix) break;
        s = trim(p);
        if (!*s) return;
    }
    char *p = s;
    while (isalnum((unsigned char)*p)) p++;
    if (p == s) die("expected an instruction, got '%s'", s);
    char *mnemonic = xstrndup(s, p - s);
    Operand ops[4];
    int n = split_operands(p, ops, 4);
    encode_instruction(mnemonic, ops, n, seq);
    free(mnemonic);
    for (int i = 0; i < n; i++) free(ops[i].label);
}

static void strip_comment(char *line) {
    int quote = 0;
    for (char *p = line; *p; p++) {
        if (quote) {
            if (*p == '\\') p++;
            else if (*p == '"') quote = 0;
        } else if (*p == '"') quote = 1;
        else if (*p == '#') {
            *p = 0;
            return;
        }
    }
}

static void process_line(char *line) {
    strip_comment(line);
    char *start = line;
    int depth = 0;
    int quote = 0;
    for (char *p = line;; p++) {
        if (quote) {
            if (*p == '\\') p++;
            else if (*p == '"') quote = 0;
        } else if (*p == '"') quote = 1;
        else if (*p == '(') depth++;
        else if (*p == ')') depth--;
        if ((*p == ';' && depth == 0 && !quote) || *p == 0) {
            int last = *p == 0;
            *p = 0;
            seq_counter++;
            process_statement(start, seq_counter);
            if (last) break;
            start = p + 1;
        }
    }
}

static int strtab_add(Buf *b, const char *s) {
    int off = (int)b->len;
    buf_putn(b, s, strlen(s) + 1);
    return off;
}

static int effective_bind(const Symbol *s) {
    if (s->bind_explicit) return s->bind;
    if (s->is_common) return STB_GLOBAL;
    if (s->defined) return STB_LOCAL;
    return STB_GLOBAL;
}

static void write_elf(const char *output_name) {
    int text_idx = section_by_name(".text");
    int data_idx = section_by_name(".data");
    int bss_idx = section_by_name(".bss");
    int order[64];
    int norder = 0;
    order[norder++] = text_idx;
    order[norder++] = data_idx;
    order[norder++] = bss_idx;
    for (int i = 0; i < nsections; i++) {
        if (i == text_idx || i == data_idx || i == bss_idx) continue;
        if (norder >= 64) die("too many sections");
        order[norder++] = i;
    }
    int nrela = 0;
    for (int i = 0; i < norder; i++) if (sections[order[i]].nrel > 0) nrela++;
    int total_sections = 1 + norder + nrela + 3;
    int symtab_index = 1 + norder + nrela;
    int strtab_index = symtab_index + 1;
    int shstrtab_index = symtab_index + 2;
    for (int i = 0; i < norder; i++) sections[order[i]].index = 1 + i;
    Buf strtab = {0};
    buf_put(&strtab, 0);
    Buf symtab = {0};
    buf_pad_to(&symtab, 24);
    int sym_count = 1;
    for (int i = 0; i < norder; i++) {
        Section *s = &sections[order[i]];
        s->symtab_index = sym_count++;
        buf_u32(&symtab, 0);
        buf_put(&symtab, (STB_LOCAL << 4) | STT_SECTION);
        buf_put(&symtab, 0);
        buf_u16(&symtab, s->index);
        buf_u64(&symtab, 0);
        buf_u64(&symtab, 0);
    }
    int first_global = -1;
    for (int pass_bind = 0; pass_bind < 2; pass_bind++) {
        for (int i = 0; i < nsymbols; i++) {
            Symbol *s = &symbols[i];
            int is_local = effective_bind(s) == STB_LOCAL;
            if ((pass_bind == 0) != is_local) continue;
            if (pass_bind == 1 && first_global < 0) first_global = sym_count;
            s->symtab_index = sym_count++;
            int name_off = strtab_add(&strtab, s->name);
            int shndx;
            uint64_t value;
            uint64_t size = s->size;
            if (s->is_common && effective_bind(s) != STB_LOCAL) {
                shndx = SHN_COMMON;
                value = s->common_align ? s->common_align : 1;
                size = s->common_size;
            } else if (s->defined) {
                shndx = sections[s->section].index;
                value = s->value;
            } else {
                shndx = SHN_UNDEF;
                value = 0;
            }
            buf_u32(&symtab, name_off);
            buf_put(&symtab, (effective_bind(s) << 4) | (s->type & 0xf));
            buf_put(&symtab, 0);
            buf_u16(&symtab, shndx);
            buf_u64(&symtab, value);
            buf_u64(&symtab, size);
        }
    }
    if (first_global < 0) first_global = sym_count;
    Buf shstrtab = {0};
    buf_put(&shstrtab, 0);
    int *sec_name_off = xmalloc(norder * sizeof(int));
    int *rela_name_off = xmalloc(norder * sizeof(int));
    for (int i = 0; i < norder; i++) {
        sec_name_off[i] = strtab_add(&shstrtab, sections[order[i]].name);
        rela_name_off[i] = -1;
        if (sections[order[i]].nrel > 0) {
            char buf[128];
            snprintf(buf, sizeof(buf), ".rela%s", sections[order[i]].name);
            rela_name_off[i] = strtab_add(&shstrtab, buf);
        }
    }
    int symtab_name_off = strtab_add(&shstrtab, ".symtab");
    int strtab_name_off = strtab_add(&shstrtab, ".strtab");
    int shstrtab_name_off = strtab_add(&shstrtab, ".shstrtab");
    Buf out = {0};
    buf_pad_to(&out, 64);
    size_t *sec_file_off = xmalloc(norder * sizeof(size_t));
    size_t *rela_file_off = xmalloc(norder * sizeof(size_t));
    for (int i = 0; i < norder; i++) {
        Section *s = &sections[order[i]];
        uint64_t a = s->align ? s->align : 1;
        buf_pad_to(&out, align_up(out.len, a > 16 ? 16 : a));
        sec_file_off[i] = out.len;
        if (s->type != SHT_NOBITS && s->size > 0) {
            buf_reserve(&s->data, s->size);
            if (s->data.len < s->size) s->data.len = s->size;
            buf_putn(&out, s->data.data, s->size);
        }
    }
    for (int i = 0; i < norder; i++) {
        Section *s = &sections[order[i]];
        rela_file_off[i] = 0;
        if (s->nrel == 0) continue;
        buf_pad_to(&out, align_up(out.len, 8));
        rela_file_off[i] = out.len;
        for (int j = 0; j < s->nrel; j++) {
            Reloc *r = &s->relocs[j];
            int sym_index = symbols[r->sym].symtab_index;
            if (sym_index < 0) die("internal error: symbol without a symtab entry");
            buf_u64(&out, r->off);
            buf_u64(&out, ((uint64_t)sym_index << 32) | (uint32_t)r->type);
            buf_u64(&out, (uint64_t)r->addend);
        }
    }
    buf_pad_to(&out, align_up(out.len, 8));
    size_t symtab_off = out.len;
    buf_putn(&out, symtab.data, symtab.len);
    size_t strtab_off = out.len;
    buf_putn(&out, strtab.data, strtab.len);
    size_t shstrtab_off = out.len;
    buf_putn(&out, shstrtab.data, shstrtab.len);
    buf_pad_to(&out, align_up(out.len, 8));
    size_t shoff = out.len;
    buf_pad_to(&out, shoff + total_sections * 64);
    unsigned char *eh = out.data;
    eh[0] = 0x7f; eh[1] = 'E'; eh[2] = 'L'; eh[3] = 'F';
    eh[4] = 2; eh[5] = 1; eh[6] = 1; eh[7] = 0;
    eh[16] = 1; eh[17] = 0;
    eh[18] = 62; eh[19] = 0;
    eh[20] = 1;
    memcpy(eh + 40, &shoff, 8);
    eh[52] = 64; eh[54] = 0; eh[56] = 0;
    eh[58] = 64; eh[60] = total_sections & 0xff; eh[61] = (total_sections >> 8) & 0xff;
    eh[62] = shstrtab_index & 0xff; eh[63] = (shstrtab_index >> 8) & 0xff;
    for (int i = 0; i < norder; i++) {
        Section *s = &sections[order[i]];
        Buf sh = {0};
        buf_u32(&sh, sec_name_off[i]);
        buf_u32(&sh, s->type);
        buf_u64(&sh, s->flags);
        buf_u64(&sh, 0);
        buf_u64(&sh, s->type == SHT_NOBITS ? 0 : sec_file_off[i]);
        buf_u64(&sh, s->size);
        buf_u32(&sh, 0);
        buf_u32(&sh, 0);
        buf_u64(&sh, s->align ? s->align : 1);
        buf_u64(&sh, 0);
        memcpy(out.data + shoff + s->index * 64, sh.data, 64);
        free(sh.data);
    }
    int rela_index = 1 + norder;
    for (int i = 0; i < norder; i++) {
        Section *s = &sections[order[i]];
        if (s->nrel == 0) continue;
        Buf sh = {0};
        buf_u32(&sh, rela_name_off[i]);
        buf_u32(&sh, 4);
        buf_u64(&sh, 0);
        buf_u64(&sh, 0);
        buf_u64(&sh, rela_file_off[i]);
        buf_u64(&sh, s->nrel * 24);
        buf_u32(&sh, symtab_index);
        buf_u32(&sh, s->index);
        buf_u64(&sh, 8);
        buf_u64(&sh, 24);
        memcpy(out.data + shoff + rela_index * 64, sh.data, 64);
        free(sh.data);
        rela_index++;
    }
    struct {
        int name_off;
        int type;
        size_t off;
        size_t size;
        int link;
        int info;
        uint64_t align;
        uint64_t entsize;
        int index;
    } extra[3] = {
        {symtab_name_off, 2, symtab_off, symtab.len, strtab_index, first_global, 8, 24, symtab_index},
        {strtab_name_off, 3, strtab_off, strtab.len, 0, 0, 1, 0, strtab_index},
        {shstrtab_name_off, 3, shstrtab_off, shstrtab.len, 0, 0, 1, 0, shstrtab_index},
    };
    for (int i = 0; i < 3; i++) {
        Buf sh = {0};
        buf_u32(&sh, extra[i].name_off);
        buf_u32(&sh, extra[i].type);
        buf_u64(&sh, 0);
        buf_u64(&sh, 0);
        buf_u64(&sh, extra[i].off);
        buf_u64(&sh, extra[i].size);
        buf_u32(&sh, extra[i].link);
        buf_u32(&sh, extra[i].info);
        buf_u64(&sh, extra[i].align);
        buf_u64(&sh, extra[i].entsize);
        memcpy(out.data + shoff + extra[i].index * 64, sh.data, 64);
        free(sh.data);
    }
    FILE *f = fopen(output_name, "wb");
    if (!f) die("cannot open '%s' for writing", output_name);
    if (out.len && fwrite(out.data, 1, out.len, f) != out.len) {
        fclose(f);
        die("cannot write '%s'", output_name);
    }
    if (fclose(f) != 0) die("cannot write '%s'", output_name);
}

static char *read_all(FILE *f, size_t *out_len) {
    Buf b = {0};
    char chunk[8192];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0) buf_putn(&b, chunk, n);
    buf_put(&b, 0);
    *out_len = b.len - 1;
    return (char *)b.data;
}

static void run_pass(char *source, size_t len) {
    for (int i = 0; i < nsections; i++) sections[i].off = 0;
    cur_section = section_by_name(".text");
    pend_lock = pend_rep = pend_repne = pend_data16 = pend_rex64 = 0;
    seq_counter = 0;
    cur_line = 0;
    size_t pos = 0;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && source[pos] != '\n') pos++;
        size_t line_len = pos - start;
        if (pos < len) pos++;
        cur_line++;
        char *line = xstrndup(source + start, line_len);
        process_line(line);
        free(line);
    }
}

static void finalize_commons(void) {
    int bss = section_by_name(".bss");
    Section *s = &sections[bss];
    for (int i = 0; i < nsymbols; i++) {
        Symbol *sym = &symbols[i];
        if (!sym->is_common || effective_bind(sym) != STB_LOCAL) continue;
        uint64_t alignment = sym->common_align ? sym->common_align : 1;
        if (alignment > s->align) s->align = alignment;
        s->size = align_up(s->size, alignment);
        sym->section = bss;
        sym->value = s->size;
        sym->size = sym->common_size;
        s->size += sym->common_size;
        sym->is_common = 0;
    }
}

int main(int argc, char **argv) {
    const char *output_name = "a.out";
    const char *input_path = NULL;
    input_name = "as";
    for (int i = 1; i < argc; i++) {
        char *arg = argv[i];
        if (!strcmp(arg, "-o")) {
            if (++i >= argc) { fprintf(stderr, "as: missing argument for -o\n"); return 1; }
            output_name = argv[i];
        } else if (!strncmp(arg, "-o", 2) && arg[2]) {
            output_name = arg + 2;
        } else if (!strncmp(arg, "--output=", 9)) {
            output_name = arg + 9;
        } else if (!strcmp(arg, "--64") || !strcmp(arg, "-g") || !strcmp(arg, "--gdwarf-5")) {
        } else if (!strcmp(arg, "--version") || !strcmp(arg, "-v")) {
            printf("JapOS as 1.0 (x86-64 ELF assembler)\n");
            return 0;
        } else if (!strcmp(arg, "--help") || !strcmp(arg, "-h")) {
            printf("usage: as [-o output] input.s\n");
            return 0;
        } else if (arg[0] == '-' && arg[1]) {
            fprintf(stderr, "as: unsupported option '%s'\n", arg);
            return 1;
        } else {
            if (input_path) { fprintf(stderr, "as: multiple input files are not supported\n"); return 1; }
            input_path = arg;
        }
    }
    if (!input_path) {
        fprintf(stderr, "usage: as [-o output] input.s\n");
        return 1;
    }
    input_name = input_path;
    FILE *f;
    if (!strcmp(input_path, "-")) {
        f = stdin;
        input_name = "<stdin>";
    } else {
        f = fopen(input_path, "rb");
        if (!f) {
            fprintf(stderr, "as: cannot open '%s'\n", input_path);
            return 1;
        }
    }
    size_t len;
    char *source = read_all(f, &len);
    if (f != stdin) fclose(f);
    section_by_name(".text");
    section_by_name(".data");
    section_by_name(".bss");
    get_section(".note.GNU-stack", SHT_PROGBITS, 0);
    pass = 1;
    run_pass(source, len);
    finalize_commons();
    for (int i = 0; i < nsections; i++) {
        if (sections[i].type != SHT_NOBITS && sections[i].size > 0) {
            buf_reserve(&sections[i].data, sections[i].size);
            sections[i].data.len = sections[i].size;
            memset(sections[i].data.data, 0, sections[i].size);
        }
    }
    pass = 2;
    run_pass(source, len);
    cur_line = 0;
    write_elf(output_name);
    return 0;
}
