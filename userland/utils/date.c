#include <stdio.h>
#include <string.h>
#include <time.h>
int main(int argc, char **argv) {
    time_t now = time(NULL);
    struct tm *tm = gmtime(&now);
    char buffer[256];
    const char *format = "%a %b %e %T UTC %Y";
    if (argc > 1 && argv[1][0] == '+') format = argv[1] + 1;
    strftime(buffer, sizeof(buffer), format, tm);
    printf("%s\n", buffer);
    return 0;
}
