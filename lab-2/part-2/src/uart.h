#ifndef UART_H
#define UART_H

#include <stdint.h>

void uartInit(void);
void uartPutChar(char c);
void uartPrint(const char *s);
void uartPrintU32(uint32_t val);
void uartPrintHex16(uint16_t val);
void uartPrintTempUnit(int16_t c_x10, uint8_t use_f);
int uartTryGetChar(void);

#endif /* UART_H */
