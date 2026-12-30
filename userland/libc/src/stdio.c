#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static FILE stdin_file;
static FILE stdout_file;
static FILE stderr_file;
FILE *stdin = &stdin_file;
FILE *stdout = &stdout_file;
FILE *stderr = &stderr_file;
void __libc_init_stdio(void) {
    memset(&stdin_file, 0, sizeof(stdin_file));
    memset(&stdout_file, 0, sizeof(stdout_file));
    memset(&stderr_file, 0, sizeof(stderr_file));
    stdin_file.fd = 0;
    stdout_file.fd = 1;
    stderr_file.fd = 2;
    stdin_file.ungetc_char = -1;
    stdout_file.ungetc_char = -1;
    stderr_file.ungetc_char = -1;
}
void __libc_flush_stdio(void) {
    fflush(stdout);
    fflush(stderr);
}
FILE *fopen(const char *path, const char *mode) {
    int flags = 0;
    if (mode[0] == 'r') flags = mode[1] == '+' ? O_RDWR : O_RDONLY;
    else if (mode[0] == 'w') flags = (mode[1] == '+' ? O_RDWR : O_WRONLY) | O_CREAT | O_TRUNC;
    else if (mode[0] == 'a') flags = (mode[1] == '+' ? O_RDWR : O_WRONLY) | O_CREAT | O_APPEND;
    else {
        errno = EINVAL;
        return NULL;
    }
    int fd = open(path, flags, 0666);
    if (fd < 0) return NULL;
    FILE *stream = malloc(sizeof(FILE));
    if (!stream) {
        close(fd);
        return NULL;
    }
    memset(stream, 0, sizeof(*stream));
    stream->fd = fd;
    stream->flags = flags;
    stream->ungetc_char = -1;
    return stream;
}
static int memstream_sync(FILE *stream) {
    if (stream->mem_len + 1 > stream->mem_cap) {
        size_t next = stream->mem_cap ? stream->mem_cap : 256;
        while (next < stream->mem_len + 1) next *= 2;
        char *grown = realloc(stream->mem_buf, next);
        if (!grown) return -1;
        stream->mem_buf = grown;
        stream->mem_cap = next;
    }
    stream->mem_buf[stream->mem_len] = 0;
    *stream->mem_ptr = stream->mem_buf;
    *stream->mem_size = stream->mem_len;
    return 0;
}
FILE *open_memstream(char **ptr, size_t *size) {
    if (!ptr || !size) {
        errno = EINVAL;
        return NULL;
    }
    FILE *stream = malloc(sizeof(FILE));
    if (!stream) return NULL;
    memset(stream, 0, sizeof(*stream));
    stream->fd = -1;
    stream->ungetc_char = -1;
    stream->mem_ptr = ptr;
    stream->mem_size = size;
    if (memstream_sync(stream) < 0) {
        free(stream->mem_buf);
        free(stream);
        return NULL;
    }
    return stream;
}
int fclose(FILE *stream) {
    if (!stream) return EOF;
    if (stream->mem_ptr) {
        int result = memstream_sync(stream);
        free(stream);
        return result == 0 ? 0 : EOF;
    }
    int result = close(stream->fd);
    if (stream != stdin && stream != stdout && stream != stderr) free(stream);
    return result == 0 ? 0 : EOF;
}
int fflush(FILE *stream) {
    if (!stream) {
        fflush(stdout);
        fflush(stderr);
        return 0;
    }
    if (stream->mem_ptr) return memstream_sync(stream);
    return 0;
}
size_t fread(void *ptr, size_t size, size_t count, FILE *stream) {
    if (size == 0 || count == 0) return 0;
    size_t total = size * count;
    unsigned char *out = ptr;
    size_t done = 0;
    if (stream->ungetc_char >= 0 && total > 0) {
        out[done++] = (unsigned char)stream->ungetc_char;
        stream->ungetc_char = -1;
    }
    while (done < total) {
        if (stream->buffer_pos < stream->buffer_len) {
            size_t available = stream->buffer_len - stream->buffer_pos;
            size_t chunk = total - done < available ? total - done : available;
            memcpy(out + done, stream->buffer + stream->buffer_pos, chunk);
            stream->buffer_pos += chunk;
            done += chunk;
            continue;
        }
        ssize_t result = read(stream->fd, stream->buffer, sizeof(stream->buffer));
        if (result == 0) {
            stream->eof = 1;
            break;
        }
        if (result < 0) {
            if (errno == EINTR) continue;
            stream->error = 1;
            break;
        }
        stream->buffer_pos = 0;
        stream->buffer_len = (size_t)result;
    }
    return done / size;
}
size_t fwrite(const void *ptr, size_t size, size_t count, FILE *stream) {
    size_t total = size * count;
    if (stream->mem_ptr) {
        if (total > 0) {
            if (stream->mem_len + total + 1 > stream->mem_cap) {
                size_t next = stream->mem_cap ? stream->mem_cap : 256;
                while (next < stream->mem_len + total + 1) next *= 2;
                char *grown = realloc(stream->mem_buf, next);
                if (!grown) {
                    stream->error = 1;
                    return 0;
                }
                stream->mem_buf = grown;
                stream->mem_cap = next;
            }
            memcpy(stream->mem_buf + stream->mem_len, ptr, total);
            stream->mem_len += total;
        }
        return count;
    }
    const unsigned char *in = ptr;
    size_t done = 0;
    while (done < total) {
        ssize_t result = write(stream->fd, in + done, total - done);
        if (result < 0) {
            if (errno == EINTR) continue;
            stream->error = 1;
            break;
        }
        done += (size_t)result;
    }
    return size ? done / size : 0;
}
int fgetc(FILE *stream) {
    unsigned char c;
    return fread(&c, 1, 1, stream) == 1 ? c : EOF;
}
int getc(FILE *stream) { return fgetc(stream); }
int getchar(void) { return fgetc(stdin); }
int ungetc(int c, FILE *stream) {
    if (c == EOF) return EOF;
    stream->ungetc_char = c;
    stream->eof = 0;
    return c;
}
char *fgets(char *s, int size, FILE *stream) {
    if (size <= 0) return NULL;
    int count = 0;
    while (count < size - 1) {
        int c = fgetc(stream);
        if (c == EOF) break;
        s[count++] = (char)c;
        if (c == '\n') break;
    }
    if (count == 0) return NULL;
    s[count] = 0;
    return s;
}
int fputc(int c, FILE *stream) {
    unsigned char ch = (unsigned char)c;
    return fwrite(&ch, 1, 1, stream) == 1 ? c : EOF;
}
int putc(int c, FILE *stream) { return fputc(c, stream); }
int putchar(int c) { return fputc(c, stdout); }
int fputs(const char *s, FILE *stream) {
    return fwrite(s, 1, strlen(s), stream) == strlen(s) ? 0 : EOF;
}
int puts(const char *s) {
    if (fputs(s, stdout) == EOF) return EOF;
    return putchar('\n');
}
int fseek(FILE *stream, long offset, int whence) {
    if (stream->mem_ptr) {
        long base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (long)stream->mem_len : (long)stream->mem_len;
        long next = base + offset;
        if (next < 0) {
            errno = EINVAL;
            return -1;
        }
        stream->mem_len = (size_t)next;
        stream->eof = 0;
        return memstream_sync(stream);
    }
    if (whence == SEEK_CUR) {
        offset -= (long)(stream->buffer_len - stream->buffer_pos);
        if (stream->ungetc_char >= 0) offset -= 1;
    }
    stream->buffer_pos = 0;
    stream->buffer_len = 0;
    stream->ungetc_char = -1;
    stream->eof = 0;
    return lseek(stream->fd, offset, whence) < 0 ? -1 : 0;
}
long ftell(FILE *stream) {
    if (stream->mem_ptr) return (long)stream->mem_len;
    off_t pos = lseek(stream->fd, 0, SEEK_CUR);
    if (pos < 0) return -1;
    pos -= (off_t)(stream->buffer_len - stream->buffer_pos);
    if (stream->ungetc_char >= 0) pos -= 1;
    return (long)pos;
}
void rewind(FILE *stream) { fseek(stream, 0, SEEK_SET); }
int feof(FILE *stream) { return stream->eof; }
int ferror(FILE *stream) { return stream->error; }
void clearerr(FILE *stream) {
    stream->eof = 0;
    stream->error = 0;
}
int remove(const char *path) {
    if (unlink(path) == 0) return 0;
    return rmdir(path);
}
void perror(const char *s) {
    if (s && *s) fprintf(stderr, "%s: %s\n", s, strerror(errno));
    else fprintf(stderr, "%s\n", strerror(errno));
}

