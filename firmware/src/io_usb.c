#include <stdio.h>

#include "io.h"
#include "pico/stdio_usb.h"
#include "pico/stdlib.h"

int io_getc(void) {
    int c = getchar_timeout_us(0); /* PICO_ERROR_TIMEOUT (-2) when nothing waits */
    return c < 0 ? -1 : c;
}

void io_write(const char *s) {
    fputs(s, stdout); /* stdio turns \n into \r\n */
    fflush(stdout);
}

void io_write_raw(const void *data, size_t n) {
    fflush(stdout);
    stdio_put_string(data, (int)n, false, false); /* no newline added or translated */
    stdio_flush();
}

bool io_connected(void) { return stdio_usb_connected(); }
