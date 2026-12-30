#include <dirent.h>
#include <errno.h>
#include <glob.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
static int match_here(const char *pattern, const char *text);
static int match_class(const char *pattern, char c, const char **rest) {
    int negate = 0;
    const char *p = pattern + 1;
    if (*p == '!' || *p == '^') {
        negate = 1;
        p++;
    }
    int matched = 0;
    int first = 1;
    while (*p && (*p != ']' || first)) {
        first = 0;
        if (p[1] == '-' && p[2] && p[2] != ']') {
            if (c >= p[0] && c <= p[2]) matched = 1;
            p += 3;
        } else {
            if (*p == c) matched = 1;
            p++;
        }
    }
    if (*p != ']') return -1;
    *rest = p + 1;
    return matched != negate;
}
static int match_here(const char *pattern, const char *text) {
    while (*pattern) {
        if (*pattern == '*') {
            while (*pattern == '*') pattern++;
            if (!*pattern) return 1;
            for (const char *t = text;; t++) {
                if (match_here(pattern, t)) return 1;
                if (!*t) return 0;
            }
        }
        if (!*text) return 0;
        if (*pattern == '?') {
            pattern++;
            text++;
            continue;
        }
        if (*pattern == '[') {
            const char *rest = NULL;
            int result = match_class(pattern, *text, &rest);
            if (result < 0) {
                if (*text != '[') return 0;
                pattern++;
                text++;
                continue;
            }
            if (!result) return 0;
            pattern = rest;
            text++;
            continue;
        }
        if (*pattern == '\\' && pattern[1]) pattern++;
        if (*pattern != *text) return 0;
        pattern++;
        text++;
    }
    return *text == 0;
}
static int has_magic(const char *text) {
    for (; *text; text++)
        if (*text == '*' || *text == '?' || *text == '[') return 1;
    return 0;
}
struct glob_state {
    glob_t *result;
    size_t capacity;
    int flags;
    int (*errfunc)(const char *path, int error);
};
static int glob_stat(struct glob_state *state, const char *path, struct stat *st) {
    if ((state->flags & GLOB_ALTDIRFUNC) && state->result->gl_stat)
        return state->result->gl_stat(path, st);
    return stat(path, st);
}
static int glob_push(struct glob_state *state, const char *path) {
    glob_t *result = state->result;
    if (result->gl_pathc + 2 > state->capacity) {
        size_t next = state->capacity ? state->capacity * 2 : 16;
        char **grown = realloc(result->gl_pathv, next * sizeof(char *));
        if (!grown) return -1;
        result->gl_pathv = grown;
        state->capacity = next;
    }
    char *copy = strdup(path);
    if (!copy) return -1;
    result->gl_pathv[result->gl_pathc++] = copy;
    result->gl_pathv[result->gl_pathc] = NULL;
    return 0;
}
static char *join_path(const char *dir, const char *name) {
    size_t dir_len = strlen(dir);
    size_t name_len = strlen(name);
    int slash = dir_len > 0 && dir[dir_len - 1] != '/';
    char *joined = malloc(dir_len + slash + name_len + 1);
    if (!joined) return NULL;
    memcpy(joined, dir, dir_len);
    if (slash) joined[dir_len++] = '/';
    memcpy(joined + dir_len, name, name_len + 1);
    return joined;
}
static int glob_walk(struct glob_state *state, const char *dir, const char *pattern);
static int glob_component(struct glob_state *state, const char *dir, const char *component, const char *rest) {
    if (!has_magic(component)) {
        char *path = dir[0] ? join_path(dir, component) : strdup(component);
        if (!path) return -1;
        int result;
        if (rest) {
            struct stat st;
            result = glob_stat(state, path, &st) == 0 && S_ISDIR(st.st_mode) ? glob_walk(state, path, rest) : 0;
        } else {
            struct stat st;
            result = glob_stat(state, path, &st) == 0 ? glob_push(state, path) : 0;
        }
        free(path);
        return result;
    }
    int use_alt = (state->flags & GLOB_ALTDIRFUNC) && state->result->gl_opendir;
    void *handle = use_alt ? state->result->gl_opendir(dir[0] ? dir : ".")
                           : (void *)opendir(dir[0] ? dir : ".");
    if (!handle) {
        if (state->errfunc && state->errfunc(dir[0] ? dir : ".", errno)) return -2;
        return state->flags & GLOB_ERR ? -2 : 0;
    }
    struct dirent *entry;
    int result = 0;
    while ((entry = use_alt ? state->result->gl_readdir(handle)
                            : readdir((DIR *)handle)) != NULL) {
        if (entry->d_name[0] == '.' && component[0] != '.') continue;
        if (!match_here(component, entry->d_name)) continue;
        char *path = dir[0] ? join_path(dir, entry->d_name) : strdup(entry->d_name);
        if (!path) {
            result = -1;
            break;
        }
        if (rest) {
            struct stat st;
            if (glob_stat(state, path, &st) == 0 && S_ISDIR(st.st_mode)) result = glob_walk(state, path, rest);
        } else {
            result = glob_push(state, path);
        }
        free(path);
        if (result) break;
    }
    if (use_alt) state->result->gl_closedir(handle);
    else closedir((DIR *)handle);
    return result;
}
static int glob_walk(struct glob_state *state, const char *dir, const char *pattern) {
    const char *slash = strchr(pattern, '/');
    if (!slash) return glob_component(state, dir, pattern, NULL);
    size_t len = (size_t)(slash - pattern);
    char *component = strndup(pattern, len);
    if (!component) return -1;
    const char *rest = slash + 1;
    while (*rest == '/') rest++;
    int result = glob_component(state, dir, component, *rest ? rest : NULL);
    free(component);
    return result;
}
static int compare_paths(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}
int glob(const char *pattern, int flags, int (*errfunc)(const char *path, int error), glob_t *result) {
    if (!pattern || !result) {
        errno = EINVAL;
        return GLOB_ABORTED;
    }
    if (!(flags & GLOB_APPEND)) {
        result->gl_pathc = 0;
        result->gl_pathv = NULL;
        result->gl_offs = 0;
    }
    result->gl_flags = flags;
    struct glob_state state;
    state.result = result;
    state.capacity = result->gl_pathc + 1;
    state.flags = flags;
    state.errfunc = errfunc;
    size_t before = result->gl_pathc;
    int walk;
    if (pattern[0] == '/') {
        walk = glob_walk(&state, "/", pattern + 1);
    } else {
        walk = glob_walk(&state, "", pattern);
    }
    if (walk == -1) return GLOB_NOSPACE;
    if (walk == -2) return GLOB_ABORTED;
    if (result->gl_pathc == before) {
        if (flags & GLOB_NOCHECK) {
            if (glob_push(&state, pattern) < 0) return GLOB_NOSPACE;
        } else {
            return GLOB_NOMATCH;
        }
    }
    if (!(flags & GLOB_NOSORT) && result->gl_pathc > before + 1)
        qsort(result->gl_pathv + before, result->gl_pathc - before, sizeof(char *), compare_paths);
    return 0;
}
void globfree(glob_t *result) {
    if (!result) return;
    for (size_t i = 0; i < result->gl_pathc; i++) free(result->gl_pathv[i]);
    free(result->gl_pathv);
    result->gl_pathc = 0;
    result->gl_pathv = NULL;
}
