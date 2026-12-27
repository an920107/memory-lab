/*
 * Lab 2 - Part 2: Collecting and Processing Temperature Data on MSP430FR4133 using FRAM
 *
 * Hardware: TI MSP-EXP430FR4133 LaunchPad
 *   - Internal Temperature Sensor: 10-bit ADC channel A12 (ADCINCH_12) with 1.5V internal VREF
 *   - Factory TLV Calibration: 0x1A1A (30C @ 1.5V), 0x1A1C (85C @ 1.5V)
 *   - Data FRAM (INFOMEM): 0x1800 - 0x19FF (512 bytes), protected by SYSCFG0 (DFWP)
 *   - Onboard Segmented LCD (LCD_E, FH-1138P 6-char alphanumeric):
 *       * S1 (P1.2) short press: cycle Current (' ') -> Last FRAM-Recovered ('L') -> Threshold ('T')
 *       * S1 (P1.2) long press (~0.8 s): toggle C / F unit (persisted in FRAM)
 *       * S2 (P2.6) short press: cycle overheat threshold (32C..18C in 2C steps) & show Threshold
 *       * S2 (P2.6) long press (~2.0 s): clear FRAM and reset to fresh state
 *       * Icons: REC = recovered FRAM reading, '!' = overheating warning
 *   - Overheating Indicator LED: LED2 (Green) on P4.0
 *       (Note: P1.0 is shared between LED1 and eUSCI_A0 backchannel UART UCA0TXD on FR4133 LaunchPad,
 *        so LED2 on P4.0 is used as the clean, dedicated overheating indicator while UART stays active.)
 *   - Backchannel UART (eUSCI_A0): P1.0 (TXD), P1.1 (RXD) @ 9600 baud, 8N1
 *
 * Persistence & Power-Loss Recovery Design:
 *   - Double-buffered (A/B ping-pong) FramRecord slots stored in Data FRAM (0x1800).
 *   - Each write targets the inactive slot with magic + 16-bit checksum written last.
 *   - If power is lost mid-write, the alternate slot remains valid and intact.
 *   - On reboot, recoverFromFRAM() locates the valid slot with the highest sequence number,
 *     restores the last temperature, threshold, and C/F unit preference, immediately applies
 *     the overheating LED2 and LCD policy BEFORE taking any new ADC measurement, and reports
 *     recovery status over UART.
 */

#include <stdint.h>
#include <msp430.h>

/* ============================================================================
 * Configuration Constants
 * ============================================================================ */
#define FRAM_MAGIC              0x5445U     /* "TE" marker for valid FRAM record */
#define FRAM_VERSION            0x0003U     /* v3 adds monotonic commit_gen for atomic tie-breaking */
#define FRAM_HISTORY_LEN        8U

/* Default overheat threshold in tenths of deg C (e.g., 250 = 25.0 C) */
#define DEFAULT_THRESHOLD_X10   250
#define MIN_THRESHOLD_X10       150
#define MAX_THRESHOLD_X10       600

/* Button timing thresholds (polled every 50 ms) */
#define S1_LONG_PRESS_TICKS     16U         /* ~0.8 s -> toggle C / F */
#define S2_LONG_PRESS_TICKS     40U         /* ~2.0 s -> clear FRAM */

/* Factory TLV calibration addresses for MSP430FR4133 10-bit ADC @ 1.5V ref */
#define TLV_CAL_ADC_15V_30C     (*(volatile uint16_t *)0x1A1A)
#define TLV_CAL_ADC_15V_85C     (*(volatile uint16_t *)0x1A1C)

/* Fallback typical values if TLV is unreadable/blank (10-bit @ 1.5V) */
#define FALLBACK_CAL_30C        493U
#define FALLBACK_CAL_85C        588U

/* LCD_E memory offsets for FH-1138P 6-character alphanumeric display */
#define LCD_POS1                4U
#define LCD_POS2                6U
#define LCD_POS3                8U
#define LCD_POS4                10U
#define LCD_POS5                2U
#define LCD_POS6                18U

/* Status icons on LCDM12 */
#define LCD_ICON_REC            0x04U
#define LCD_ICON_EXCLAM         0x08U

/* ============================================================================
 * Data FRAM Persistent Layout (INFOMEM: 0x1800 - 0x19FF, 512 bytes)
 * Placed in .infoA (NOLOAD) so it survives resets, power loss, and code reflashes.
 * ============================================================================ */
typedef struct {
    uint16_t magic;
    uint16_t version;
    uint32_t seq;               /* Monotonically increasing sample counter */
    uint32_t commit_gen;        /* Monotonically increasing FRAM commit generation */
    uint16_t raw_adc;           /* Raw 10-bit ADC temperature reading */
    int16_t  temp_c_x10;        /* Converted temperature in 0.1 deg C */
    int16_t  threshold_c_x10;   /* Overheat threshold in 0.1 deg C */
    uint16_t boot_count;        /* Total number of boots observed */
    uint16_t overheat;          /* 1 if temp_c_x10 >= threshold_c_x10 */
    uint16_t unit_f;            /* 0 = Celsius, 1 = Fahrenheit */
    uint16_t checksum;          /* Integrity checksum over preceding words */
} FramRecord;

typedef struct {
    uint32_t seq;
    uint16_t raw_adc;
    int16_t  temp_c_x10;
    uint16_t boot_count;
    uint16_t overheat;
} FramHistoryEntry;

