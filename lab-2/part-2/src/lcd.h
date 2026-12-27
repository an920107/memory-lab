#ifndef LCD_H
#define LCD_H

#include <stdint.h>

void lcdInit(void);
void lcdClear(void);
void lcdDisplayTemp(char prefix, uint8_t valid, int16_t temp_c_x10,
                    uint8_t use_f, uint8_t show_rec_icon, uint8_t show_overheat_icon);

#endif /* LCD_H */
