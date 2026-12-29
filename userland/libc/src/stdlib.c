#include <ctype.h>
#include <fcntl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

int atoi(const char *s) { return (int)strtol(s, NULL, 10); }
long atol(const char *s) { return strtol(s, NULL, 10); }
long strtol(const char *s, char **end, int base) {
    const char *start = s;
    while (isspace((unsigned char)*s)) s++;
    int neg = 0;
    if (*s == '-') { neg = 1; s++; }
    else if (*s == '+') s++;
    if (base == 0) {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) base = 16;
        else if (s[0] == '0') base = 8;
        else base = 10;
    }
    if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    unsigned long value = 0;
    int any = 0;
    for (;;) {
        int digit;
        if (*s >= '0' && *s <= '9') digit = *s - '0';
        else if (*s >= 'a' && *s <= 'z') digit = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'Z') digit = *s - 'A' + 10;
        else break;
        if (digit >= base) break;
        value = value * (unsigned long)base + (unsigned long)digit;
        s++;
        any = 1;
    }
    if (end) *end = (char *)(any ? s : start);
    return neg ? -(long)value : (long)value;
}
unsigned long strtoul(const char *s, char **end, int base) {
    while (isspace((unsigned char)*s)) s++;
    int neg = 0;
    if (*s == '-') { neg = 1; s++; }
    else if (*s == '+') s++;
    char *finish = NULL;
    long value = strtol(s, &finish, base);
    if (end) *end = finish;
    return neg ? (unsigned long)-value : (unsigned long)value;
}
long long strtoll(const char *s, char **end, int base) {
    return (long long)strtol(s, end, base);
}
unsigned long long strtoull(const char *s, char **end, int base) {
    return (unsigned long long)strtoul(s, end, base);
}
static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static int word_match(const char *s, const char *word) {
    while (*word) {
        char c = *s;
        if (c >= 'A' && c <= 'Z') c = c - 'A' + 'a';
        if (c != *word) return 0;
        s++;
        word++;
    }
    return 1;
}
double strtod(const char *s, char **end) {
    const char *start = s;
    while (isspace((unsigned char)*s)) s++;
    int neg = 0;
    if (*s == '-') { neg = 1; s++; }
    else if (*s == '+') s++;
    if (word_match(s, "infinity")) {
        if (end) *end = (char *)(s + 8);
        return neg ? -__builtin_huge_val() : __builtin_huge_val();
    }
    if (word_match(s, "inf")) {
        if (end) *end = (char *)(s + 3);
        return neg ? -__builtin_huge_val() : __builtin_huge_val();
    }
    if (word_match(s, "nan")) {
        const char *finish = s + 3;
        if (*finish == '(') {
            const char *scan = finish + 1;
            while ((*scan >= '0' && *scan <= '9') || (*scan >= 'a' && *scan <= 'z') ||
                   (*scan >= 'A' && *scan <= 'Z') || *scan == '_') scan++;
            if (*scan == ')') finish = scan + 1;
        }
        if (end) *end = (char *)finish;
        double value = __builtin_nan("");
        return neg ? -value : value;
    }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X') &&
        (hex_digit(s[2]) >= 0 || (s[2] == '.' && hex_digit(s[3]) >= 0))) {
        s += 2;
        double value = 0;
        int any = 0;
        while (hex_digit(*s) >= 0) {
            value = value * 16 + hex_digit(*s);
            s++;
            any = 1;
        }
        if (*s == '.') {
            s++;
            double place = 1.0 / 16.0;
            while (hex_digit(*s) >= 0) {
                value += hex_digit(*s) * place;
                place /= 16;
                s++;
                any = 1;
            }
        }
        if (any && (*s == 'p' || *s == 'P')) {
            const char *exp_start = s;
            s++;
            int exp_neg = 0;
            if (*s == '-') { exp_neg = 1; s++; }
            else if (*s == '+') s++;
            if (isdigit((unsigned char)*s)) {
                int exponent = 0;
                while (isdigit((unsigned char)*s)) {
                    if (exponent < 100000) exponent = exponent * 10 + (*s - '0');
                    s++;
                }
                while (exponent > 0) {
                    int step = exponent > 500 ? 500 : exponent;
                    double factor = 1;
                    for (int i = 0; i < step; i++) factor *= 2;
                    value = exp_neg ? value / factor : value * factor;
                    exponent -= step;
                    if (value == 0 || value > 1.7976931348623157e308) break;
                }
            } else {
                s = exp_start;
            }
        }
        if (end) *end = (char *)(any ? s : start);
        if (value > 1.7976931348623157e308) errno = ERANGE;
        return neg ? -value : value;
    }
    double value = 0;
    int any = 0;
    while (isdigit((unsigned char)*s)) {
        value = value * 10 + (*s - '0');
        s++;
        any = 1;
    }
    if (*s == '.') {
        s++;
        double place = 0.1;
        while (isdigit((unsigned char)*s)) {
            value += (*s - '0') * place;
            place /= 10;
            s++;
            any = 1;
        }
    }
    if (any && (*s == 'e' || *s == 'E')) {
        const char *exp_start = s;
        s++;
        int exp_neg = 0;
        if (*s == '-') { exp_neg = 1; s++; }
        else if (*s == '+') s++;
        if (isdigit((unsigned char)*s)) {
            int exponent = 0;
            while (isdigit((unsigned char)*s)) {
                if (exponent < 100000) exponent = exponent * 10 + (*s - '0');
                s++;
            }
            while (exponent > 0) {
                int step = exponent > 300 ? 300 : exponent;
                double factor = 1;
                for (int i = 0; i < step; i++) factor *= 10;
                value = exp_neg ? value / factor : value * factor;
                exponent -= step;
                if (value == 0 || value > 1.7976931348623157e308) break;
            }
        } else {
            s = exp_start;
        }
    }
    if (end) *end = (char *)(any ? s : start);
    if (value > 1.7976931348623157e308) errno = ERANGE;
    return neg ? -value : value;
}
static int env_count(void) {
    int count = 0;
    if (environ) while (environ[count]) count++;
    return count;
}
char *getenv(const char *name) {
    size_t len = strlen(name);
    if (!environ) return NULL;
    for (int i = 0; environ[i]; i++) {
        if (strncmp(environ[i], name, len) == 0 && environ[i][len] == '=') return environ[i] + len + 1;
    }
    return NULL;
}
int setenv(const char *name, const char *value, int overwrite) {
    if (!name || !*name || strchr(name, '=')) {
        errno = EINVAL;
        return -1;
    }
    size_t name_len = strlen(name);
    int count = env_count();
    for (int i = 0; i < count; i++) {
        if (strncmp(environ[i], name, name_len) == 0 && environ[i][name_len] == '=') {
            if (!overwrite) return 0;
            char *entry = malloc(name_len + strlen(value) + 2);
            if (!entry) return -1;
            strcpy(entry, name);
            strcat(entry, "=");
            strcat(entry, value);
            environ[i] = entry;
            return 0;
        }
    }
    char **next = malloc(sizeof(char *) * (size_t)(count + 2));
    if (!next) return -1;
    for (int i = 0; i < count; i++) next[i] = environ[i];
    char *entry = malloc(name_len + strlen(value) + 2);
    strcpy(entry, name);
    strcat(entry, "=");
    strcat(entry, value);
    next[count] = entry;
    next[count + 1] = NULL;
    environ = next;
    return 0;
}
int unsetenv(const char *name) {
    size_t len = strlen(name);
    int count = env_count();
    int write_index = 0;
    for (int i = 0; i < count; i++) {
        if (strncmp(environ[i], name, len) == 0 && environ[i][len] == '=') continue;
        environ[write_index++] = environ[i];
    }
    if (environ) environ[write_index] = NULL;
    return 0;
}
int putenv(char *string) {
    char *equals = strchr(string, '=');
    if (!equals) return unsetenv(string);
    char name[256];
    size_t len = (size_t)(equals - string);
    if (len >= sizeof(name)) return -1;
    memcpy(name, string, len);
    name[len] = 0;
    return setenv(name, equals + 1, 1);
}
static void swap_bytes(char *a, char *b, size_t size) {
    for (size_t i = 0; i < size; i++) {
        char t = a[i];
        a[i] = b[i];
        b[i] = t;
    }
}
void qsort(void *base, size_t count, size_t size, int (*cmp)(const void *, const void *)) {
    char *arr = base;
    if (count < 2) return;
    size_t i = 0, j = count - 1;
    char *pivot = arr + (count / 2) * size;
    while (i <= j) {
        while (cmp(arr + i * size, pivot) < 0) i++;
        while (cmp(arr + j * size, pivot) > 0) j--;
        if (i <= j) {
            swap_bytes(arr + i * size, arr + j * size, size);
            if (pivot == arr + i * size) pivot = arr + j * size;
            else if (pivot == arr + j * size) pivot = arr + i * size;
            i++;
            if (j == 0) break;
            j--;
        }
    }
    if (j > 0) qsort(arr, j + 1, size, cmp);
    if (i < count) qsort(arr + i * size, count - i, size, cmp);
}
void *bsearch(const void *key, const void *base, size_t count, size_t size,
              int (*cmp)(const void *, const void *)) {
    const char *arr = base;
    size_t low = 0, high = count;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        int result = cmp(key, arr + mid * size);
        if (result == 0) return (void *)(arr + mid * size);
        if (result < 0) high = mid;
        else low = mid + 1;
    }
    return NULL;
}
int abs(int x) { return x < 0 ? -x : x; }
long labs(long x) { return x < 0 ? -x : x; }
static unsigned long rand_state = 123456789;
int rand(void) {
    rand_state = rand_state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (int)((rand_state >> 33) & RAND_MAX);
}
void srand(unsigned int seed) {
    rand_state = seed ? seed : 123456789;
}
int system(const char *command) {
    if (!command) return 1;
    pid_t pid = fork();
    if (pid == 0) {
        char *argv[] = { "sh", "-c", (char *)command, NULL };
        execve("/bin/sh", argv, environ);
        _exit(127);
    }
    if (pid < 0) return -1;
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return status;
}
#include <inttypes.h>
intmax_t imaxabs(intmax_t value) {
    return value < 0 ? -value : value;
}
imaxdiv_t imaxdiv(intmax_t numerator, intmax_t denominator) {
    imaxdiv_t result;
    result.quot = numerator / denominator;
    result.rem = numerator % denominator;
    return result;
}
intmax_t strtoimax(const char *text, char **end, int base) {
    return strtoll(text, end, base);
}
uintmax_t strtoumax(const char *text, char **end, int base) {
    return strtoull(text, end, base);
}