typedef struct {
    FramRecord       slots[2];                  /* Atomic A/B ping-pong slots */
    uint16_t         history_head;              /* Next index to write in ring buffer */
    uint16_t         history_count;             /* Number of valid entries (0..FRAM_HISTORY_LEN) */
    FramHistoryEntry history[FRAM_HISTORY_LEN]; /* Recent persisted samples */
} FramStorage;

__attribute__((section(".infoA")))
static volatile FramStorage g_fram;

typedef enum {
    MODE_CURRENT   = 0,
    MODE_LAST      = 1,
    MODE_THRESHOLD = 2
} DisplayMode;

/* Runtime state (RAM - wiped on power loss, reconstructed from FRAM on boot) */
static uint8_t     g_active_slot = 0;
static uint32_t    g_seq = 0;
static uint32_t    g_commit_gen = 0U;
static uint16_t    g_boot_count = 0;
static int16_t     g_threshold_c_x10 = DEFAULT_THRESHOLD_X10;
static uint8_t     g_unit_f = 0U;
static DisplayMode g_display_mode = MODE_CURRENT;
static uint8_t     g_has_recovered = 0U;
static FramRecord  g_recovered_rec;
static int16_t     g_current_temp_c_x10 = 0;
static uint8_t     g_has_current = 0U;
static uint8_t     g_is_overheat = 0U;
static uint8_t     g_in_recovery_hold = 0U;

static uint16_t    g_s1_hold_ticks = 0U;
static uint8_t     g_s1_long_fired = 0U;
static uint16_t    g_s2_hold_ticks = 0U;
static uint8_t     g_s2_long_fired = 0U;

static uint16_t    g_cal30 = FALLBACK_CAL_30C;
static uint16_t    g_cal85 = FALLBACK_CAL_85C;
static uint8_t     g_tlv_valid = 0;

/* ============================================================================
 * Pure-C 32-bit Integer Arithmetic & Freestanding Helpers (no libgcc/libc needed)
 * ============================================================================ */
void *memcpy(void *dst, const void *src, unsigned int n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n > 0U) {
        *d++ = *s++;
        n--;
    }
    return dst;
}

static uint32_t u32_mul(uint32_t a, uint32_t b) {
    uint32_t res = 0;
    while (b != 0U) {
        if (b & 1U) {
            res += a;
        }
        a <<= 1;
        b >>= 1;
    }
    return res;
}

static int32_t i32_mul(int32_t a, int32_t b) {
    uint8_t neg = 0;
    uint32_t ua, ub, prod;
    if (a < 0) { neg ^= 1U; ua = (uint32_t)(-a); } else { ua = (uint32_t)a; }
    if (b < 0) { neg ^= 1U; ub = (uint32_t)(-b); } else { ub = (uint32_t)b; }
    prod = u32_mul(ua, ub);
    return neg ? -(int32_t)prod : (int32_t)prod;
}

static uint32_t u32_divmod(uint32_t num, uint32_t den, uint32_t *rem_out) {
    uint32_t q = 0;
    uint32_t r = 0;
    uint8_t i;
    if (den == 0U) {
        if (rem_out) *rem_out = 0;
        return 0;
    }
    for (i = 32U; i > 0U; i--) {
        r = (r << 1) | ((num >> (i - 1U)) & 1U);
        if (r >= den) {
            r -= den;
            q |= (1UL << (i - 1U));
        }
    }
    if (rem_out) *rem_out = r;
    return q;
}

static int32_t i32_div_round(int32_t num, int32_t den) {
    uint8_t neg = 0;
    uint32_t un, ud, q, rem;
    if (den == 0) return 0;
    if (num < 0) { neg ^= 1U; un = (uint32_t)(-num); } else { un = (uint32_t)num; }
    if (den < 0) { neg ^= 1U; ud = (uint32_t)(-den); } else { ud = (uint32_t)den; }
    q = u32_divmod(un, ud, &rem);
    if ((rem << 1) >= ud) {
        q++;
    }
    return neg ? -(int32_t)q : (int32_t)q;
}

static int16_t celsiusX10ToUnitX10(int16_t c_x10, uint8_t use_f) {
    volatile int32_t factor = 9;
    int32_t num;
    if (!use_f) {
        return c_x10;
    }
    num = i32_mul((int32_t)c_x10, factor);
    return (int16_t)(i32_div_round(num, 5) + 320);
}

/* ============================================================================
 * Timing Helpers (using Timer0_A with ACLK = 32768 Hz REFO)
 * ============================================================================ */
static void delayLoops(volatile uint32_t count) {
    while (count > 0U) {
        count--;
    }
}

/* Blocking delay in milliseconds using Timer0_A sourced by 32768 Hz ACLK */
static void delayMs(uint16_t ms) {
    /* 32768 Hz / 8 = 4096 Hz (~4.096 ticks per ms). Loop in 100 ms chunks to avoid 16-bit overflow. */
    while (ms > 0U) {
        uint16_t chunk = (ms > 100U) ? 100U : ms;
        uint16_t ticks = (uint16_t)(((uint32_t)chunk << 2) + (chunk >> 3)); /* ~4.125 ticks/ms */
        if (ticks == 0U) ticks = 1U;

        TA0CTL = TACLR;
        TA0CCR0 = ticks;
        TA0CCTL0 &= ~CCIFG;
        TA0CTL = TASSEL__ACLK | ID__8 | MC__UP;
        while (!(TA0CCTL0 & CCIFG)) {
            /* wait */
        }
        TA0CTL = 0;
        ms -= chunk;
    }
}

/* ============================================================================
 * Onboard Segmented LCD Driver (LCD_E, FH-1138P 6-char alphanumeric)
 * ============================================================================ */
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

