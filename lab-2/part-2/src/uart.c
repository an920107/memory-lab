#include "uart.h"

#include <msp430.h>

#include "board.h"
#include "temp_sensor.h"

/* Backchannel UART (eUSCI_A0 on P1.0 TXD / P1.1 RXD, 9600 baud @ ~1.048576 MHz SMCLK) */
void uartInit(void) {
    /* Configure P1.0 = UCA0TXD, P1.1 = UCA0RXD */
    P1SEL0 |= BIT0 | BIT1;

    /* Put eUSCI_A0 into reset while configuring */
    UCA0CTLW0 = UCSWRST;
    UCA0CTLW0 |= UCSSEL__SMCLK;

    /* Default reset SMCLK = 32 * 32768 Hz = 1.048576 MHz -> 9600 baud:
     * N = 1048576 / 9600 = 109.2267
     * Oversampling (UCOS16=1): INT(109.2267 / 16) = 6, UCBRF = 13 (0xD), UCBRS = 0x22
     */
    UCA0BRW = 6;
    UCA0MCTLW = 0x2200U | UCBRF_13 | UCOS16;

    /* Release eUSCI_A0 from reset and allow TX line idle time before first byte */
    UCA0CTLW0 &= ~UCSWRST;
    boardDelayMs(10U);
}

void uartPutChar(char c) {
    while (!(UCA0IFG & UCTXIFG)) {
        /* wait for TX buffer ready */
    }
    UCA0TXBUF = (uint8_t)c;
}

void uartPrint(const char *s) {
    while (*s) {
        if (*s == '\n') {
            uartPutChar('\r');
        }
        uartPutChar(*s++);
    }
}

void uartPrintU32(uint32_t val) {
    char buf[12];
    uint8_t idx = 0U;
    if (val == 0UL) {
        uartPutChar('0');
        return;
    }
    while (val > 0UL) {
        buf[idx++] = (char)('0' + (val % 10UL));
        val /= 10UL;
    }
    while (idx > 0U) {
        uartPutChar(buf[--idx]);
    }
}

void uartPrintHex16(uint16_t val) {
    static const char hex[] = "0123456789ABCDEF";
    uartPrint("0x");
    uartPutChar(hex[(val >> 12) & 0x0FU]);
    uartPutChar(hex[(val >> 8)  & 0x0FU]);
    uartPutChar(hex[(val >> 4)  & 0x0FU]);
    uartPutChar(hex[val & 0x0FU]);
}

void uartPrintTempUnit(int16_t c_x10, uint8_t use_f) {
    int16_t val = celsiusX10ToUnitX10(c_x10, use_f);
    uint16_t abs_val;
    if (val < 0) {
        uartPutChar('-');
        abs_val = (uint16_t)(-(int32_t)val);
    } else {
        abs_val = (uint16_t)val;
    }
    uartPrintU32((uint32_t)(abs_val / 10U));
    uartPutChar('.');
    uartPutChar((char)('0' + (abs_val % 10U)));
    uartPrint(use_f ? " F" : " C");
}

int uartTryGetChar(void) {
    if (UCA0IFG & UCRXIFG) {
        return (int)(UCA0RXBUF & 0xFFU);
    }
    return -1;
}
