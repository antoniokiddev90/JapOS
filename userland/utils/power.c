#include <stdio.h>
#include <string.h>
#include <sys/power.h>

static void usage(void) {
    printf("usage: power status\n");
    printf("       power button [--yes] [--dry-run]\n");
    printf("       power shutdown|poweroff|reboot|halt [--yes] [--dry-run]\n");
    printf("  status shows power.* config and which actions this kernel "
           "supports\n");
    printf("  button performs the configured power.power_button action "
           "(ask, shutdown, reboot or none)\n");
    printf("  actions sync filesystems first and need root; without --yes\n");
    printf("  they ask for confirmation on the terminal\n");
}

int main(int argc, char **argv) {
    if (argc < 2 || strcmp(argv[1], "status") == 0)
        return jap_power_status_main();
    if (strcmp(argv[1], "--help") == 0) {
        usage();
        return 0;
    }
    if (strcmp(argv[1], "button") == 0) {
        char *sub[16];
        int count = 0;
        sub[count++] = argv[0];
        for (int i = 2; i < argc && count < 15; i++) sub[count++] = argv[i];
        sub[count] = NULL;
        return jap_power_button_main(count, sub);
    }
    int action;
    if (strcmp(argv[1], "shutdown") == 0 ||
        strcmp(argv[1], "poweroff") == 0)
        action = JAP_POWER_ACTION_POWEROFF;
    else if (strcmp(argv[1], "reboot") == 0)
        action = JAP_POWER_ACTION_REBOOT;
    else if (strcmp(argv[1], "halt") == 0)
        action = JAP_POWER_ACTION_HALT;
    else {
        fprintf(stderr, "power: unknown command %s\n", argv[1]);
        usage();
        return 2;
    }
    char *sub[16];
    int count = 0;
    sub[count++] = argv[0];
    for (int i = 2; i < argc && count < 15; i++) sub[count++] = argv[i];
    sub[count] = NULL;
    return jap_power_main(count, sub, action);
}
