#ifndef BOARD_H
#define BOARD_H

#include <stdint.h>

void boardInitGPIO(void);
void boardSetOverheatLED(uint8_t on);
uint8_t boardIsButtonS1Pressed(void);
uint8_t boardIsButtonS2Pressed(void);
void boardDelayMs(uint16_t ms);
void boardTriggerBOR(void);

#endif /* BOARD_H */
