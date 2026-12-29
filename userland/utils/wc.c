#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
static void count_stream(FILE *file, long *lines, long *words, long *bytes) {
    int c;
    int in_word = 0;
    *lines = *words = *bytes = 0;
    while ((c = fgetc(file)) != EOF) {
        (*bytes)++;
        if (c == '\n') (*lines)++;
        if (isspace(c)) in_word = 0;
        else if (!in_word) {
            in_word = 1;
            (*words)++;
        }
    }
}
int main(int argc, char **argv) {
    int show_lines = 0, show_words = 0, show_bytes = 0;
    const char *paths[64];
    int path_count = 0;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1]) {
            if (strchr(argv[i], 'l')) show_lines = 1;
            if (strchr(argv[i], 'w')) show_words = 1;
            if (strchr(argv[i], 'c')) show_bytes = 1;
        } else if (path_count < 64) paths[path_count++] = argv[i];
    }
    if (!show_lines && !show_words && !show_bytes) show_lines = show_words = show_bytes = 1;
    long total_lines = 0, total_words = 0, total_bytes = 0;
    int result = 0;
    if (path_count == 0) {
        long lines, words, bytes;
        count_stream(stdin, &lines, &words, &bytes);
        if (show_lines) printf("%ld ", lines);
        if (show_words) printf("%ld ", words);
        if (show_bytes) printf("%ld ", bytes);
        printf("\n");
        return 0;
    }
    for (int i = 0; i < path_count; i++) {
        FILE *file = fopen(paths[i], "r");
        if (!file) {
            fprintf(stderr, "wc: %s: %s\n", paths[i], strerror(errno));
            result = 1;
            continue;
        }
        long lines, words, bytes;
        count_stream(file, &lines, &words, &bytes);
        fclose(file);
        total_lines += lines;
        total_words += words;
        total_bytes += bytes;
        if (show_lines) printf("%ld ", lines);
        if (show_words) printf("%ld ", words);
        if (show_bytes) printf("%ld ", bytes);
        printf("%s\n", paths[i]);
    }
    if (path_count > 1) {
        if (show_lines) printf("%ld ", total_lines);
        if (show_words) printf("%ld ", total_words);
        if (show_bytes) printf("%ld ", total_bytes);
        printf("total\n");
    }
    return result;
}
