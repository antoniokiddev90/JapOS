#include <stdio.h>
#include <unistd.h>
int main(void) {
    char cwd[512];
    if (!getcwd(cwd, sizeof(cwd))) return 1;
    printf("%s\n", cwd);
    return 0;
}
