#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int contains(const char *line, const char *pattern, int ignore_case) {
    if (!ignore_case) return strstr(line, pattern) != NULL;
    size_t pattern_len = strlen(pattern);
    size_t line_len = strlen(line);
    if (pattern_len > line_len) return 0;
    for (size_t i = 0; i + pattern_len <= line_len; i++) {
        if (strncasecmp(line + i, pattern, pattern_len) == 0) return 1;
    }
    return 0;
}
static int grep_stream(FILE *file, const char *pattern, const char *path, int show_path,
                       int line_numbers, int invert, int ignore_case, int count_only) {
    char buffer[4096];
    long line_number = 0;
    long matches = 0;
    while (fgets(buffer, sizeof(buffer), file)) {
        line_number++;
        int match = contains(buffer, pattern, ignore_case);
        if (invert) match = !match;
        if (!match) continue;
        matches++;
        if (count_only) continue;
        if (show_path) printf("%s:", path);
        if (line_numbers) printf("%ld:", line_number);
        fputs(buffer, stdout);
        size_t len = strlen(buffer);
        if (len == 0 || buffer[len - 1] != '\n') printf("\n");
    }
    if (count_only) {
        if (show_path) printf("%s:", path);
        printf("%ld\n", matches);
    }
    return matches > 0 ? 0 : 1;
}
int main(int argc, char **argv) {
    int line_numbers = 0, invert = 0, ignore_case = 0, count_only = 0;
    const char *pattern = NULL;
    const char *paths[64];
    int path_count = 0;
    for (int i = 1; i < argc; i++) {
        if (!pattern && argv[i][0] == '-' && argv[i][1] && strcmp(argv[i], "-") != 0) {
            if (strchr(argv[i], 'n')) line_numbers = 1;
            if (strchr(argv[i], 'v')) invert = 1;
            if (strchr(argv[i], 'i')) ignore_case = 1;
            if (strchr(argv[i], 'c')) count_only = 1;
        } else if (!pattern) pattern = argv[i];
        else if (path_count < 64) paths[path_count++] = argv[i];
    }
    if (!pattern) {
        fprintf(stderr, "usage: grep [-nvic] <pattern> [file]...\n");
        return 2;
    }
    if (path_count == 0) {
        return grep_stream(stdin, pattern, "", 0, line_numbers, invert, ignore_case, count_only);
    }
    int result = 1;
    for (int i = 0; i < path_count; i++) {
        FILE *file = fopen(paths[i], "r");
        if (!file) {
            fprintf(stderr, "grep: %s: %s\n", paths[i], strerror(errno));
            result = 2;
            continue;
        }
        int status = grep_stream(file, pattern, paths[i], path_count > 1,
                                 line_numbers, invert, ignore_case, count_only);
        fclose(file);
        if (status == 0) result = 0;
    }
    return result;
}
