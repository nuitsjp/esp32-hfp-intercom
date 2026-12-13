#pragma once
#include <stdarg.h>
#include <stdio.h>
#include "driver/uart.h"

// The UART VFS writes one character per ring-buffer item. Queue a complete
// periodic report in one write so logging does not stall the audio task.
static inline void __attribute__((format(printf, 1, 2))) diagnostic(const char *fmt, ...)
{
    char line[320];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    if (n > 0 && n < sizeof(line)) uart_write_bytes(UART_NUM_0, line, n);
}
