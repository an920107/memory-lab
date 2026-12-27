#include "lcd.h"

#include <msp430.h>

#include "temp_sensor.h"

/* LCD_E memory offsets for FH-1138P 6-character alphanumeric display */
#define LCD_POS1        4U
#define LCD_POS2        6U
#define LCD_POS3        8U
#define LCD_POS4        10U
#define LCD_POS5        2U
#define LCD_POS6        18U

/* Status icons on LCDM12 */
#define LCD_ICON_REC    0x04U
#define LCD_ICON_EXCLAM 0x08U

static const uint8_t lcd_digit[10][2] = {
    {0xFC, 0x28}, /* 0 */
    {0x60, 0x20}, /* 1 */
    {0xDB, 0x00}, /* 2 */
    {0xF3, 0x00}, /* 3 */
    {0x67, 0x00}, /* 4 */
    {0xB7, 0x00}, /* 5 */
    {0xBF, 0x00}, /* 6 */
    {0xE4, 0x00}, /* 7 */
    {0xFF, 0x00}, /* 8 */
    {0xF7, 0x00}  /* 9 */
};

static const uint8_t lcd_alpha[26][2] = {
    {0xEF, 0x00}, /* A */
    {0xF1, 0x50}, /* B */
    {0x9C, 0x00}, /* C */
    {0xF0, 0x50}, /* D */
    {0x9F, 0x00}, /* E */
    {0x8F, 0x00}, /* F */
    {0xBD, 0x00}, /* G */
    {0x6F, 0x00}, /* H */
    {0x90, 0x50}, /* I */
    {0x78, 0x00}, /* J */
    {0x0E, 0x22}, /* K */
    {0x1C, 0x00}, /* L */
    {0x6C, 0xA0}, /* M */
    {0x6C, 0x82}, /* N */
    {0xFC, 0x00}, /* O */
    {0xCF, 0x00}, /* P */
    {0xFC, 0x02}, /* Q */
    {0xCF, 0x02}, /* R */
    {0xB7, 0x00}, /* S */
    {0x80, 0x50}, /* T */
    {0x7C, 0x00}, /* U */
    {0x48, 0x28}, /* V */
    {0x6C, 0x0A}, /* W */
    {0x00, 0xAA}, /* X */
    {0x00, 0x54}, /* Y */
    {0x89, 0x28}  /* Z */
};

static inline volatile uint8_t *lcdMemBase(void) {
    /*
     * TI's msp430fr4133.h defines LCDMEM as ((volatile char *)&LCDM0) where LCDM0
     * is a 1-byte scalar SFR, causing GCC -Warray-bounds on LCDMEM[2..19].
     * Hide the 1-byte symbol provenance while keeping the linker-resolved address.
     */
    uintptr_t addr = (uintptr_t)LCDMEM;
    __asm__ ("" : "+r"(addr));
    return (volatile uint8_t *)addr;
}

static void lcdShowChar(char c, uint8_t pos) {
    volatile uint8_t *mem = lcdMemBase();
    if (c >= '0' && c <= '9') {
        uint8_t idx = (uint8_t)(c - '0');
        mem[pos]      = lcd_digit[idx][0];
        mem[pos + 1U] = lcd_digit[idx][1];
    } else if (c >= 'A' && c <= 'Z') {
        uint8_t idx = (uint8_t)(c - 'A');
        mem[pos]      = lcd_alpha[idx][0];
        mem[pos + 1U] = lcd_alpha[idx][1];
    } else if (c == '-') {
        mem[pos]      = 0x03U;
        mem[pos + 1U] = 0x00U;
    } else {
        mem[pos]      = 0x00U;
        mem[pos + 1U] = 0x00U;
    }
}

