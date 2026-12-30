#include <errno.h>
#include <sha256.h>
#include <sys/random.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int user_exists(const char *name) {
    FILE *f = fopen("/etc/passwd", "r");
    if (!f) return 0;
    char line[512];
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        char *colon = strchr(line, ':');
        if (colon) {
            *colon = 0;
            if (strcmp(line, name) == 0) { found = 1; break; }
        }
    }
    fclose(f);
    return found;
}

static int next_uid(void) {
    FILE *f = fopen("/etc/passwd", "r");
    int max_uid = 999;
    if (!f) return 1000;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *fields[7]; int n = 0; char *save = line;
        for (char *p = line;; p++) {
            if (*p == ':' || *p == '\n' || *p == 0) {
                int last = (*p == '\n' || *p == 0);
                *p = 0;
                if (n < 7) fields[n++] = save;
                if (last) break;
                save = p + 1;
            }
        }
        if (n >= 3) {
            int uid = atoi(fields[2]);
            if (uid >= 1000 && uid > max_uid) max_uid = uid;
        }
    }
    fclose(f);
    return max_uid + 1;
}

static int valid_name(const char *name) {
    if (!name || !name[0] || strlen(name) > 32) return 0;
    for (const char *p = name; *p; p++) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
            (*p >= '0' && *p <= '9') || *p == '_' || *p == '-') continue;
        return 0;
    }
    return 1;
}

static int valid_password(const char *pass) {
    size_t len;
    if (!pass || !pass[0]) return 0;
    len = strlen(pass);
    if (len > 32) return 0;
    for (const char *p = pass; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == ':' || c == '\n' || c == '\r' || c < 0x20 || c == 0x7f) return 0;
    }
    return 1;
}

static void ensure_dir(const char *path) {
    mkdir(path, 0755);
}

static void usage(void) {
    printf("JapOS adduser - create a user account\n");
    printf("Usage: adduser [username [password]]   or   adduser /help\n");
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "/help") == 0) { usage(); return 0; }
    char name[64];
    char pass[64];
    name[0] = 0; pass[0] = 0;

    if (argc >= 2) {
        strncpy(name, argv[1], sizeof(name) - 1);
        name[sizeof(name) - 1] = 0;
    } else {
        printf("Username: ");
        fflush(stdout);
        if (!fgets(name, sizeof(name), stdin)) return 1;
        name[strcspn(name, "\r\n")] = 0;
    }
    if (!valid_name(name)) {
        fprintf(stderr, "adduser: invalid name (use letters/numbers/_/-, max 32)\n");
        return 1;
    }
    if (strcmp(name, "root") == 0 || strcmp(name, "new") == 0) {
        fprintf(stderr, "adduser: reserved name\n");
        return 1;
    }
    if (user_exists(name)) {
        fprintf(stderr, "adduser: user '%s' already exists\n", name);
        return 1;
    }

    if (argc >= 3) {
        strncpy(pass, argv[2], sizeof(pass) - 1);
        pass[sizeof(pass) - 1] = 0;
    } else {
        printf("Password: ");
        fflush(stdout);
        if (!fgets(pass, sizeof(pass), stdin)) return 1;
        pass[strcspn(pass, "\r\n")] = 0;
    }
    if (!valid_password(pass)) {
        fprintf(stderr, "adduser: invalid password (no ':' or control chars, max 32)\n");
        return 1;
    }

    int uid = next_uid();
    int gid = uid;
    char home[128];
    snprintf(home, sizeof(home), "/home/%s", name);

    ensure_dir("/home");
    if (mkdir(home, 0750) != 0 && errno != EEXIST) {
        fprintf(stderr, "adduser: cannot create %s: %s\n", home, strerror(errno));
        return 1;
    }
    chown(home, (uid_t)uid, (gid_t)gid);
    static const char *const subdirs[] = {"Desktop", "Downloads", "Documents",
                                          "Pictures", "Videos", "Music",
                                          "Public", "Templates", NULL};
    for (int i = 0; subdirs[i]; i++) {
        char sub[192];
        snprintf(sub, sizeof(sub), "%s/%s", home, subdirs[i]);
        if (mkdir(sub, 0750) == 0) chown(sub, (uid_t)uid, (gid_t)gid);
    }

    unsigned char salt[PASSWORD_SALT_SIZE];
    if (getrandom(salt, sizeof(salt), 0) != (ssize_t)sizeof(salt)) {
        fprintf(stderr, "adduser: cannot read random salt: %s\n", strerror(errno));
        return 1;
    }
    char stored[160];
    if (password_hash(pass, salt, sizeof(salt), PASSWORD_HASH_ITERATIONS,
                      stored, sizeof(stored)) != 0) {
        fprintf(stderr, "adduser: cannot hash password\n");
        return 1;
    }
    FILE *f = fopen("/etc/passwd", "a");
    if (!f) {
        fprintf(stderr, "adduser: cannot open /etc/passwd: %s\n", strerror(errno));
        return 1;
    }
    fprintf(f, "%s:%s:%d:%d:%s:%s:/bin/shell\n", name, stored, uid, gid, name, home);
    fclose(f);

    FILE *g = fopen("/etc/group", "a");
    if (g) {
        fprintf(g, "%s:x:%d:%s\n", name, gid, name);
        fclose(g);
    }

    printf("User '%s' created (uid=%d home=%s)\n", name, uid, home);
    return 0;
}
