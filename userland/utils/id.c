#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static void lookup(const char *path, int id, char *out, size_t size) {
    snprintf(out, size, "%d", id);
    FILE *file = fopen(path, "r");
    if (!file) return;
    char line[512];
    while (fgets(line, sizeof(line), file)) {
        char *colon1 = strchr(line, ':');
        if (!colon1) continue;
        char *colon2 = strchr(colon1 + 1, ':');
        if (!colon2) continue;
        if (atoi(colon2 + 1) == id) {
            *colon1 = 0;
            snprintf(out, size, "%s", line);
            break;
        }
    }
    fclose(file);
}
int main(void) {
    char user[64], group[64];
    lookup("/etc/passwd", getuid(), user, sizeof(user));
    lookup("/etc/group", getgid(), group, sizeof(group));
    printf("uid=%d(%s) gid=%d(%s) euid=%d egid=%d groups=",
           getuid(), user, getgid(), group, geteuid(), getegid());
    gid_t groups[16];
    int count = getgroups(16, groups);
    for (int i = 0; i < count; i++) {
        char name[64];
        lookup("/etc/group", groups[i], name, sizeof(name));
        printf("%s%d(%s)", i ? "," : "", groups[i], name);
    }
    printf("\n");
    return 0;
}
