#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/jmod.h>
#include <unistd.h>

#define WDT_TIMER1 0x00
#define WDT_TIMER2 0x04
#define WDT_GINTSR 0x08
#define WDT_RELOAD 0x0c
#define WDT_PCI_CONFIG 0x60
#define WDT_PCI_LOCK 0x68
#define WDT_DEFAULT_TIMEOUT 300
#define WDT_MIN_TIMEOUT 10
#define WDT_MAX_TIMEOUT 2046

static volatile uint8_t *mmio;
static uint32_t timeout_seconds;
static int armed;
static uint64_t feeds;

static uint32_t reg_read(uint32_t offset) {
    return *(volatile uint32_t *)(mmio + offset);
}
static void reg_write(uint32_t offset, uint32_t value) {
    *(volatile uint32_t *)(mmio + offset) = value;
    __asm__ volatile("mfence" ::: "memory");
}
static void reg_write8(uint32_t offset, uint8_t value) {
    *(volatile uint8_t *)(mmio + offset) = value;
    __asm__ volatile("mfence" ::: "memory");
}
static void reg_write16(uint32_t offset, uint16_t value) {
    *(volatile uint16_t *)(mmio + offset) = value;
    __asm__ volatile("mfence" ::: "memory");
}
static uint32_t pci_read8(uint32_t offset) {
    uint32_t value = 0;
    jmod_pci_config(0, offset, 1, &value);
    return value;
}
static void pci_write8(uint32_t offset, uint32_t value) {
    jmod_pci_config(1, offset, 1, &value);
}
static void unlock_registers(void) {
    reg_write8(WDT_RELOAD, 0x80);
    reg_write8(WDT_RELOAD, 0x86);
}
static void push_status(void) {
    char status[96];
    int length = snprintf(status, sizeof(status),
                          "watchdog %s timeout=%u feeds=%llu\n",
                          armed ? "armed" : "disarmed", timeout_seconds,
                          (unsigned long long)feeds);
    if (length > 0) jmod_custom_push(status, (size_t)length);
}
static void arm(void) {
    uint32_t config = 0x0003U;
    jmod_pci_config(1, WDT_PCI_CONFIG, 2, &config);
    uint32_t preload = timeout_seconds << 9;
    unlock_registers();
    reg_write(WDT_TIMER1, preload);
    unlock_registers();
    reg_write(WDT_TIMER2, preload);
    unlock_registers();
    reg_write16(WDT_RELOAD, 0x0100U);
    pci_write8(WDT_PCI_LOCK, 0x02U);
    armed = 1;
    char message[224];
    snprintf(message, sizeof(message),
             "i6300esb-watchdog arm timeout=%us preload=%u timer1=%u timer2=%u config=0x%x lock=0x%x",
             timeout_seconds, preload, reg_read(WDT_TIMER1),
             reg_read(WDT_TIMER2), pci_read8(WDT_PCI_CONFIG),
             pci_read8(WDT_PCI_LOCK));
    jmod_log(message);
}
static void feed(void) {
    if (!armed) return;
    unlock_registers();
    reg_write16(WDT_RELOAD, 0x0100U);
    feeds++;
}
static void disarm(void) {
    unlock_registers();
    reg_write16(WDT_RELOAD, 0x0100U);
    pci_write8(WDT_PCI_LOCK, 0x00U);
    armed = 0;
}
static int parse_timeout(const uint8_t *data, uint32_t length,
                         uint32_t *value) {
    uint32_t result = 0;
    uint32_t digits = 0;
    for (uint32_t i = 0; i < length; i++) {
        if (data[i] >= '0' && data[i] <= '9') {
            result = result * 10 + (uint32_t)(data[i] - '0');
            digits++;
            if (result > WDT_MAX_TIMEOUT) return -1;
        } else if (data[i] == '\n' || data[i] == '\r' || data[i] == ' ' ||
                   data[i] == '\t') {
            continue;
        } else {
            return -1;
        }
    }
    if (!digits) return -1;
    *value = result;
    return 0;
}
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    uint32_t command = 0;
    if (jmod_pci_config(0, 0x04, 2, &command) != 0) return 1;
    command |= 0x0002U;
    if (jmod_pci_config(1, 0x04, 2, &command) != 0) return 1;
    void *mapped = jmod_mmio_map(0, 0, 16);
    if (!mapped) {
        jmod_log("i6300esb-watchdog: MMIO BAR0 not found");
        return 1;
    }
    mmio = (volatile uint8_t *)mapped;
    timeout_seconds = WDT_DEFAULT_TIMEOUT;
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_CUSTOM;
    strncpy(reg.name, "watchdog", sizeof(reg.name) - 1);
    if (jmod_register_interface(&reg) != 0) {
        jmod_log("i6300esb-watchdog: failed to register /dev/watchdog");
        return 1;
    }
    arm();
    jmod_ready();
    char message[192];
    snprintf(message, sizeof(message),
             "i6300esb-watchdog ready /dev/watchdog armed timeout=%us",
             timeout_seconds);
    jmod_log(message);
    push_status();
    static struct jmod_request request;
    while (!jmod_should_stop()) {
        int result = jmod_request_get(&request, 200);
        if (result != 0) continue;
        if (request.op != JMOD_REQ_CUSTOM_WRITE) {
            request.result = -EINVAL;
            jmod_request_complete(&request);
            continue;
        }
        request.result = 0;
        int magic_close = 0;
        for (uint32_t i = 0; i < request.length; i++) {
            if (request.data[i] == 'V') magic_close = 1;
        }
        uint32_t new_timeout = 0;
        if (magic_close) {
            disarm();
            push_status();
            jmod_log("i6300esb-watchdog disarmed by magic close");
        } else if (parse_timeout(request.data, request.length,
                                 &new_timeout) == 0) {
            if (new_timeout < WDT_MIN_TIMEOUT ||
                new_timeout > WDT_MAX_TIMEOUT) {
                request.result = -EINVAL;
            } else {
                timeout_seconds = new_timeout;
                arm();
                feeds++;
                push_status();
            }
        } else {
            feed();
        }
        jmod_request_complete(&request);
    }
    disarm();
    snprintf(message, sizeof(message),
             "i6300esb-watchdog stopping disarmed feeds=%llu lock=0x%x",
             (unsigned long long)feeds, pci_read8(WDT_PCI_LOCK));
    jmod_log(message);
    return 0;
}
