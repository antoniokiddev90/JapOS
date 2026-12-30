#include <ctype.h>
#include <fnmatch.h>
#include <string.h>
static int match_here(const char *pattern, const char *string, int flags);
static int fold(int c, int flags) {
    return (flags & FNM_CASEFOLD) ? tolower(c) : c;
}
static int match_class(const char **pattern, char c, int flags) {
    const char *p = *pattern;
    int negate = 0;
    if (*p == '!' || *p == '^') {
        negate = 1;
        p++;
    }
    int matched = 0;
    int first = 1;
    while (*p && (*p != ']' || first)) {
        first = 0;
        if (p[0] == '[' && p[1] == ':') {
            const char *end = strstr(p + 2, ":]");
            if (end) {
                size_t len = (size_t)(end - (p + 2));
                int result = 0;
                if (len == 5 && strncmp(p + 2, "alpha", 5) == 0) result = isalpha((unsigned char)c);
                else if (len == 5 && strncmp(p + 2, "digit", 5) == 0) result = isdigit((unsigned char)c);
                else if (len == 5 && strncmp(p + 2, "alnum", 5) == 0) result = isalnum((unsigned char)c);
                else if (len == 5 && strncmp(p + 2, "space", 5) == 0) result = isspace((unsigned char)c);
                else if (len == 5 && strncmp(p + 2, "upper", 5) == 0) result = isupper((unsigned char)c);
                else if (len == 5 && strncmp(p + 2, "lower", 5) == 0) result = islower((unsigned char)c);
                else if (len == 5 && strncmp(p + 2, "print", 5) == 0) result = isprint((unsigned char)c);
                else if (len == 5 && strncmp(p + 2, "punct", 5) == 0) result = ispunct((unsigned char)c);
                else if (len == 6 && strncmp(p + 2, "xdigit", 6) == 0) result = isxdigit((unsigned char)c);
                else if (len == 5 && strncmp(p + 2, "cntrl", 5) == 0) result = iscntrl((unsigned char)c);
                else if (len == 5 && strncmp(p + 2, "graph", 5) == 0) result = isgraph((unsigned char)c);
                else if (len == 5 && strncmp(p + 2, "blank", 5) == 0) result = isblank((unsigned char)c);
                if (result) matched = 1;
                p = end + 2;
                continue;
            }
        }
        char low = *p;
        if (low == '\\' && !(flags & FNM_NOESCAPE) && p[1]) {
            p++;
            low = *p;
        }
        if (p[1] == '-' && p[2] && p[2] != ']') {
            char high = p[2];
            if (high == '\\' && !(flags & FNM_NOESCAPE) && p[3]) high = p[3];
            if (fold((unsigned char)low, flags) <= fold((unsigned char)c, flags) &&
                fold((unsigned char)c, flags) <= fold((unsigned char)high, flags))
                matched = 1;
            p += 3;
            if (p[-1] == '\\' && !(flags & FNM_NOESCAPE)) p++;
        } else {
            if (fold((unsigned char)low, flags) == fold((unsigned char)c, flags))
                matched = 1;
            p++;
        }
    }
    if (*p == ']') p++;
    *pattern = p;
    return negate ? !matched : matched;
}
static int match_here(const char *pattern, const char *string, int flags) {
    while (*pattern) {
        char pc = *pattern;
        if (pc == '*') {
            while (*pattern == '*') pattern++;
            if (!*pattern) {
                if (flags & FNM_PATHNAME) return strchr(string, '/') == NULL;
                return 1;
            }
            for (const char *s = string;; s++) {
                if (match_here(pattern, s, flags)) return 1;
                if (!*s) return 0;
                if ((flags & FNM_PATHNAME) && *s == '/') return 0;
                if ((flags & FNM_PERIOD) && s == string && *s == '.') return 0;
            }
        }
        if (!*string) return 0;
        if (pc == '?') {
            if ((flags & FNM_PATHNAME) && *string == '/') return 0;
            pattern++;
            string++;
            continue;
        }
        if (pc == '[') {
            if ((flags & FNM_PATHNAME) && *string == '/') return 0;
            const char *p = pattern + 1;
            if (!match_class(&p, *string, flags)) return 0;
            pattern = p;
            string++;
            continue;
        }
        if (pc == '\\' && !(flags & FNM_NOESCAPE) && pattern[1]) {
            pattern++;
            pc = *pattern;
        }
        if (fold((unsigned char)pc, flags) != fold((unsigned char)*string, flags))
            return 0;
        pattern++;
        string++;
    }
    if (*string == 0) return 1;
    if ((flags & FNM_LEADING_DIR) && *string == '/') return 1;
    return 0;
}
int fnmatch(const char *pattern, const char *string, int flags) {
    if ((flags & FNM_PERIOD) && string[0] == '.' && pattern[0] != '.')
        return FNM_NOMATCH;
    return match_here(pattern, string, flags) ? 0 : FNM_NOMATCH;
}