void lcdInit(void) {
    /* Configure LCD pins & internal charge pump power pins on MSP-EXP430FR4133 */
    SYSCFG2 |= LCDPCTL;
    LCDPCTL0 = 0xFFFFU;     /* L0..L15 */
    LCDPCTL1 = 0x07FFU;     /* L16..L26 */
    LCDPCTL2 = 0x00F0U;     /* L36..L39 */

    /* Source LCD clock from internal 32768 Hz ACLK (REFO), no external XT1 needed */
    LCDCTL0 = LCDSSEL__ACLK | LCDDIV_7;

    /* Enable internal reference & charge pump at 2.96V (VLCD_6) */
    LCDVCTL = LCDCPEN | LCDREFEN | VLCD_6 |
              (LCDCPFSEL0 | LCDCPFSEL1 | LCDCPFSEL2 | LCDCPFSEL3);

    /* Clear LCD display and blinking memory before writing COM pin map */
    LCDMEMCTL |= LCDCLRM | LCDCLRBM;

    /* Assign L0..L3 as COM0..COM3 */
    LCDCSSEL0 = 0x000FU;
    LCDCSSEL1 = 0x0000U;
    LCDCSSEL2 = 0x0000U;

    LCDM0 = 0x21U;          /* L0 = COM0, L1 = COM1 */
    LCDM1 = 0x84U;          /* L2 = COM2, L3 = COM3 */

    /* Turn on LCD in 4-mux mode */
    LCDCTL0 |= LCD4MUX | LCDON;
}

void lcdClear(void) {
    /* Preserve LCDM0 and LCDM1 (COM0..COM3 mappings); clear only segment bytes 2..19 */
    volatile uint8_t *mem = lcdMemBase();
    uint8_t i;
    for (i = 2U; i <= 19U; i++) {
        mem[i] = 0U;
    }
}

void lcdDisplayTemp(char prefix, uint8_t valid, int16_t temp_c_x10,
                    uint8_t use_f, uint8_t show_rec_icon, uint8_t show_overheat_icon) {
    volatile uint8_t *mem = lcdMemBase();

    lcdClear();
    lcdShowChar(prefix, LCD_POS1);
    lcdShowChar(use_f ? 'F' : 'C', LCD_POS6);

    if (!valid) {
        lcdShowChar('-', LCD_POS3);
        lcdShowChar('-', LCD_POS4);
        lcdShowChar('-', LCD_POS5);
    } else {
        int16_t val = celsiusX10ToUnitX10(temp_c_x10, use_f);
        uint16_t abs_val;
        uint16_t tmp;
        uint8_t d0, d1, d2, d3;

        if (val < 0) {
            abs_val = (uint16_t)(-(int32_t)val);
            mem[LCD_POS1 + 1U] |= 0x04U;    /* Negative sign icon */
        } else {
            abs_val = (uint16_t)val;
        }

        tmp = abs_val;
        d0 = (uint8_t)(tmp % 10U); tmp /= 10U;  /* tenths */
        d1 = (uint8_t)(tmp % 10U); tmp /= 10U;  /* ones */
        d2 = (uint8_t)(tmp % 10U); tmp /= 10U;  /* tens */
        d3 = (uint8_t)(tmp % 10U);              /* hundreds */

        if (abs_val >= 1000U) {
            lcdShowChar((char)('0' + d3), LCD_POS2);
        }
        if (abs_val >= 100U) {
            lcdShowChar((char)('0' + d2), LCD_POS3);
        }
        lcdShowChar((char)('0' + d1), LCD_POS4);
        lcdShowChar((char)('0' + d0), LCD_POS5);
    }

    /* Apply decimal point and degree symbol AFTER lcdShowChar so they are preserved */
    mem[LCD_POS4 + 1U] |= 0x01U;    /* Decimal point '.' */
    mem[LCD_POS5 + 1U] |= 0x04U;    /* Degree symbol */

    if (show_rec_icon) {
        LCDM12 |= LCD_ICON_REC;
    }
    if (show_overheat_icon) {
        LCDM12 |= LCD_ICON_EXCLAM;
    }
}
