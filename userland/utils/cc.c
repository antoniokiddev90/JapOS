#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#define MAX_ARGS 512
static char *compile_args[MAX_ARGS];
static int compile_count;
static char *link_args[MAX_ARGS];
static int link_count;
static char *inputs[MAX_ARGS];
static int input_count;
static char *temp_files[MAX_ARGS];
static int temp_count;
static void die(const char *message) {
    fprintf(stderr, "cc: %s\n", message);
    exit(1);
}
static void push(char **array, int *count, char *value) {
    if (*count >= MAX_ARGS - 1) die("too many arguments");
    array[(*count)++] = value;
    array[*count] = NULL;
}
static int run(char **argv) {
    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "cc: fork failed: %s\n", strerror(errno));
        return 1;
    }
    if (pid == 0) {
        execv(argv[0], argv);
        fprintf(stderr, "cc: cannot run %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return 1;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}
static int ends_with(const char *path, const char *suffix) {
    size_t path_len = strlen(path);
    size_t suffix_len = strlen(suffix);
    return path_len >= suffix_len && strcmp(path + path_len - suffix_len, suffix) == 0;
}
static char *replace_ext(const char *path, const char *ext) {
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    const char *dot = strrchr(base, '.');
    size_t stem_len = dot ? (size_t)(dot - base) : strlen(base);
    size_t ext_len = strlen(ext);
    char *result = malloc(stem_len + ext_len + 1);
    if (!result) die("out of memory");
    memcpy(result, base, stem_len);
    memcpy(result + stem_len, ext, ext_len + 1);
    return result;
}
static char *make_temp(const char *suffix) {
    char *path = malloc(strlen("/tmp/cc-XXXXXX") + strlen(suffix) + 1);
    if (!path) die("out of memory");
    strcpy(path, "/tmp/cc-XXXXXX");
    int fd = mkstemp(path);
    if (fd < 0) {
        fprintf(stderr, "cc: mkstemp failed: %s\n", strerror(errno));
        exit(1);
    }
    close(fd);
    if (suffix[0]) {
        char *renamed = malloc(strlen(path) + strlen(suffix) + 1);
        if (!renamed) die("out of memory");
        strcpy(renamed, path);
        strcat(renamed, suffix);
        if (rename(path, renamed) < 0) {
            fprintf(stderr, "cc: rename failed: %s\n", strerror(errno));
            exit(1);
        }
        free(path);
        path = renamed;
    }
    push(temp_files, &temp_count, path);
    return path;
}
static void cleanup(void) {
    for (int i = 0; i < temp_count; i++) unlink(temp_files[i]);
}
static int compile_to_asm(char *input, char *output) {
    char *argv[MAX_ARGS];
    int count = 0;
    push(argv, &count, "/bin/chibicc");
    push(argv, &count, "-S");
    for (int i = 0; i < compile_count; i++) push(argv, &count, compile_args[i]);
    push(argv, &count, "-o");
    push(argv, &count, output);
    push(argv, &count, input);
    return run(argv);
}
static int assemble(char *input, char *output) {
    char *argv[8];
    int count = 0;
    push(argv, &count, "/bin/as");
    push(argv, &count, "-o");
    push(argv, &count, output);
    push(argv, &count, input);
    return run(argv);
}
int main(int argc, char **argv) {
    atexit(cleanup);
    char *output = NULL;
    int mode = 0;
    int passthrough = 0;
    for (int i = 1; i < argc; i++) {
        char *arg = argv[i];
        if (!strcmp(arg, "-o")) {
            if (++i >= argc) die("missing argument for -o");
            output = argv[i];
        } else if (!strncmp(arg, "-o", 2) && arg[2]) {
            output = arg + 2;
        } else if (!strcmp(arg, "-S")) {
            mode = 1;
        } else if (!strcmp(arg, "-c")) {
            mode = 2;
        } else if (!strcmp(arg, "-E") || !strcmp(arg, "-M") || !strcmp(arg, "-###")) {
            passthrough = 1;
            push(compile_args, &compile_count, arg);
        } else if (!strcmp(arg, "-shared")) {
            die("shared libraries are not supported");
        } else if (!strcmp(arg, "-static")) {
        } else if (!strncmp(arg, "-l", 2) && arg[2]) {
            push(link_args, &link_count, arg);
        } else if (!strcmp(arg, "-L")) {
            if (++i >= argc) die("missing argument for -L");
            push(link_args, &link_count, "-L");
            push(link_args, &link_count, argv[i]);
        } else if (!strncmp(arg, "-L", 2) && arg[2]) {
            push(link_args, &link_count, arg);
        } else if (!strncmp(arg, "-Wl,", 4)) {
            char *copy = strdup(arg + 4);
            if (!copy) die("out of memory");
            char *part = strtok(copy, ",");
            while (part) {
                push(link_args, &link_count, part);
                part = strtok(NULL, ",");
            }
        } else if (!strcmp(arg, "-Xlinker")) {
            if (++i >= argc) die("missing argument for -Xlinker");
            push(link_args, &link_count, argv[i]);
        } else if (!strcmp(arg, "-I") || !strcmp(arg, "-D") || !strcmp(arg, "-U") ||
                   !strcmp(arg, "-include") || !strcmp(arg, "-x") || !strcmp(arg, "-idirafter") ||
                   !strcmp(arg, "-MF") || !strcmp(arg, "-MT") || !strcmp(arg, "-MQ")) {
            if (i + 1 >= argc) die("missing argument for compiler option");
            push(compile_args, &compile_count, arg);
            push(compile_args, &compile_count, argv[++i]);
        } else if (arg[0] == '-' && arg[1]) {
            push(compile_args, &compile_count, arg);
        } else {
            push(inputs, &input_count, arg);
        }
    }
    if (input_count == 0) die("no input files");
    if (passthrough) {
        char *args[MAX_ARGS];
        int count = 0;
        push(args, &count, "/bin/chibicc");
        for (int i = 0; i < compile_count; i++) push(args, &count, compile_args[i]);
        if (output) {
            push(args, &count, "-o");
            push(args, &count, output);
        }
        for (int i = 0; i < input_count; i++) push(args, &count, inputs[i]);
        return run(args);
    }
    if (mode != 0 && output && input_count > 1)
        die("cannot specify -o with -c or -S with multiple files");
    char *objects[MAX_ARGS];
    int object_count = 0;
    for (int i = 0; i < input_count; i++) {
        char *input = inputs[i];
        if (ends_with(input, ".o") || ends_with(input, ".a")) {
            if (mode != 0) die("object files cannot be used with -c or -S");
            push(objects, &object_count, input);
            continue;
        }
        if (ends_with(input, ".s") || ends_with(input, ".S")) {
            if (mode == 1) die("assembly input cannot be used with -S");
            char *object = mode == 2 ? (output ? output : replace_ext(input, ".o")) : make_temp(".o");
            int status = assemble(input, object);
            if (status != 0) return status;
            if (mode == 0) push(objects, &object_count, object);
            continue;
        }
        if (!ends_with(input, ".c")) {
            fprintf(stderr, "cc: unknown file extension: %s\n", input);
            return 1;
        }
        if (mode == 1) {
            char *asm_output = output ? output : replace_ext(input, ".s");
            int status = compile_to_asm(input, asm_output);
            if (status != 0) return status;
            continue;
        }
        char *asm_temp = make_temp(".s");
        int status = compile_to_asm(input, asm_temp);
        if (status != 0) return status;
        char *object = mode == 2 ? (output ? output : replace_ext(input, ".o")) : make_temp(".o");
        status = assemble(asm_temp, object);
        if (status != 0) return status;
        if (mode == 0) push(objects, &object_count, object);
    }
    if (mode != 0) return 0;
    char *args[MAX_ARGS];
    int count = 0;
    push(args, &count, "/bin/ld");
    push(args, &count, "-o");
    push(args, &count, output ? output : "a.out");
    push(args, &count, "/usr/lib/crt0.o");
    for (int i = 0; i < object_count; i++) push(args, &count, objects[i]);
    for (int i = 0; i < link_count; i++) push(args, &count, link_args[i]);
    push(args, &count, "-L/usr/lib");
    push(args, &count, "/usr/lib/libc.a");
    return run(args);
}
