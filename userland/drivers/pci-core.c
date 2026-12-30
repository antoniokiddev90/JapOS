#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>

int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    struct jmod_pci_device devices[64];
    int count = jmod_pci_scan(devices, 64);
    if (count < 0) {
        jmod_log("pci scan failed");
        return 1;
    }
    char message[128];
    snprintf(message, sizeof(message), "enumerated %d PCI devices", count);
    jmod_log(message);
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_PCI;
    strncpy(reg.name, "pci0", sizeof(reg.name) - 1);
    if (jmod_register_interface(&reg) != 0) {
        jmod_log("failed to register PCI bus provider");
        return 1;
    }
    jmod_ready();
    while (!jmod_should_stop()) {
        count = jmod_pci_scan(devices, 64);
        if (count < 0) break;
        sleep(5);
    }
    jmod_log("PCI bus provider stopping");
    return 0;
}