struct format_output {
    FILE *stream;
    char *buf;
    size_t size;
    size_t pos;
};
static void format_emit(struct format_output *out, char c) {
    if (out->stream) fputc(c, out->stream);
    else if (out->buf && out->pos + 1 < out->size) out->buf[out->pos] = c;
    out->pos++;
}
static void format_pad(struct format_output *out, int count, char c) {
    while (count-- > 0) format_emit(out, c);
}
static void format_uint(struct format_output *out, unsigned long long value, int base, int upper,
                        int width, int precision, int zero_pad, int left_align, int plus, int space,
                        const char *prefix) {
    char digits[32];
    int count = 0;
    if (value == 0 && precision != 0) digits[count++] = '0';
    while (value) {
        int digit = (int)(value % (unsigned long long)base);
        digits[count++] = digit < 10 ? '0' + digit : (upper ? 'A' : 'a') + digit - 10;
        value /= (unsigned long long)base;
    }
    int digit_count = count;
    if (precision > digit_count) digit_count = precision;
    int prefix_len = prefix ? (int)strlen(prefix) : 0;
    int sign_len = plus || space ? 1 : 0;
    int total = digit_count + prefix_len + sign_len;
    if (!left_align && !zero_pad) format_pad(out, width - total, ' ');
    if (plus) format_emit(out, '+');
    else if (space) format_emit(out, ' ');
    if (prefix) {
        for (int i = 0; prefix[i]; i++) format_emit(out, prefix[i]);
    }
    if (!left_align && zero_pad && precision < 0) format_pad(out, width - total, '0');
    format_pad(out, digit_count - count, '0');
    while (count > 0) format_emit(out, digits[--count]);
    if (left_align) format_pad(out, width - total, ' ');
}
static void format_hex_double(struct format_output *out, double value, int width,
                              int precision, int zero_pad, int left_align, int plus,
                              int space, int alternate, char spec) {
    char buffer[96];
    int pos = 0;
    int upper = spec == 'A';
    if (value != value) {
        const char *text = upper ? "NAN" : "nan";
        while (*text) buffer[pos++] = *text++;
    } else if (value > 1.7976931348623157e308 || value < -1.7976931348623157e308) {
        if (value < 0) buffer[pos++] = '-';
        else if (plus) buffer[pos++] = '+';
        else if (space) buffer[pos++] = ' ';
        const char *text = upper ? "INF" : "inf";
        while (*text) buffer[pos++] = *text++;
    } else {
        if (value < 0 || (value == 0 && 1.0 / value < 0)) {
            buffer[pos++] = '-';
            value = -value;
        } else if (plus) buffer[pos++] = '+';
        else if (space) buffer[pos++] = ' ';
        unsigned long long bits;
        memcpy(&bits, &value, sizeof(bits));
        int exponent = (int)((bits >> 52) & 0x7ff);
        unsigned long long fraction = bits & 0x000fffffffffffffULL;
        buffer[pos++] = '0';
        buffer[pos++] = upper ? 'X' : 'x';
        int digits[14];
        if (exponent == 0 && fraction == 0) {
            buffer[pos++] = '0';
            exponent = 0;
            for (int i = 0; i < 13; i++) digits[i] = 0;
        } else if (exponent == 0) {
            buffer[pos++] = '0';
            exponent = -1022;
            for (int i = 0; i < 13; i++) digits[i] = (int)((fraction >> (48 - 4 * i)) & 0xf);
        } else {
            buffer[pos++] = '1';
            exponent -= 1023;
            for (int i = 0; i < 13; i++) digits[i] = (int)((fraction >> (48 - 4 * i)) & 0xf);
        }
        int count = precision < 0 ? 13 : precision;
        if (precision >= 0 && precision < 13) {
            int round_up = digits[precision] > 8 ||
                (digits[precision] == 8 && (precision == 0 || (digits[precision - 1] & 1)));
            for (int i = precision + 1; i < 13; i++) if (digits[i]) round_up = digits[precision] >= 8;
            if (round_up) {
                int i = precision - 1;
                while (i >= 0 && digits[i] == 15) digits[i--] = 0;
                if (i >= 0) digits[i]++;
                else buffer[pos - 1]++;
            }
        }
        if (precision < 0) {
            while (count > 0 && digits[count - 1] == 0) count--;
        }
        if (count > 0 || alternate) buffer[pos++] = '.';
        for (int i = 0; i < count; i++) {
            int d = i < 13 ? digits[i] : 0;
            buffer[pos++] = d < 10 ? '0' + d : (upper ? 'A' : 'a') + d - 10;
        }
        buffer[pos++] = upper ? 'P' : 'p';
        buffer[pos++] = exponent < 0 ? '-' : '+';
        if (exponent < 0) exponent = -exponent;
        char exp_digits[8];
        int exp_count = 0;
        if (exponent == 0) exp_digits[exp_count++] = '0';
        while (exponent) {
            exp_digits[exp_count++] = '0' + exponent % 10;
            exponent /= 10;
        }
        while (exp_count > 0) buffer[pos++] = exp_digits[--exp_count];
    }
    buffer[pos] = 0;
    int len = pos;
    int sign_len = buffer[0] == '-' || buffer[0] == '+' || buffer[0] == ' ' ? 1 : 0;
    if (!left_align && !zero_pad) format_pad(out, width - len, ' ');
    if (!left_align && zero_pad) {
        for (int i = 0; i < sign_len; i++) format_emit(out, buffer[i]);
        format_pad(out, width - len, '0');
        for (int i = sign_len; i < len; i++) format_emit(out, buffer[i]);
    } else {
        for (int i = 0; i < len; i++) format_emit(out, buffer[i]);
    }
    if (left_align) format_pad(out, width - len, ' ');
}
static void format_double(struct format_output *out, double value, int width, int precision,
                          int zero_pad, int left_align, int plus, int space, int alternate,
                          char spec) {
    if (spec == 'a' || spec == 'A') {
        format_hex_double(out, value, width, precision, zero_pad, left_align, plus, space,
                          alternate, spec);
        return;
    }
    int upper = spec == 'E' || spec == 'G' || spec == 'F';
    char buffer[512];
    int pos = 0;
    if (value != value) {
        if (plus) buffer[pos++] = '+';
        else if (space) buffer[pos++] = ' ';
        const char *text = upper ? "NAN" : "nan";
        while (*text) buffer[pos++] = *text++;
    } else if (value > 1.7976931348623157e308 || value < -1.7976931348623157e308) {
        if (value < 0) buffer[pos++] = '-';
        else if (plus) buffer[pos++] = '+';
        else if (space) buffer[pos++] = ' ';
        const char *text = upper ? "INF" : "inf";
        while (*text) buffer[pos++] = *text++;
    } else {
        if (value < 0 || (value == 0 && 1.0 / value < 0)) {
            buffer[pos++] = '-';
            value = -value;
        } else if (plus) buffer[pos++] = '+';
        else if (space) buffer[pos++] = ' ';
        int exponent = 0;
        double scaled = value;
        if (scaled != 0) {
            while (scaled >= 10) { scaled /= 10; exponent++; }
            while (scaled < 1) { scaled *= 10; exponent--; }
        }
        char digits[24];
        int digit_count = 20;
        for (int i = 0; i < digit_count; i++) {
            int d = (int)scaled;
            if (d > 9) d = 9;
            digits[i] = '0' + d;
            scaled = (scaled - d) * 10;
        }
        int significant;
        int use_exponent = 0;
        int fraction_digits;
        if (spec == 'e' || spec == 'E') {
            if (precision < 0) precision = 6;
            significant = precision + 1;
            fraction_digits = precision;
            use_exponent = 1;
        } else if (spec == 'g' || spec == 'G') {
            if (precision < 0) precision = 6;
            if (precision == 0) precision = 1;
            significant = precision;
            if (exponent >= -4 && exponent < precision) {
                fraction_digits = precision - exponent - 1;
            } else {
                use_exponent = 1;
                fraction_digits = precision - 1;
            }
        } else {
            if (precision < 0) precision = 6;
            if (precision > 180) precision = 180;
            fraction_digits = precision;
            significant = exponent + 1 + precision;
            if (significant < 1) significant = 1;
        }
        if (significant > 19) significant = 19;
        if (significant < 1) significant = 1;
        if (digits[significant] > '5' ||
            (digits[significant] == '5' && ((digits[significant - 1] - '0') & 1))) {
            int i = significant - 1;
            while (i >= 0 && digits[i] == '9') digits[i--] = '0';
            if (i >= 0) digits[i]++;
            else {
                digits[0] = '1';
                exponent++;
                if ((spec == 'g' || spec == 'G') && !use_exponent && exponent >= precision) {
                    use_exponent = 1;
                    fraction_digits = precision - 1;
                }
            }
        }
        for (int i = significant; i < digit_count; i++) digits[i] = '0';
        if (use_exponent) {
            buffer[pos++] = digits[0];
            int frac = fraction_digits;
            if (!alternate && (spec == 'g' || spec == 'G')) {
                while (frac > 0 && digits[frac] == '0') frac--;
            }
            if (frac > 0 || alternate) buffer[pos++] = '.';
            for (int i = 1; i <= frac; i++) buffer[pos++] = i < digit_count ? digits[i] : '0';
            buffer[pos++] = upper ? 'E' : 'e';
            buffer[pos++] = exponent < 0 ? '-' : '+';
            int e = exponent < 0 ? -exponent : exponent;
            if (e < 10) buffer[pos++] = '0';
            char exp_digits[8];
            int exp_count = 0;
            if (e == 0) exp_digits[exp_count++] = '0';
            while (e) {
                exp_digits[exp_count++] = '0' + e % 10;
                e /= 10;
            }
            while (exp_count > 0) buffer[pos++] = exp_digits[--exp_count];
        } else {
            int integer_digits = exponent + 1;
            if (integer_digits <= 0) {
                buffer[pos++] = '0';
            } else {
                for (int i = 0; i < integer_digits; i++)
                    buffer[pos++] = i < digit_count ? digits[i] : '0';
            }
            int frac = fraction_digits;
            if (!alternate && (spec == 'g' || spec == 'G')) {
                while (frac > 0) {
                    int index = integer_digits + frac - 1;
                    char c = index < 0 ? '0' : index < digit_count ? digits[index] : '0';
                    if (c != '0') break;
                    frac--;
                }
            }
            if (frac > 0 || alternate) buffer[pos++] = '.';
            for (int i = 0; i < frac; i++) {
                int index = integer_digits + i;
                buffer[pos++] = index < 0 ? '0' : index < digit_count ? digits[index] : '0';
            }
        }
    }
    buffer[pos] = 0;
    int len = pos;
    int sign_len = buffer[0] == '-' || buffer[0] == '+' || buffer[0] == ' ' ? 1 : 0;
    int finite = !(len >= 3 && (buffer[len - 1] == 'n' || buffer[len - 1] == 'N' ||
                                buffer[len - 1] == 'f' || buffer[len - 1] == 'F'));
    if (!left_align && !(zero_pad && finite)) format_pad(out, width - len, ' ');
    if (!left_align && zero_pad && finite) {
        for (int i = 0; i < sign_len; i++) format_emit(out, buffer[i]);
        format_pad(out, width - len, '0');
        for (int i = sign_len; i < len; i++) format_emit(out, buffer[i]);
    } else {
        for (int i = 0; i < len; i++) format_emit(out, buffer[i]);
    }
    if (left_align) format_pad(out, width - len, ' ');
}
static int format_core(struct format_output *out, const char *fmt, va_list ap) {
    size_t start = out->pos;
    while (*fmt) {
        if (*fmt != '%') {
            format_emit(out, *fmt++);
            continue;
        }
        fmt++;
        if (*fmt == '%') {
            format_emit(out, '%');
            fmt++;
            continue;
        }
        int left_align = 0, plus = 0, space = 0, zero_pad = 0, alternate = 0;
        for (;;) {
            if (*fmt == '-') left_align = 1;
            else if (*fmt == '+') plus = 1;
            else if (*fmt == ' ') space = 1;
            else if (*fmt == '0') zero_pad = 1;
            else if (*fmt == '#') alternate = 1;
            else break;
            fmt++;
        }
        int width = 0;
        if (*fmt == '*') {
            width = va_arg(ap, int);
            if (width < 0) { left_align = 1; width = -width; }
            fmt++;
        } else {
            while (isdigit((unsigned char)*fmt)) {
                width = width * 10 + (*fmt - '0');
                fmt++;
            }
        }
        int precision = -1;
        if (*fmt == '.') {
            fmt++;
            precision = 0;
            if (*fmt == '*') {
                precision = va_arg(ap, int);
                fmt++;
            } else {
                while (isdigit((unsigned char)*fmt)) {
                    precision = precision * 10 + (*fmt - '0');
                    fmt++;
                }
            }
        }
        int length = 0;
        if (*fmt == 'h') {
            fmt++;
            if (*fmt == 'h') fmt++;
        } else if (*fmt == 'l') {
            length = 1;
            fmt++;
            if (*fmt == 'l') { length = 2; fmt++; }
        } else if (*fmt == 'z' || *fmt == 't') {
            length = 1;
            fmt++;
        }
        char spec = *fmt ? *fmt++ : 0;
        switch (spec) {
        case 'd':
        case 'i': {
            long long value = length == 2 ? va_arg(ap, long long) :
                              length == 1 ? va_arg(ap, long) : va_arg(ap, int);
            if (value < 0) {
                format_uint(out, (unsigned long long)-value, 10, 0, width, precision,
                            zero_pad, left_align, 0, 0, "-");
            } else {
                format_uint(out, (unsigned long long)value, 10, 0, width, precision,
                            zero_pad, left_align, plus, space, NULL);
            }
            break;
        }
        case 'u': {
            unsigned long long value = length == 2 ? va_arg(ap, unsigned long long) :
                                       length == 1 ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int);
            format_uint(out, value, 10, 0, width, precision, zero_pad, left_align, plus, space, NULL);
            break;
        }
        case 'x':
        case 'X': {
            unsigned long long value = length == 2 ? va_arg(ap, unsigned long long) :
                                       length == 1 ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int);
            format_uint(out, value, 16, spec == 'X', width, precision, zero_pad, left_align, 0, 0,
                        alternate && value ? (spec == 'X' ? "0X" : "0x") : NULL);
            break;
        }
        case 'o': {
            unsigned long long value = length == 2 ? va_arg(ap, unsigned long long) :
                                       length == 1 ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int);
            format_uint(out, value, 8, 0, width, precision, zero_pad, left_align, 0, 0,
                        alternate && value ? "0" : NULL);
            break;
        }
        case 'p': {
            void *pointer = va_arg(ap, void *);
            if (!pointer) {
                const char *text = "(nil)";
                if (!left_align) format_pad(out, width - 5, ' ');
                while (*text) format_emit(out, *text++);
                if (left_align) format_pad(out, width - 5, ' ');
            } else {
                format_uint(out, (unsigned long long)pointer, 16, 0, width, precision,
                            zero_pad, left_align, 0, 0, "0x");
            }
            break;
        }
        case 's': {
            const char *text = va_arg(ap, const char *);
            if (!text) text = "(null)";
            size_t len = precision >= 0 ? strnlen(text, (size_t)precision) : strlen(text);
            if (!left_align) format_pad(out, width - (int)len, ' ');
            for (size_t i = 0; i < len; i++) format_emit(out, text[i]);
            if (left_align) format_pad(out, width - (int)len, ' ');
            break;
        }
        case 'c': {
            char c = (char)va_arg(ap, int);
            if (!left_align) format_pad(out, width - 1, ' ');
            format_emit(out, c);
            if (left_align) format_pad(out, width - 1, ' ');
            break;
        }
        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G':
        case 'a':
        case 'A':
            format_double(out, va_arg(ap, double), width, precision, zero_pad, left_align, plus, space, alternate, spec);
            break;
        default:
            format_emit(out, '%');
            if (spec) format_emit(out, spec);
            break;
        }
    }
    return (int)(out->pos - start);
}
int vfprintf(FILE *stream, const char *fmt, va_list ap) {
    struct format_output out = { stream, NULL, 0, 0 };
    return format_core(&out, fmt, ap);
}
int fprintf(FILE *stream, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int result = vfprintf(stream, fmt, ap);
    va_end(ap);
    return result;
}
int vprintf(const char *fmt, va_list ap) { return vfprintf(stdout, fmt, ap); }
int printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int result = vfprintf(stdout, fmt, ap);
    va_end(ap);
    return result;
}
int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    struct format_output out = { NULL, buf, size, 0 };
    int result = format_core(&out, fmt, ap);
    if (buf && size) buf[out.pos < size ? out.pos : size - 1] = 0;
    return result;
}
int snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int result = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return result;
}
int vsprintf(char *buf, const char *fmt, va_list ap) {
    return vsnprintf(buf, (size_t)-1, fmt, ap);
}
int sprintf(char *buf, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int result = vsprintf(buf, fmt, ap);
    va_end(ap);
    return result;
}

