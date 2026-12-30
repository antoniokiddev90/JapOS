#include "kernel.h"

struct output {
    char *buf;
    size_t size;
    size_t pos;
    int to_console;
};
static void emit(struct output *out, char c) {
    if (out->to_console) {
        serial_putc(c);
        console_putc(c);
    } else if (out->buf && out->pos + 1 < out->size) {
        out->buf[out->pos] = c;
    }
    out->pos++;
}
static void emit_str(struct output *out, const char *s) {
    if (!s) s = "(null)";
    while (*s) emit(out, *s++);
}
static void emit_uint(struct output *out, uint64_t value, int base, int upper, int width, int zero_pad) {
    char tmp[32];
    int n = 0;
    if (value == 0) tmp[n++] = '0';
    while (value) {
        int digit = value % (uint64_t)base;
        tmp[n++] = digit < 10 ? '0' + digit : (upper ? 'A' : 'a') + digit - 10;
        value /= (uint64_t)base;
    }
    for (int i = n; i < width; i++) emit(out, zero_pad ? '0' : ' ');
    while (n > 0) emit(out, tmp[--n]);
}
static void emit_int(struct output *out, int64_t value, int width, int zero_pad) {
    if (value < 0) {
        emit(out, '-');
        emit_uint(out, (uint64_t)(-value), 10, 0, width > 0 ? width - 1 : 0, zero_pad);
    } else {
        emit_uint(out, (uint64_t)value, 10, 0, width, zero_pad);
    }
}
static int format_into(struct output *out, const char *fmt, va_list ap) {
    size_t start = out->pos;
    while (*fmt) {
        if (*fmt != '%') {
            emit(out, *fmt++);
            continue;
        }
        fmt++;
        if (*fmt == '%') {
            emit(out, '%');
            fmt++;
            continue;
        }
        int zero_pad = 0;
        int width = 0;
        if (*fmt == '0') { zero_pad = 1; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }
        int precision = -1;
        if (*fmt == '.') {
            fmt++;
            precision = 0;
            while (*fmt >= '0' && *fmt <= '9') {
                precision = precision * 10 + (*fmt - '0');
                fmt++;
            }
        }
        int is_long = 0;
        if (*fmt == 'l') {
            is_long = 1;
            fmt++;
            if (*fmt == 'l') fmt++;
        } else if (*fmt == 'z') {
            is_long = 1;
            fmt++;
        }
        char spec = *fmt ? *fmt++ : 0;
        switch (spec) {
        case 'd':
        case 'i':
            emit_int(out, is_long ? va_arg(ap, int64_t) : va_arg(ap, int), width, zero_pad);
            break;
        case 'u':
            emit_uint(out, is_long ? va_arg(ap, uint64_t) : va_arg(ap, unsigned int), 10, 0, width, zero_pad);
            break;
        case 'x':
            emit_uint(out, is_long ? va_arg(ap, uint64_t) : va_arg(ap, unsigned int), 16, 0, width, zero_pad);
            break;
        case 'X':
            emit_uint(out, is_long ? va_arg(ap, uint64_t) : va_arg(ap, unsigned int), 16, 1, width, zero_pad);
            break;
        case 'o':
            emit_uint(out, is_long ? va_arg(ap, uint64_t) : va_arg(ap, unsigned int), 8, 0, width, zero_pad);
            break;
        case 'p':
            emit_str(out, "0x");
            emit_uint(out, (uint64_t)va_arg(ap, void *), 16, 0, 0, 0);
            break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            size_t len = precision >= 0 ? strnlen(s, (size_t)precision) : strlen(s);
            for (size_t i = len; i < (size_t)width; i++) emit(out, ' ');
            for (size_t i = 0; i < len; i++) emit(out, s[i]);
            break;
        }
        case 'c':
            emit(out, (char)va_arg(ap, int));
            break;
        default:
            emit(out, '%');
            if (spec) emit(out, spec);
            break;
        }
    }
    return (int)(out->pos - start);
}
int kvprintf(const char *fmt, va_list ap) {
    struct output out = { NULL, 0, 0, 1 };
    return format_into(&out, fmt, ap);
}
int kprintf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int result = kvprintf(fmt, ap);
    va_end(ap);
    return result;
}
int ksnprintf(char *buf, size_t size, const char *fmt, ...) {
    struct output out = { buf, size, 0, 0 };
    va_list ap;
    va_start(ap, fmt);
    int result = format_into(&out, fmt, ap);
    va_end(ap);
    if (buf && size) buf[out.pos < size ? out.pos : size - 1] = 0;
    return result;
}
void panic(const char *msg) {
    cli();
    smp_panic_halt_others();
    kprintf("\nKERNEL PANIC: %s\n", msg);
    for (;;) __asm__ volatile("hlt");
}
