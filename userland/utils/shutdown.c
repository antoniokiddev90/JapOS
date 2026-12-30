#include <sys/power.h>

int main(int argc, char **argv) {
    return jap_power_main(argc, argv, JAP_POWER_ACTION_POWEROFF);
}