struct scan_input {
    FILE *stream;
    const char *text;
    size_t pos;
    int pushed;
    long consumed;
};
static int scan_getc(struct scan_input *in) {
    int c;
    if (in->pushed >= 0) {
        c = in->pushed;
        in->pushed = -1;
    } else if (in->stream) {
        c = fgetc(in->stream);
    } else if (!in->text[in->pos]) {
        return EOF;
    } else {
        c = (unsigned char)in->text[in->pos++];
    }
    if (c != EOF) in->consumed++;
    return c;
}
static void scan_ungetc(struct scan_input *in, int c) {
    if (c != EOF) {
        in->pushed = c;
        in->consumed--;
    }
}
static int scan_core(struct scan_input *in, const char *fmt, va_list ap) {
    int assigned = 0;
    while (*fmt) {
        if (isspace((unsigned char)*fmt)) {
            int c;
            do {
                c = scan_getc(in);
            } while (c != EOF && isspace(c));
            scan_ungetc(in, c);
            fmt++;
            continue;
        }
        if (*fmt != '%') {
            int c = scan_getc(in);
            if (c != *fmt) {
                scan_ungetc(in, c);
                return assigned ? assigned : EOF;
            }
            fmt++;
            continue;
        }
        fmt++;
        if (*fmt == '%') {
            int c = scan_getc(in);
            if (c != '%') {
                scan_ungetc(in, c);
                return assigned;
            }
            fmt++;
            continue;
        }
        int suppress = 0;
        if (*fmt == '*') { suppress = 1; fmt++; }
        int width = 0;
        while (isdigit((unsigned char)*fmt)) {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }
        int length = 0;
        if (*fmt == 'l') {
            length = 1;
            fmt++;
            if (*fmt == 'l') { length = 2; fmt++; }
        } else if (*fmt == 'h') {
            fmt++;
            if (*fmt == 'h') fmt++;
        }
        char spec = *fmt ? *fmt++ : 0;
        if (spec == 'n') {
            if (!suppress) {
                if (length == 2) *va_arg(ap, long long *) = in->consumed;
                else if (length == 1) *va_arg(ap, long *) = in->consumed;
                else *va_arg(ap, int *) = (int)in->consumed;
            }
            continue;
        }
        if (spec == 'c') {
            int count = width > 0 ? width : 1;
            char *target = suppress ? NULL : va_arg(ap, char *);
            int read_count = 0;
            for (int i = 0; i < count; i++) {
                int c = scan_getc(in);
                if (c == EOF) break;
                if (target) target[read_count] = (char)c;
                read_count++;
            }
            if (read_count == 0) return assigned ? assigned : EOF;
            if (!suppress) assigned++;
            continue;
        }
        int c;
        do {
            c = scan_getc(in);
        } while (c != EOF && isspace(c));
        if (c == EOF) return assigned ? assigned : EOF;
        if (spec == 's') {
            char *target = suppress ? NULL : va_arg(ap, char *);
            int count = 0;
            while (c != EOF && !isspace(c)) {
                if (width && count >= width) break;
                if (target) target[count] = (char)c;
                count++;
                c = scan_getc(in);
            }
            scan_ungetc(in, c);
            if (target) target[count] = 0;
            if (!suppress) assigned++;
            continue;
        }
        char buffer[128];
        int count = 0;
        if (c == '-' || c == '+') {
            buffer[count++] = (char)c;
            c = scan_getc(in);
        }
        if (spec == 'x' || spec == 'X' || spec == 'i') {
            if (c == '0') {
                buffer[count++] = (char)c;
                c = scan_getc(in);
                if (c == 'x' || c == 'X') {
                    buffer[count++] = (char)c;
                    c = scan_getc(in);
                }
            }
        }
        int any_digit = 0;
        while (c != EOF && count < 120 && (!width || count < width)) {
            int valid = spec == 'f' || spec == 'e' || spec == 'g' ?
                        (isdigit(c) || c == '.' || c == 'e' || c == 'E' || c == '-' || c == '+') :
                        spec == 'x' || spec == 'X' || spec == 'i' ? isxdigit(c) :
                        spec == 'o' ? (c >= '0' && c <= '7') : isdigit(c);
            if (!valid) break;
            if (isdigit(c) || isxdigit(c)) any_digit = 1;
            buffer[count++] = (char)c;
            c = scan_getc(in);
        }
        scan_ungetc(in, c);
        buffer[count] = 0;
        if (!any_digit) return assigned;
        if (!suppress) {
            if (spec == 'f' || spec == 'e' || spec == 'g') {
                if (length) *va_arg(ap, double *) = strtod(buffer, NULL);
                else *va_arg(ap, float *) = (float)strtod(buffer, NULL);
            } else if (spec == 'u' || spec == 'x' || spec == 'X' || spec == 'o') {
                int base = spec == 'x' || spec == 'X' ? 16 : spec == 'o' ? 8 : 10;
                unsigned long value = strtoul(buffer, NULL, base);
                if (length == 2) *va_arg(ap, unsigned long long *) = value;
                else if (length == 1) *va_arg(ap, unsigned long *) = value;
                else *va_arg(ap, unsigned int *) = (unsigned int)value;
            } else {
                int base = spec == 'i' ? 0 : 10;
                long value = strtol(buffer, NULL, base);
                if (length == 2) *va_arg(ap, long long *) = value;
                else if (length == 1) *va_arg(ap, long *) = value;
                else *va_arg(ap, int *) = (int)value;
            }
            assigned++;
        }
    }
    return assigned;
}
int fscanf(FILE *stream, const char *fmt, ...) {
    struct scan_input in = { stream, NULL, 0, -1, 0 };
    va_list ap;
    va_start(ap, fmt);
    int result = scan_core(&in, fmt, ap);
    va_end(ap);
    return result;
}
int scanf(const char *fmt, ...) {
    struct scan_input in = { stdin, NULL, 0, -1, 0 };
    va_list ap;
    va_start(ap, fmt);
    int result = scan_core(&in, fmt, ap);
    va_end(ap);
    return result;
}
int vfscanf(FILE *stream, const char *fmt, va_list ap) {
    struct scan_input in = { stream, NULL, 0, -1, 0 };
    return scan_core(&in, fmt, ap);
}
int vscanf(const char *fmt, va_list ap) {
    struct scan_input in = { stdin, NULL, 0, -1, 0 };
    return scan_core(&in, fmt, ap);
}
int vsscanf(const char *str, const char *fmt, va_list ap) {
    struct scan_input in = { NULL, str, 0, -1, 0 };
    return scan_core(&in, fmt, ap);
}
int sscanf(const char *str, const char *fmt, ...) {
    struct scan_input in = { NULL, str, 0, -1, 0 };
    va_list ap;
    va_start(ap, fmt);
    int result = scan_core(&in, fmt, ap);
    va_end(ap);
    return result;
}
void setbuf(FILE *stream, char *buffer) {
    (void)stream;
    (void)buffer;
}
int setvbuf(FILE *stream, char *buffer, int mode, size_t size) {
    (void)stream;
    (void)buffer;
    (void)mode;
    (void)size;
    return 0;
}

