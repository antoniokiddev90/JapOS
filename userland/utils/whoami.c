#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
int main(void) {
    int uid = geteuid();
    FILE *file = fopen("/etc/passwd", "r");
    if (file) {
        char line[512];
        while (fgets(line, sizeof(line), file)) {
            char *fields[7];
            int count = 0;
            char *save = line;
            for (char *p = line; ; p++) {
                if (*p == ':' || *p == '\n' || *p == 0) {
                    int last = *p != ':';
                    *p = 0;
                    if (count < 7) fields[count++] = save;
                    if (last) break;
                    save = p + 1;
                }
            }
            if (count >= 3 && atoi(fields[2]) == uid) {
                printf("%s\n", fields[0]);
                fclose(file);
                return 0;
            }
        }
        fclose(file);
    }
    printf("%d\n", uid);
    return 0;
}
