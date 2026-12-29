#include <errno.h>
#include <sha256.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

static int read_password(const char *prompt, char *buffer, size_t size) {
    printf("%s", prompt);
    fflush(stdout);
    struct termios original;
    struct termios noecho;
    int have_termios = tcgetattr(0, &original) == 0;
    if (have_termios) {
        noecho = original;
        noecho.c_lflag &= ~ECHO;
        tcsetattr(0, TCSANOW, &noecho);
    }
    char *result = fgets(buffer, (int)size, stdin);
    if (have_termios) tcsetattr(0, TCSANOW, &original);
    printf("\n");
    if (!result) return -1;
    buffer[strcspn(buffer, "\r\n")] = 0;
    return 0;
}
static int make_hash(const char *password, char *out, size_t out_size) {
    unsigned char salt[PASSWORD_SALT_SIZE];
    if (getrandom(salt, sizeof(salt), 0) != (ssize_t)sizeof(salt)) {
        fprintf(stderr, "passwd: cannot read random salt: %s\n", strerror(errno));
        return -1;
    }
    if (password_hash(password, salt, sizeof(salt), PASSWORD_HASH_ITERATIONS,
                      out, out_size) != 0) {
        fprintf(stderr, "passwd: cannot hash password\n");
        return -1;
    }
    return 0;
}
static int split_fields(char *line, char *fields[7]) {
    int count = 0;
    char *save = line;
    for (char *p = line; ; p++) {
        if (*p == ':' || *p == '\n' || *p == 0) {
            int last = *p == '\n' || *p == 0;
            *p = 0;
            if (count < 7) fields[count++] = save;
            if (last) break;
            save = p + 1;
        }
    }
    return count;
}
int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--help") == 0) {
        printf("Usage: passwd [user]\n");
        printf("       passwd --hash <password>\n");
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "--hash") == 0) {
        char stored[256];
        if (make_hash(argv[2], stored, sizeof(stored)) != 0) return 1;
        printf("%s\n", stored);
        return 0;
    }
    if (argc > 2) {
        fprintf(stderr, "usage: passwd [user]\n");
        return 1;
    }
    const char *current_user = getenv("USER");
    const char *target = argc == 2 ? argv[1] : current_user;
    if (!target || !target[0]) {
        fprintf(stderr, "passwd: no user specified\n");
        return 1;
    }
    int is_root = getuid() == 0;
    if (!is_root && (!current_user || strcmp(current_user, target) != 0)) {
        fprintf(stderr, "passwd: you may only change your own password\n");
        return 1;
    }
    FILE *file = fopen("/etc/passwd", "r");
    if (!file) {
        fprintf(stderr, "passwd: cannot open /etc/passwd: %s\n", strerror(errno));
        return 1;
    }
    char lines[128][1024];
    size_t line_count = 0;
    int target_index = -1;
    char stored[256] = "";
    while (line_count < 128 && fgets(lines[line_count], sizeof(lines[line_count]), file)) {
        char copy[1024];
        strcpy(copy, lines[line_count]);
        char *fields[7];
        if (split_fields(copy, fields) >= 7 && strcmp(fields[0], target) == 0) {
            target_index = (int)line_count;
            snprintf(stored, sizeof(stored), "%s", fields[1]);
        }
        line_count++;
    }
    fclose(file);
    if (target_index < 0) {
        fprintf(stderr, "passwd: user not found: %s\n", target);
        return 1;
    }
    if (!is_root) {
        char current[128];
        if (read_password("Current password: ", current, sizeof(current)) != 0 ||
            !password_verify(stored, current)) {
            fprintf(stderr, "passwd: authentication failed\n");
            return 1;
        }
    }
    char first[128];
    char second[128];
    if (read_password("New password: ", first, sizeof(first)) != 0 || !first[0]) {
        fprintf(stderr, "passwd: password must not be empty\n");
        return 1;
    }
    if (read_password("Retype new password: ", second, sizeof(second)) != 0 ||
        strcmp(first, second) != 0) {
        fprintf(stderr, "passwd: passwords do not match\n");
        return 1;
    }
    char hashed[256];
    if (make_hash(first, hashed, sizeof(hashed)) != 0) return 1;
    char copy[1024];
    strcpy(copy, lines[target_index]);
    char *fields[7];
    if (split_fields(copy, fields) < 7) {
        fprintf(stderr, "passwd: invalid /etc/passwd entry\n");
        return 1;
    }
    snprintf(lines[target_index], sizeof(lines[target_index]),
             "%s:%s:%s:%s:%s:%s:%s\n", fields[0], hashed, fields[2], fields[3],
             fields[4], fields[5], fields[6]);
    FILE *out = fopen("/etc/passwd.tmp", "w");
    if (!out) {
        fprintf(stderr, "passwd: cannot write /etc/passwd: %s\n", strerror(errno));
        return 1;
    }
    for (size_t i = 0; i < line_count; i++) fputs(lines[i], out);
    if (fclose(out) != 0 || chmod("/etc/passwd.tmp", 0644) != 0 ||
        rename("/etc/passwd.tmp", "/etc/passwd") != 0) {
        unlink("/etc/passwd.tmp");
        fprintf(stderr, "passwd: cannot update /etc/passwd: %s\n", strerror(errno));
        return 1;
    }
    printf("Password updated for %s\n", target);
    return 0;
}