static void initLCD(void) {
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

static void clearLCD(void) {
    /* Preserve LCDM0 and LCDM1 (COM0..COM3 mappings); clear only segment bytes 2..19 */
    volatile uint8_t *mem = (volatile uint8_t *)LCDMEM;
    uint8_t i;
    for (i = 2U; i <= 19U; i++) {
        mem[i] = 0U;
    }
}

static void lcdShowChar(char c, uint8_t pos) {
    volatile uint8_t *mem = (volatile uint8_t *)LCDMEM;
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

static void lcdDisplayTemp(char prefix, uint8_t valid, int16_t temp_c_x10, uint8_t show_rec_icon) {
    volatile uint8_t *mem = (volatile uint8_t *)LCDMEM;

    clearLCD();
    lcdShowChar(prefix, LCD_POS1);
    lcdShowChar(g_unit_f ? 'F' : 'C', LCD_POS6);

    if (!valid) {
        lcdShowChar('-', LCD_POS3);
        lcdShowChar('-', LCD_POS4);
        lcdShowChar('-', LCD_POS5);
    } else {
        int16_t val = celsiusX10ToUnitX10(temp_c_x10, g_unit_f);
        uint32_t abs_val, tmp, d0, d1, d2, d3;

        if (val < 0) {
            val = (int16_t)(-val);
            mem[LCD_POS1 + 1U] |= 0x04U;    /* Negative sign icon */
        }

        abs_val = (uint32_t)val;
        tmp = u32_divmod(abs_val, 10U, &d0);    /* tenths */
        tmp = u32_divmod(tmp,     10U, &d1);    /* ones */
        tmp = u32_divmod(tmp,     10U, &d2);    /* tens */
        (void)u32_divmod(tmp,     10U, &d3);    /* hundreds */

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
    if (g_is_overheat) {
        LCDM12 |= LCD_ICON_EXCLAM;
    }
}

static void updateLCD(void) {
    if (g_in_recovery_hold && g_has_recovered) {
        lcdDisplayTemp('R', 1U, g_recovered_rec.temp_c_x10, 1U);
        return;
    }

    switch (g_display_mode) {
        case MODE_CURRENT:
            lcdDisplayTemp(' ', g_has_current, g_current_temp_c_x10, 0U);
            break;
        case MODE_LAST:
            lcdDisplayTemp('L', g_has_recovered, g_recovered_rec.temp_c_x10, g_has_recovered);
            break;
        case MODE_THRESHOLD:
            lcdDisplayTemp('T', 1U, g_threshold_c_x10, 0U);
            break;
    }
}

static const char *displayModeName(DisplayMode mode) {
    switch (mode) {
        case MODE_CURRENT:   return "CURRENT";
        case MODE_LAST:      return "LAST (FRAM RECOVERED)";
        case MODE_THRESHOLD: return "THRESHOLD";
    }
    return "UNKNOWN";
}

/* ============================================================================
 * Backchannel UART (eUSCI_A0 on P1.0 TXD / P1.1 RXD, 9600 baud @ ~1.048576 MHz SMCLK)
 * ============================================================================ */
static void initUART(void) {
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
    delayMs(10U);
}

static void uartPutChar(char c) {
    while (!(UCA0IFG & UCTXIFG)) {
        /* wait for TX buffer ready */
    }
    UCA0TXBUF = (uint8_t)c;
}

static void uartPrint(const char *s) {
    while (*s) {
        if (*s == '\n') {
            uartPutChar('\r');
        }
        uartPutChar(*s++);
    }
}

static void uartPrintU32(uint32_t val) {
    char buf[12];
    uint8_t idx = 0;
    uint32_t rem;
    if (val == 0U) {
        uartPutChar('0');
        return;
    }
    while (val > 0U) {
        val = u32_divmod(val, 10U, &rem);
        buf[idx++] = (char)('0' + rem);
    }
    while (idx > 0U) {
        uartPutChar(buf[--idx]);
    }
}

static void uartPrintHex16(uint16_t val) {
    static const char hex[] = "0123456789ABCDEF";
    uartPrint("0x");
    uartPutChar(hex[(val >> 12) & 0x0FU]);
    uartPutChar(hex[(val >> 8)  & 0x0FU]);
    uartPutChar(hex[(val >> 4)  & 0x0FU]);
    uartPutChar(hex[val & 0x0FU]);
}

static void uartPrintTempUnit(int16_t c_x10, uint8_t use_f) {
    int16_t val = celsiusX10ToUnitX10(c_x10, use_f);
    uint32_t abs_val;
    uint32_t whole, frac;
    if (val < 0) {
        uartPutChar('-');
        abs_val = (uint32_t)(-val);
    } else {
        abs_val = (uint32_t)val;
    }
    whole = u32_divmod(abs_val, 10U, &frac);
    uartPrintU32(whole);
    uartPutChar('.');
    uartPutChar((char)('0' + frac));
    uartPrint(use_f ? " F" : " C");
}

static int uartTryGetChar(void) {
    if (UCA0IFG & UCRXIFG) {
        return (int)(UCA0RXBUF & 0xFFU);
    }
    return -1;
}

/* ============================================================================
 * GPIO & LED / Button Initialization
 * ============================================================================ */
static void initGPIO(void) {
    /* LED2 (Green) on P4.0 -> Overheating Indicator */
    P4DIR |= BIT0;
    P4OUT &= ~BIT0;

    /* Button S1 on P1.2 (input with internal pull-up, active low) */
    P1DIR &= ~BIT2;
    P1REN |= BIT2;
    P1OUT |= BIT2;

    /* Button S2 on P2.6 (input with internal pull-up, active low) */
    P2DIR &= ~BIT6;
    P2REN |= BIT6;
    P2OUT |= BIT6;

    /* Unlock GPIO pins from LPM5 high-impedance state (mandatory on FRAM devices) */
    PM5CTL0 &= ~LOCKLPM5;
}

static void setOverheatLED(uint8_t on) {
    if (on) {
        P4OUT |= BIT0;
    } else {
        P4OUT &= ~BIT0;
    }
}

/* ============================================================================
 * Part 2.1: Internal Temperature Sensor Setup & Reading (MSP430FR4133 10-bit ADC)
 * ============================================================================ */
void initTemperatureSensor(void) {
    /* Read factory TLV temperature calibration constants */
    uint16_t c30 = TLV_CAL_ADC_15V_30C;
    uint16_t c85 = TLV_CAL_ADC_15V_85C;
    if (c30 != 0xFFFFU && c85 != 0xFFFFU && c30 > 100U && c85 > c30 && c85 < 1024U) {
        g_cal30 = c30;
        g_cal85 = c85;
        g_tlv_valid = 1U;
    } else {
        g_cal30 = FALLBACK_CAL_30C;
        g_cal85 = FALLBACK_CAL_85C;
        g_tlv_valid = 0U;
    }

    /* Enable internal 1.5V reference and internal temperature sensor */
    PMMCTL0_H = PMMPW_H;
    PMMCTL2 |= INTREFEN | TSENSOREN;
    PMMCTL0_H = 0x00;

    /* Wait for internal reference to stabilize (~1 ms; datasheet minimum is ~30 us) */
    delayLoops(1500U);

    /* Configure 10-bit ADC for internal temperature sensor (channel A12) */
    ADCCTL0 &= ~ADCENC;
    ADCCTL0 = ADCSHT_8 | ADCON;          /* 256 ADC clock cycles sample-and-hold (>30 us), ADC ON */
    ADCCTL1 = ADCSHP;                    /* Pulse sample mode, MODOSC clock */
    ADCCTL2 = ADCRES_1;                  /* 10-bit conversion resolution (0..1023) */
    ADCMCTL0 = ADCSREF_1 | ADCINCH_12;   /* VR+ = 1.5V internal VREF, VR- = AVSS, Ch A12 = Temp */
    ADCCTL0 |= ADCENC;
}

unsigned int readTemperature(void) {
    ADCIFG &= ~ADCIFG0;
    ADCCTL0 |= ADCSC;
    while (!(ADCIFG & ADCIFG0)) {
        /* wait for conversion complete */
    }
    return ADCMEM0;
}

/* Take 4 samples and average to reduce single-LSB ADC noise */
static uint16_t readTemperatureFiltered(void) {
    uint16_t sum = 0;
    uint8_t i;
    for (i = 0; i < 4U; i++) {
        sum += (uint16_t)readTemperature();
    }
    return (uint16_t)((sum + 2U) >> 2);
}

/* Convert raw 10-bit ADC code to temperature in 0.1 deg C using TLV two-point calibration */
static int16_t rawToCelsiusX10(uint16_t raw) {
    int32_t diff = (int32_t)raw - (int32_t)g_cal30;
    int32_t span = (int32_t)g_cal85 - (int32_t)g_cal30;
    int32_t delta = i32_div_round(i32_mul(diff, 550), span);
    return (int16_t)(300 + delta);
}

/* ============================================================================
 * Part 2.2 & 2.3: FRAM Storage & Power-Loss Recovery
 * ============================================================================ */
static uint16_t computeChecksum(const FramRecord *r) {
    uint16_t cs = 0xA55AU;
    cs ^= r->magic;
    cs = (uint16_t)((cs << 1) | (cs >> 15));
    cs ^= r->version;
    cs += (uint16_t)(r->seq & 0xFFFFU);
    cs ^= (uint16_t)(r->seq >> 16);
    cs += (uint16_t)(r->commit_gen & 0xFFFFU);
    cs ^= (uint16_t)(r->commit_gen >> 16);
    cs += r->raw_adc;
    cs ^= (uint16_t)r->temp_c_x10;
    cs += (uint16_t)r->threshold_c_x10;
    cs ^= r->boot_count;
    cs += r->overheat;
    cs ^= (uint16_t)(r->unit_f ? 0x55AAU : 0x0000U);
    return cs;
}

static void copyRecordFromFRAM(uint8_t slot, FramRecord *dst) {
    dst->magic           = g_fram.slots[slot].magic;
    dst->version         = g_fram.slots[slot].version;
    dst->seq             = g_fram.slots[slot].seq;
    dst->commit_gen      = g_fram.slots[slot].commit_gen;
    dst->raw_adc         = g_fram.slots[slot].raw_adc;
    dst->temp_c_x10      = g_fram.slots[slot].temp_c_x10;
    dst->threshold_c_x10 = g_fram.slots[slot].threshold_c_x10;
    dst->boot_count      = g_fram.slots[slot].boot_count;
    dst->overheat        = g_fram.slots[slot].overheat;
    dst->unit_f          = g_fram.slots[slot].unit_f;
    dst->checksum        = g_fram.slots[slot].checksum;
}

static uint8_t isRecordValid(const FramRecord *r) {
    if (r->magic != FRAM_MAGIC || r->version != FRAM_VERSION) {
        return 0U;
    }
    return (computeChecksum(r) == r->checksum) ? 1U : 0U;
}

static inline void unlockDataFRAM(void) {
    /* Unlock Data FRAM (INFOMEM, DFWP=0) while keeping Program FRAM protected (PFWP=1) */
    SYSCFG0 = FWPW | PFWP;
}

static inline void lockDataFRAM(void) {
    /* Re-enable both Program and Data FRAM write protection */
    SYSCFG0 = FWPW | PFWP | DFWP;
}

/*
 * Immediately commit a record into the inactive FRAM slot (atomic A/B commit).
 * If append_history != 0, also records the sample in the FRAM ring history.
 */
static void writeRecordToFRAM(const FramRecord *rec, uint8_t append_history) {
    uint8_t next_slot = (g_active_slot == 0U) ? 1U : 0U;
    FramRecord staged = *rec;
    uint16_t cs;

    g_commit_gen++;
    staged.commit_gen = g_commit_gen;
    cs = computeChecksum(&staged);

    unlockDataFRAM();

    /* Step 1: Mark target slot invalid before updating fields */
    g_fram.slots[next_slot].magic = 0x0000U;

    /* Step 2: Write payload fields */
    g_fram.slots[next_slot].version         = staged.version;
    g_fram.slots[next_slot].seq             = staged.seq;
    g_fram.slots[next_slot].commit_gen      = staged.commit_gen;
    g_fram.slots[next_slot].raw_adc         = staged.raw_adc;
    g_fram.slots[next_slot].temp_c_x10      = staged.temp_c_x10;
    g_fram.slots[next_slot].threshold_c_x10 = staged.threshold_c_x10;
    g_fram.slots[next_slot].boot_count      = staged.boot_count;
    g_fram.slots[next_slot].overheat        = staged.overheat;
    g_fram.slots[next_slot].unit_f          = staged.unit_f;

    /* Step 3: Commit checksum & magic LAST */
    g_fram.slots[next_slot].checksum = cs;
    g_fram.slots[next_slot].magic    = FRAM_MAGIC;

    if (append_history) {
        uint16_t head = g_fram.history_head;
        if (head >= FRAM_HISTORY_LEN) {
            head = 0U;
        }
        g_fram.history[head].seq        = staged.seq;
        g_fram.history[head].raw_adc    = staged.raw_adc;
        g_fram.history[head].temp_c_x10 = staged.temp_c_x10;
        g_fram.history[head].boot_count = staged.boot_count;
        g_fram.history[head].overheat   = staged.overheat;

        g_fram.history_head = (uint16_t)((head + 1U) % FRAM_HISTORY_LEN);
        if (g_fram.history_count < FRAM_HISTORY_LEN) {
            g_fram.history_count++;
        }
    }

    lockDataFRAM();
    g_active_slot = next_slot;
}

static void saveTemperatureToFRAM(uint16_t raw_adc, int16_t temp_c_x10) {
    FramRecord rec;
    g_seq++;
    rec.magic           = FRAM_MAGIC;
    rec.version         = FRAM_VERSION;
    rec.seq             = g_seq;
    rec.commit_gen      = 0U;
    rec.raw_adc         = raw_adc;
    rec.temp_c_x10      = temp_c_x10;
    rec.threshold_c_x10 = g_threshold_c_x10;
    rec.boot_count      = g_boot_count;
    rec.overheat        = (temp_c_x10 >= g_threshold_c_x10) ? 1U : 0U;
    rec.unit_f          = g_unit_f ? 1U : 0U;
    rec.checksum        = 0U;

    writeRecordToFRAM(&rec, 1U);
}

/*
 * Recover the latest valid temperature record from Data FRAM on boot.
 * Returns 1 if a valid record was recovered, 0 if FRAM has no valid data (fresh boot).
 */
static uint8_t recoverFromFRAM(FramRecord *out) {
    FramRecord r0, r1;
    uint8_t v0, v1;

    copyRecordFromFRAM(0U, &r0);
    copyRecordFromFRAM(1U, &r1);
    v0 = isRecordValid(&r0);
    v1 = isRecordValid(&r1);

    if (v0 && v1) {
        if (r1.commit_gen > r0.commit_gen) {
            *out = r1;
            g_active_slot = 1U;
        } else {
            *out = r0;
            g_active_slot = 0U;
        }
        return 1U;
    } else if (v0) {
        *out = r0;
        g_active_slot = 0U;
        return 1U;
    } else if (v1) {
        *out = r1;
        g_active_slot = 1U;
        return 1U;
    }

    /* Fresh FRAM: ensure history counters are cleanly zeroed */
    unlockDataFRAM();
    g_fram.history_head = 0U;
    g_fram.history_count = 0U;
    lockDataFRAM();
    return 0U;
}

/* Persist updated threshold and C/F unit preference without advancing seq or history */
static void persistSettingsToFRAM(void) {
    FramRecord rec;
    if (recoverFromFRAM(&rec)) {
        rec.threshold_c_x10 = g_threshold_c_x10;
        rec.unit_f          = g_unit_f ? 1U : 0U;
        rec.overheat        = (rec.temp_c_x10 >= g_threshold_c_x10) ? 1U : 0U;
        writeRecordToFRAM(&rec, 0U);
    }
}

static void clearFRAM(void) {
    uint8_t i;
    unlockDataFRAM();
    g_fram.slots[0].magic = 0U;
    g_fram.slots[0].checksum = 0U;
    g_fram.slots[1].magic = 0U;
    g_fram.slots[1].checksum = 0U;
    g_fram.history_head = 0U;
    g_fram.history_count = 0U;
    for (i = 0; i < FRAM_HISTORY_LEN; i++) {
        g_fram.history[i].seq = 0U;
        g_fram.history[i].raw_adc = 0U;
        g_fram.history[i].temp_c_x10 = 0;
        g_fram.history[i].boot_count = 0U;
        g_fram.history[i].overheat = 0U;
    }
    lockDataFRAM();

    g_active_slot = 0U;
    g_seq = 0U;
    g_commit_gen = 0U;
    g_boot_count = 1U;
    g_threshold_c_x10 = DEFAULT_THRESHOLD_X10;
    g_unit_f = 0U;
    g_has_recovered = 0U;
    g_has_current = 0U;
    g_is_overheat = 0U;
    g_in_recovery_hold = 0U;
    g_display_mode = MODE_CURRENT;
}

/* ============================================================================
 * Part 2.4: Application Using Temperature Data Retrieved from FRAM
 * ============================================================================ */
static uint8_t processTemperatureFromFRAM(FramRecord *latest_out) {
    FramRecord rec;
    if (!recoverFromFRAM(&rec)) {
        g_is_overheat = 0U;
        setOverheatLED(0U);
        return 0U;
    }

    if (latest_out) {
        *latest_out = rec;
    }

    g_is_overheat = (rec.temp_c_x10 >= rec.threshold_c_x10) ? 1U : 0U;
    setOverheatLED(g_is_overheat);
    return g_is_overheat;
}

/* ============================================================================
 * Diagnostics / UART Reporting
 * ============================================================================ */
static void printFRAMDump(void) {
    FramRecord r0, r1;
    uint16_t count, head, i;

    copyRecordFromFRAM(0U, &r0);
    copyRecordFromFRAM(1U, &r1);

    uartPrint("\n--- FRAM Dump (INFOMEM @ 0x1800) ---\n");
    uartPrint("Slot A: ");
    if (isRecordValid(&r0)) {
        uartPrint("VALID  seq="); uartPrintU32(r0.seq);
        uartPrint(" raw="); uartPrintU32(r0.raw_adc);
        uartPrint(" temp="); uartPrintTempUnit(r0.temp_c_x10, (uint8_t)r0.unit_f);
        uartPrint(" thr="); uartPrintTempUnit(r0.threshold_c_x10, (uint8_t)r0.unit_f);
        uartPrint(" unit="); uartPutChar(r0.unit_f ? 'F' : 'C');
        uartPrint(" boot="); uartPrintU32(r0.boot_count);
        uartPrint(" cs="); uartPrintHex16(r0.checksum);
        uartPrint(r0.overheat ? " [OVERHEAT]\n" : " [OK]\n");
    } else {
        uartPrint("EMPTY/INVALID\n");
    }

    uartPrint("Slot B: ");
    if (isRecordValid(&r1)) {
        uartPrint("VALID  seq="); uartPrintU32(r1.seq);
        uartPrint(" raw="); uartPrintU32(r1.raw_adc);
        uartPrint(" temp="); uartPrintTempUnit(r1.temp_c_x10, (uint8_t)r1.unit_f);
        uartPrint(" thr="); uartPrintTempUnit(r1.threshold_c_x10, (uint8_t)r1.unit_f);
        uartPrint(" unit="); uartPutChar(r1.unit_f ? 'F' : 'C');
        uartPrint(" boot="); uartPrintU32(r1.boot_count);
        uartPrint(" cs="); uartPrintHex16(r1.checksum);
        uartPrint(r1.overheat ? " [OVERHEAT]\n" : " [OK]\n");
    } else {
        uartPrint("EMPTY/INVALID\n");
    }

    count = g_fram.history_count;
    head  = g_fram.history_head;
    if (count > FRAM_HISTORY_LEN) count = FRAM_HISTORY_LEN;
    if (head >= FRAM_HISTORY_LEN) head = 0U;

    uartPrint("Recent FRAM History (");
    uartPrintU32(count);
    uartPrint(" entries):\n");
    for (i = 0; i < count; i++) {
        uint16_t idx = (uint16_t)((head + FRAM_HISTORY_LEN - count + i) % FRAM_HISTORY_LEN);
        uartPrint("  #"); uartPrintU32(g_fram.history[idx].seq);
        uartPrint(" | boot="); uartPrintU32(g_fram.history[idx].boot_count);
        uartPrint(" | raw="); uartPrintU32(g_fram.history[idx].raw_adc);
        uartPrint(" | temp="); uartPrintTempUnit(g_fram.history[idx].temp_c_x10, g_unit_f);
        uartPrint(g_fram.history[idx].overheat ? " | LED2=ON (OVERHEAT)\n" : " | LED2=OFF\n");
    }
    uartPrint("------------------------------------\n");
}

static void printRecoveryBanner(uint8_t recovered, const FramRecord *rec) {
    uartPrint("\n==================================================\n");
    uartPrint(" MSP430FR4133 Lab 2 Part 2 - FRAM Temp Monitor\n");
    uartPrint("==================================================\n");
    uartPrint("TLV Cal30="); uartPrintU32(g_cal30);
    uartPrint(" Cal85="); uartPrintU32(g_cal85);
    uartPrint(g_tlv_valid ? " (factory TLV)\n" : " (fallback)\n");
    uartPrint("Boot #"); uartPrintU32(g_boot_count);
    uartPrint(" | Active FRAM Slot: ");
    uartPutChar(g_active_slot ? 'B' : 'A');
    uartPrint(" | Unit: ");
    uartPutChar(g_unit_f ? 'F' : 'C');
    uartPrint("\n");

    if (recovered) {
        uartPrint("[RECOVERY] Restored last valid temp from FRAM!\n");
        uartPrint("[RECOVERY] seq=#"); uartPrintU32(rec->seq);
        uartPrint(" | raw="); uartPrintU32(rec->raw_adc);
        uartPrint(" | temp="); uartPrintTempUnit(rec->temp_c_x10, g_unit_f);
        uartPrint(" | thr="); uartPrintTempUnit(rec->threshold_c_x10, g_unit_f);
        uartPrint(" | unit="); uartPutChar(g_unit_f ? 'F' : 'C');
        uartPrint(" | LED2=");
        uartPrint((rec->temp_c_x10 >= rec->threshold_c_x10) ? "ON (OVERHEAT)\n" : "OFF (NORMAL)\n");
    } else {
        uartPrint("[BOOT] No prior FRAM record found (fresh start).\n");
        uartPrint("[BOOT] Overheat threshold = ");
        uartPrintTempUnit(g_threshold_c_x10, g_unit_f);
        uartPrint("\n");
    }
    uartPrint("Commands: [+] thr+1C | [-] thr-1C | [m] mode | [u] C/F | [r] dump | [c] clear | [b] BOR\n");
    uartPrint("Buttons : S1 short=LCD mode, long(0.8s)=C/F | S2 short=threshold, long(2s)=clear FRAM\n");
}

static void toggleUnit(const char *source) {
    g_unit_f ^= 1U;
    persistSettingsToFRAM();
    updateLCD();
    uartPrint(source);
    uartPrint(" Unit -> ");
    uartPutChar(g_unit_f ? 'F' : 'C');
    uartPrint("\n");
}

static void cycleDisplayMode(const char *source) {
    uint8_t next = (uint8_t)((uint8_t)g_display_mode + 1U);
    if (next >= 3U) {
        next = 0U;
    }
    g_in_recovery_hold = 0U;
    g_display_mode = (DisplayMode)next;
    updateLCD();
    uartPrint(source);
    uartPrint(" LCD Mode -> ");
    uartPrint(displayModeName(g_display_mode));
    uartPrint("\n");
}

static void refreshOverheatState(void) {
    if (g_has_current) {
        g_is_overheat = (g_current_temp_c_x10 >= g_threshold_c_x10) ? 1U : 0U;
    } else if (g_has_recovered) {
        g_is_overheat = (g_recovered_rec.temp_c_x10 >= g_threshold_c_x10) ? 1U : 0U;
    } else {
        g_is_overheat = 0U;
    }
    setOverheatLED(g_is_overheat);
}

static void handleInput(void) {
    int ch = uartTryGetChar();
    if (ch >= 0) {
        if (ch == '+' || ch == '=') {
            if (g_threshold_c_x10 + 10 <= MAX_THRESHOLD_X10) {
                g_threshold_c_x10 += 10;
            }
            persistSettingsToFRAM();
            refreshOverheatState();
            updateLCD();
            uartPrint("[CMD] Threshold -> ");
            uartPrintTempUnit(g_threshold_c_x10, g_unit_f);
            uartPrint("\n");
        } else if (ch == '-' || ch == '_') {
            if (g_threshold_c_x10 - 10 >= MIN_THRESHOLD_X10) {
                g_threshold_c_x10 -= 10;
            }
            persistSettingsToFRAM();
            refreshOverheatState();
            updateLCD();
            uartPrint("[CMD] Threshold -> ");
            uartPrintTempUnit(g_threshold_c_x10, g_unit_f);
            uartPrint("\n");
        } else if (ch == 'm' || ch == 'M') {
            cycleDisplayMode("[CMD]");
        } else if (ch == 'u' || ch == 'U') {
            toggleUnit("[CMD]");
        } else if (ch == 'r' || ch == 'R') {
            printFRAMDump();
        } else if (ch == 'c' || ch == 'C') {
            clearFRAM();
            setOverheatLED(0U);
            updateLCD();
            uartPrint("[CMD] FRAM cleared! Fresh state initialized.\n");
        } else if (ch == 'b' || ch == 'B') {
            uartPrint("[CMD] Triggering software BOR reset...\n");
            delayMs(50U);
            PMMCTL0 = PMMPW | PMMSWBOR;
        }
    }

    /* Non-blocking Button S1 (P1.2 active low): short=cycle mode, long(~0.8s)=toggle C/F */
    if (!(P1IN & BIT2)) {
        if (g_s1_hold_ticks < 0xFFFFU) {
            g_s1_hold_ticks++;
        }
        if (g_s1_hold_ticks == S1_LONG_PRESS_TICKS && !g_s1_long_fired) {
            g_s1_long_fired = 1U;
            toggleUnit("[BTN S1 LONG]");
        }
    } else if (g_s1_hold_ticks > 0U) {
        if (!g_s1_long_fired) {
            cycleDisplayMode("[BTN S1]");
        }
        g_s1_hold_ticks = 0U;
        g_s1_long_fired = 0U;
    }

    /* Non-blocking Button S2 (P2.6 active low): short=cycle threshold, long(~2.0s)=clear FRAM */
    if (!(P2IN & BIT6)) {
        if (g_s2_hold_ticks < 0xFFFFU) {
            g_s2_hold_ticks++;
        }
        if (g_s2_hold_ticks == S2_LONG_PRESS_TICKS && !g_s2_long_fired) {
            g_s2_long_fired = 1U;
            clearFRAM();
            setOverheatLED(0U);
            updateLCD();
            uartPrint("[BTN S2 LONG] FRAM cleared!\n");
        }
    } else if (g_s2_hold_ticks > 0U) {
        if (!g_s2_long_fired) {
            g_in_recovery_hold = 0U;
            g_threshold_c_x10 -= 20;
            if (g_threshold_c_x10 < 180) {
                g_threshold_c_x10 = 320;
            }
            g_display_mode = MODE_THRESHOLD;
            persistSettingsToFRAM();
            refreshOverheatState();
            updateLCD();
            uartPrint("[BTN S2] Threshold -> ");
            uartPrintTempUnit(g_threshold_c_x10, g_unit_f);
            uartPrint("\n");
        }
        g_s2_hold_ticks = 0U;
        g_s2_long_fired = 0U;
    }
}

/* ============================================================================
 * Main Application Entry
 * ============================================================================ */
int main(void) {
    FramRecord recovered_rec;
    uint8_t recovered;
    uint8_t hold_ticks;

    /* Stop watchdog timer */
    WDTCTL = WDTPW | WDTHOLD;

    /* Initialize peripherals (initLCD must follow initGPIO which clears LOCKLPM5) */
    initGPIO();
    initLCD();
    initUART();
    initTemperatureSensor();

    /*
     * Step 1 (Power Recovery): Immediately inspect FRAM on reboot.
     * Retrieve last valid temperature record and apply LED2 & LCD policy BEFORE sampling anew.
     */
    recovered = recoverFromFRAM(&recovered_rec);
    if (recovered) {
        g_has_recovered = 1U;
        g_recovered_rec = recovered_rec;
        g_seq = recovered_rec.seq;
        g_commit_gen = recovered_rec.commit_gen;
        g_boot_count = (uint16_t)(recovered_rec.boot_count + 1U);
        g_threshold_c_x10 = recovered_rec.threshold_c_x10;
        g_unit_f = recovered_rec.unit_f ? 1U : 0U;
        g_in_recovery_hold = 1U;

        /* Apply overheating logic immediately using recovered FRAM temperature */
        processTemperatureFromFRAM(&recovered_rec);
        updateLCD();

        /* Persist incremented boot_count while preserving last temperature reading */
        recovered_rec.boot_count = g_boot_count;
        writeRecordToFRAM(&recovered_rec, 0U);
    } else {
        g_has_recovered = 0U;
        g_seq = 0U;
        g_commit_gen = 0U;
        g_boot_count = 1U;
        g_threshold_c_x10 = DEFAULT_THRESHOLD_X10;
        g_unit_f = 0U;
        g_is_overheat = 0U;
        g_in_recovery_hold = 0U;
        setOverheatLED(0U);
        updateLCD();
    }

    /*
     * Hold and announce recovered state briefly (~3 s) so a reconnecting USB serial
     * monitor and viewer looking at the LCD catch the recovered state right after power-on.
     */
    printRecoveryBanner(recovered, &g_recovered_rec);
    if (recovered) {
        for (hold_ticks = 0; hold_ticks < 3U; hold_ticks++) {
            uint8_t step;
            for (step = 0; step < 20U; step++) {
                delayMs(50U);
                handleInput();
            }
            uartPrint("[RECOVERY-HOLD ");
            uartPrintU32((uint32_t)(hold_ticks + 1U));
            uartPrint("/3] Using FRAM temp=");
            uartPrintTempUnit(g_recovered_rec.temp_c_x10, g_unit_f);
            uartPrint(" (seq=#"); uartPrintU32(g_recovered_rec.seq);
            uartPrint(", thr="); uartPrintTempUnit(g_recovered_rec.threshold_c_x10, g_unit_f);
            uartPrint(", LED2=");
            uartPrint((g_recovered_rec.temp_c_x10 >= g_threshold_c_x10) ? "ON)\n" : "OFF)\n");
        }
        g_in_recovery_hold = 0U;
        updateLCD();
    }

    /*
     * Step 2 (Periodic Collection -> FRAM Write -> Read Back from FRAM -> LED2 & LCD Policy)
     */
    for (;;) {
        FramRecord verified;
        uint16_t raw = readTemperatureFiltered();
        int16_t temp_c_x10 = rawToCelsiusX10(raw);
        uint8_t is_overheat;

        /* Immediately persist new reading into Data FRAM */
        saveTemperatureToFRAM(raw, temp_c_x10);

        /* Retrieve latest valid data back from FRAM and run application logic */
        is_overheat = processTemperatureFromFRAM(&verified);
        g_current_temp_c_x10 = verified.temp_c_x10;
        g_has_current = 1U;
        updateLCD();

        /* Report status over backchannel UART */
        uartPrint("[SAMPLE] boot=#"); uartPrintU32(verified.boot_count);
        uartPrint(" | seq=#"); uartPrintU32(verified.seq);
        uartPrint(" | slot="); uartPutChar(g_active_slot ? 'B' : 'A');
        uartPrint(" | raw="); uartPrintU32(verified.raw_adc);
        uartPrint(" | temp="); uartPrintTempUnit(verified.temp_c_x10, g_unit_f);
        uartPrint(" | thr="); uartPrintTempUnit(verified.threshold_c_x10, g_unit_f);
        uartPrint(" | mode="); uartPrint(displayModeName(g_display_mode));
        uartPrint(is_overheat ? " | OVERHEAT (LED2=ON)\n" : " | NORMAL (LED2=OFF)\n");

        /* Wait ~1 second while remaining responsive to UART commands & buttons */
        {
            uint8_t step;
            for (step = 0; step < 20U; step++) {
                delayMs(50U);
                handleInput();
            }
        }
    }
}
