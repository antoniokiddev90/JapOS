#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static int line_has(const char *line, const char *needle) {
    return strstr(line, needle) != NULL;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "/help") == 0) {
        printf("JapOS wifi - show Wi-Fi hardware and driver status\n");
        printf("Usage: wifi /help\n");
        return 0;
    }
    printf("Wi-Fi status:\n");
    int found = 0;
    FILE *pci = fopen("/proc/pci", "r");
    char line[512];
    if (pci) {
        while (fgets(line, sizeof(line), pci)) {
            if (line_has(line, "vendor=168c device=0042")) {
                printf("  chip: Qualcomm Atheros QCA9377 [168c:0042] (%.*s)\n",
                       (int)strcspn(line, " "), line);
                found = 1;
            } else if (line_has(line, "vendor=168c") || line_has(line, "vendor=10ec")) {
                /* other Qualcomm/Realtek adapters, report only QCA9377 for now */
            }
        }
        fclose(pci);
    }
    if (!found) {
        printf("  chip: no supported Wi-Fi adapter detected via /proc/pci\n");
    }
    struct stat st;
    if (stat("/dev/wlan0", &st) == 0) {
        printf("  interface: /dev/wlan0 (present)\n");
    } else {
        printf("  interface: none (no /dev/wlan0)\n");
    }
    if (stat("/usr/share/qca9377-fw/ath10k/QCA9377/hw1.0/firmware-6.bin", &st) == 0) {
        printf("  firmware: qca9377-fw package installed\n");
    } else {
        printf("  firmware: qca9377-fw package not installed (pkg install qca9377-fw)\n");
    }
    FILE *net = fopen("/proc/net/dev", "r");
    int eth = 0;
    if (net) {
        while (fgets(line, sizeof(line), net)) {
            if (line_has(line, "eth0:")) eth = 1;
        }
        fclose(net);
    }
    printf("  active: %s\n", eth ? "Ethernet (eth0, e1000)" : "none");
    printf("  note: ath10k driver + 802.11/WPA2 stack not ported to JapOS yet.\n");
    return 0;
}
