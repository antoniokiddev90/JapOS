#include "kernel.h"

#define COM1 0x3f8
static int serial_ready;
void serial_init(void) {
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x80);
    outb(COM1 + 0, 0x01);
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);
    outb(COM1 + 2, 0xc7);
    outb(COM1 + 4, 0x0b);
    outb(COM1 + 1, 0x01);
    serial_ready = 1;
}
void serial_putc(char c) {
    if (!serial_ready) return;
    if (c == '\n') serial_putc('\r');
    while ((inb(COM1 + 5) & 0x20) == 0) {
    }
    outb(COM1, (uint8_t)c);
}
void serial_write(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) serial_putc(s[i]);
}
int serial_rx_ready(void) {
    return (inb(COM1 + 5) & 0x01) != 0;
}
int serial_getc(void) {
    if (!serial_rx_ready()) return -1;
    return inb(COM1);
}
void serial_irq(void) {
    while (serial_rx_ready()) {
        uint8_t c = inb(COM1);
        if (c == '\r') c = '\n';
        console_input_byte(c);
    }
}