static int mode_flags(const char *mode) {
    int plus = 0;
    for (int i = 1; mode[i]; i++) {
        if (mode[i] == '+') plus = 1;
        else if (mode[i] != 'b' && mode[i] != 'e' && mode[i] != 'x') return -1;
    }
    if (mode[0] == 'r') return plus ? O_RDWR : O_RDONLY;
    if (mode[0] == 'w') return (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_TRUNC;
    if (mode[0] == 'a') return (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_APPEND;
    return -1;
}
static FILE *wrap_fd(int fd, int flags) {
    FILE *stream = malloc(sizeof(FILE));
    if (!stream) return NULL;
    memset(stream, 0, sizeof(*stream));
    stream->fd = fd;
    stream->flags = flags;
    stream->ungetc_char = -1;
    return stream;
}
FILE *fdopen(int fd, const char *mode) {
    int flags = mode_flags(mode);
    if (flags < 0 || fd < 0) {
        errno = EINVAL;
        return NULL;
    }
    return wrap_fd(fd, flags);
}
FILE *freopen(const char *path, const char *mode, FILE *stream) {
    if (!stream || stream->mem_ptr) {
        errno = EINVAL;
        return NULL;
    }
    if (!path) return stream;
    int flags = mode_flags(mode);
    if (flags < 0) {
        errno = EINVAL;
        return NULL;
    }
    int fd = open(path, flags, 0666);
    if (fd < 0) return NULL;
    close(stream->fd);
    stream->fd = fd;
    stream->flags = flags;
    stream->eof = 0;
    stream->error = 0;
    stream->ungetc_char = -1;
    stream->buffer_pos = 0;
    stream->buffer_len = 0;
    return stream;
}
FILE *tmpfile(void) {
    char path[] = "/tmp/tmpXXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) {
        char fallback[] = "tmpXXXXXX";
        fd = mkstemp(fallback);
        if (fd < 0) return NULL;
        unlink(fallback);
    } else {
        unlink(path);
    }
    FILE *stream = wrap_fd(fd, O_RDWR);
    if (!stream) close(fd);
    return stream;
}
char *tmpnam(char *s) {
    static char buffer[L_tmpnam];
    static unsigned int counter;
    char *out = s ? s : buffer;
    for (int attempt = 0; attempt < 1000; attempt++) {
        counter++;
        snprintf(out, L_tmpnam, "/tmp/tmp%ld_%u", (long)getpid(), counter);
        if (access(out, 0) != 0) return out;
    }
    errno = EEXIST;
    return NULL;
}
int fileno(FILE *stream) {
    if (!stream || stream->mem_ptr) {
        errno = EBADF;
        return -1;
    }
    return stream->fd;
}
int getc_unlocked(FILE *stream) { return fgetc(stream); }
int putc_unlocked(int c, FILE *stream) { return fputc(c, stream); }
int getchar_unlocked(void) { return fgetc(stdin); }
void flockfile(FILE *stream) { (void)stream; }
void funlockfile(FILE *stream) { (void)stream; }
int ftrylockfile(FILE *stream) { (void)stream; return 0; }
int fseeko(FILE *stream, off_t offset, int whence) {
    return fseek(stream, (long)offset, whence);
}
off_t ftello(FILE *stream) {
    return (off_t)ftell(stream);
}
struct popen_entry {
    FILE *stream;
    pid_t pid;
};
static struct popen_entry popen_table[16];
FILE *popen(const char *command, const char *mode) {
    int reading;
    if (mode[0] == 'r') reading = 1;
    else if (mode[0] == 'w') reading = 0;
    else {
        errno = EINVAL;
        return NULL;
    }
    int slot = -1;
    for (int i = 0; i < 16; i++) {
        if (!popen_table[i].stream) { slot = i; break; }
    }
    if (slot < 0) {
        errno = EMFILE;
        return NULL;
    }
    int pipefd[2];
    if (pipe(pipefd) < 0) return NULL;
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return NULL;
    }
    if (pid == 0) {
        if (reading) {
            dup2(pipefd[1], 1);
        } else {
            dup2(pipefd[0], 0);
        }
        close(pipefd[0]);
        close(pipefd[1]);
        char *argv[] = { "sh", "-c", (char *)command, NULL };
        execve("/bin/sh", argv, environ);
        _exit(127);
    }
    close(reading ? pipefd[1] : pipefd[0]);
    FILE *stream = wrap_fd(reading ? pipefd[0] : pipefd[1], reading ? O_RDONLY : O_WRONLY);
    if (!stream) {
        close(reading ? pipefd[0] : pipefd[1]);
        int status;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        return NULL;
    }
    popen_table[slot].stream = stream;
    popen_table[slot].pid = pid;
    return stream;
}
int pclose(FILE *stream) {
    int slot = -1;
    for (int i = 0; i < 16; i++) {
        if (popen_table[i].stream == stream) { slot = i; break; }
    }
    if (slot < 0) {
        errno = EINVAL;
        return -1;
    }
    pid_t pid = popen_table[slot].pid;
    popen_table[slot].stream = NULL;
    popen_table[slot].pid = 0;
    fclose(stream);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return status;
}