static int fill_template(char *tmpl) {
    size_t len = strlen(tmpl);
    if (len < 6 || strcmp(tmpl + len - 6, "XXXXXX") != 0) {
        errno = EINVAL;
        return -1;
    }
    static const char letters[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    unsigned char random_bytes[6];
    if (getrandom(random_bytes, sizeof(random_bytes), 0) != (ssize_t)sizeof(random_bytes)) {
        unsigned long seed = (unsigned long)getpid() * 2654435761UL + (unsigned long)rand();
        for (int i = 0; i < 6; i++) {
            seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
            random_bytes[i] = (unsigned char)(seed >> 33);
        }
    }
    for (int i = 0; i < 6; i++) tmpl[len - 6 + i] = letters[random_bytes[i] % 62];
    return 0;
}
int mkstemp(char *tmpl) {
    for (int attempt = 0; attempt < 128; attempt++) {
        if (fill_template(tmpl) < 0) return -1;
        int fd = open(tmpl, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0) return fd;
        if (errno != EEXIST) return -1;
        size_t len = strlen(tmpl);
        memcpy(tmpl + len - 6, "XXXXXX", 6);
    }
    errno = EEXIST;
    return -1;
}
char *mkdtemp(char *tmpl) {
    for (int attempt = 0; attempt < 128; attempt++) {
        if (fill_template(tmpl) < 0) return NULL;
        if (mkdir(tmpl, 0700) == 0) return tmpl;
        if (errno != EEXIST) return NULL;
        size_t len = strlen(tmpl);
        memcpy(tmpl + len - 6, "XXXXXX", 6);
    }
    errno = EEXIST;
    return NULL;
}
float strtof(const char *s, char **end) {
    return (float)strtod(s, end);
}
long double strtold(const char *s, char **end) {
    return (long double)strtod(s, end);
}

long long llabs(long long x) { return x < 0 ? -x : x; }
div_t div(int numer, int denom) {
    div_t result;
    result.quot = numer / denom;
    result.rem = numer % denom;
    return result;
}
ldiv_t ldiv(long numer, long denom) {
    ldiv_t result;
    result.quot = numer / denom;
    result.rem = numer % denom;
    return result;
}
lldiv_t lldiv(long long numer, long long denom) {
    lldiv_t result;
    result.quot = numer / denom;
    result.rem = numer % denom;
    return result;
}
double atof(const char *s) { return strtod(s, NULL); }
static unsigned long long random_state = 0x9e3779b97f4a7c15ULL;
void srandom(unsigned int seed) {
    random_state = seed ? seed : 0x9e3779b97f4a7c15ULL;
    for (int i = 0; i < 8; i++) random();
}
long random(void) {
    unsigned long long x = random_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    random_state = x;
    return (long)((x * 0x2545f4914f6cdd1dULL) >> 33);
}
char *mktemp(char *tmpl) {
    int fd = mkstemp(tmpl);
    if (fd < 0) return NULL;
    close(fd);
    unlink(tmpl);
    return tmpl;
}
