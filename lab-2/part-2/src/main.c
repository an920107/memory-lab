/*
 * Lab 2 - Part 2: Collecting and Processing Temperature Data on MSP430FR4133 using FRAM
 *
 * Modules:
 *   - temp_sensor.c : Internal 10-bit ADC temperature sensor + TLV calibration (Part 2.1)
 *   - fram_store.c  : Data FRAM A/B ping-pong storage & recovery, schema v3 (Part 2.2 / 2.3)
 *   - board.c       : GPIO (LED2 P4.0, S1 P1.2, S2 P2.6), Timer0_A delay, software BOR
 *   - uart.c        : Backchannel UART (eUSCI_A0, P1.0/P1.1, 9600 8N1)
 *   - lcd.c         : Onboard LCD_E (FH-1138P 6-char segmented display)
 */

#include <stdint.h>
#include <msp430.h>

#include "board.h"
#include "fram_store.h"
#include "lcd.h"
#include "temp_sensor.h"
#include "uart.h"

/* Button timing thresholds (polled every 50 ms) */
#define S1_LONG_PRESS_TICKS     16U         /* ~0.8 s -> toggle C / F */
#define S2_LONG_PRESS_TICKS     40U         /* ~2.0 s -> clear FRAM */

typedef enum {
    MODE_CURRENT   = 0,
    MODE_LAST      = 1,
    MODE_THRESHOLD = 2
} DisplayMode;

/* Runtime state (RAM - wiped on power loss, reconstructed from FRAM on boot) */
static uint32_t    g_seq = 0UL;
static uint16_t    g_boot_count = 0U;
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

static const char *displayModeName(DisplayMode mode) {
    switch (mode) {
        case MODE_CURRENT:   return "CURRENT";
        case MODE_LAST:      return "LAST (FRAM RECOVERED)";
        case MODE_THRESHOLD: return "THRESHOLD";
    }
    return "UNKNOWN";
}

static void updateLCD(void) {
    if (g_in_recovery_hold && g_has_recovered) {
        lcdDisplayTemp('R', 1U, g_recovered_rec.temp_c_x10, g_unit_f, 1U, g_is_overheat);
        return;
    }

    switch (g_display_mode) {
        case MODE_CURRENT:
            lcdDisplayTemp(' ', g_has_current, g_current_temp_c_x10, g_unit_f, 0U, g_is_overheat);
            break;
        case MODE_LAST:
            lcdDisplayTemp('L', g_has_recovered, g_recovered_rec.temp_c_x10,
                           g_unit_f, g_has_recovered, g_is_overheat);
            break;
        case MODE_THRESHOLD:
            lcdDisplayTemp('T', 1U, g_threshold_c_x10, g_unit_f, 0U, g_is_overheat);
            break;
    }
}

/* ============================================================================
 * Part 2.4: Application Using Temperature Data Retrieved from FRAM
 * ============================================================================ */
static uint8_t processTemperatureFromFRAM(FramRecord *latest_out) {
    FramRecord rec;
    if (!framRecover(&rec)) {
        g_is_overheat = 0U;
        boardSetOverheatLED(0U);
        return 0U;
    }

    if (latest_out) {
        *latest_out = rec;
    }

    g_is_overheat = (rec.temp_c_x10 >= rec.threshold_c_x10) ? 1U : 0U;
    boardSetOverheatLED(g_is_overheat);
    return g_is_overheat;
}

static void printSlotStatus(const char *label, uint8_t slot) {
    FramRecord r;
    framReadSlot(slot, &r);
    uartPrint(label);
    if (framIsRecordValid(&r)) {
        uartPrint("VALID  seq="); uartPrintU32(r.seq);
        uartPrint(" raw="); uartPrintU32(r.raw_adc);
        uartPrint(" temp="); uartPrintTempUnit(r.temp_c_x10, (uint8_t)r.unit_f);
        uartPrint(" thr="); uartPrintTempUnit(r.threshold_c_x10, (uint8_t)r.unit_f);
        uartPrint(" unit="); uartPutChar(r.unit_f ? 'F' : 'C');
        uartPrint(" boot="); uartPrintU32(r.boot_count);
        uartPrint(" cs="); uartPrintHex16(r.checksum);
        uartPrint(r.overheat ? " [OVERHEAT]\n" : " [OK]\n");
    } else {
        uartPrint("EMPTY/INVALID\n");
    }
}

static void printFRAMDump(void) {
    uint16_t count = framGetHistoryCount();
    uint16_t i;

    uartPrint("\n--- FRAM Dump (INFOMEM @ 0x1800) ---\n");
    printSlotStatus("Slot A: ", 0U);
    printSlotStatus("Slot B: ", 1U);

    uartPrint("Recent FRAM History (");
    uartPrintU32(count);
    uartPrint(" entries):\n");
    for (i = 0U; i < count; i++) {
        FramHistoryEntry entry;
        if (framReadHistoryEntry(i, &entry)) {
            uartPrint("  #"); uartPrintU32(entry.seq);
            uartPrint(" | boot="); uartPrintU32(entry.boot_count);
            uartPrint(" | raw="); uartPrintU32(entry.raw_adc);
            uartPrint(" | temp="); uartPrintTempUnit(entry.temp_c_x10, g_unit_f);
            uartPrint(entry.overheat ? " | LED2=ON (OVERHEAT)\n" : " | LED2=OFF\n");
        }
    }
    uartPrint("------------------------------------\n");
}

static void printRecoveryBanner(uint8_t recovered, const FramRecord *rec) {
    uint16_t cal30 = 0U;
    uint16_t cal85 = 0U;
    uint8_t tlv_valid = 0U;

    tempSensorGetCalibration(&cal30, &cal85, &tlv_valid);

    uartPrint("\n==================================================\n");
    uartPrint(" MSP430FR4133 Lab 2 Part 2 - FRAM Temp Monitor\n");
    uartPrint("==================================================\n");
    uartPrint("TLV Cal30="); uartPrintU32(cal30);
    uartPrint(" Cal85="); uartPrintU32(cal85);
    uartPrint(tlv_valid ? " (factory TLV)\n" : " (fallback)\n");
    uartPrint("Boot #"); uartPrintU32(g_boot_count);
    uartPrint(" | Active FRAM Slot: ");
    uartPutChar(framGetActiveSlot() ? 'B' : 'A');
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
    framPersistSettings(g_threshold_c_x10, g_unit_f);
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
    boardSetOverheatLED(g_is_overheat);
}

static void resetState(void) {
    framClear();
    g_seq = 0UL;
    g_boot_count = 1U;
    g_threshold_c_x10 = DEFAULT_THRESHOLD_X10;
    g_unit_f = 0U;
    g_has_recovered = 0U;
    g_has_current = 0U;
    g_is_overheat = 0U;
    g_in_recovery_hold = 0U;
    g_display_mode = MODE_CURRENT;
    boardSetOverheatLED(0U);
    updateLCD();
}

static void handleInput(void) {
    int ch = uartTryGetChar();
    if (ch >= 0) {
        if (ch == '+' || ch == '=') {
            if (g_threshold_c_x10 + 10 <= MAX_THRESHOLD_X10) {
                g_threshold_c_x10 += 10;
            }
            framPersistSettings(g_threshold_c_x10, g_unit_f);
            refreshOverheatState();
            updateLCD();
            uartPrint("[CMD] Threshold -> ");
            uartPrintTempUnit(g_threshold_c_x10, g_unit_f);
            uartPrint("\n");
        } else if (ch == '-' || ch == '_') {
            if (g_threshold_c_x10 - 10 >= MIN_THRESHOLD_X10) {
                g_threshold_c_x10 -= 10;
            }
            framPersistSettings(g_threshold_c_x10, g_unit_f);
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
            resetState();
            uartPrint("[CMD] FRAM cleared! Fresh state initialized.\n");
        } else if (ch == 'b' || ch == 'B') {
            uartPrint("[CMD] Triggering software BOR reset...\n");
            boardDelayMs(50U);
            boardTriggerBOR();
        }
    }

    /* Non-blocking Button S1 (P1.2 active low): short=cycle mode, long(~0.8s)=toggle C/F */
    if (boardIsButtonS1Pressed()) {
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
    if (boardIsButtonS2Pressed()) {
        if (g_s2_hold_ticks < 0xFFFFU) {
            g_s2_hold_ticks++;
        }
        if (g_s2_hold_ticks == S2_LONG_PRESS_TICKS && !g_s2_long_fired) {
            g_s2_long_fired = 1U;
            resetState();
            uartPrint("[BTN S2 LONG] FRAM cleared!\n");
        }
    } else if (g_s2_hold_ticks > 0U) {
        if (!g_s2_long_fired) {
            g_in_recovery_hold = 0U;
            g_threshold_c_x10 -= 20;
            if (g_threshold_c_x10 < MIN_THRESHOLD_X10) {
                g_threshold_c_x10 = MAX_THRESHOLD_X10;
            }
            g_display_mode = MODE_THRESHOLD;
            framPersistSettings(g_threshold_c_x10, g_unit_f);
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

int main(void) {
    FramRecord recovered_rec;
    uint8_t recovered;
    uint8_t hold_ticks;

    /* Stop watchdog timer */
    WDTCTL = WDTPW | WDTHOLD;

    /* Initialize peripherals (lcdInit must follow boardInitGPIO which clears LOCKLPM5) */
    boardInitGPIO();
    lcdInit();
    uartInit();
    initTemperatureSensor();

    /*
     * Step 1 (Power Recovery): Immediately inspect FRAM on reboot.
     * Retrieve last valid temperature record and apply LED2 & LCD policy BEFORE sampling anew.
     */
    recovered = framRecover(&recovered_rec);
    if (recovered) {
        g_has_recovered = 1U;
        g_recovered_rec = recovered_rec;
        g_seq = recovered_rec.seq;
        g_boot_count = (uint16_t)(recovered_rec.boot_count + 1U);
        g_threshold_c_x10 = recovered_rec.threshold_c_x10;
        g_unit_f = recovered_rec.unit_f ? 1U : 0U;
        g_in_recovery_hold = 1U;

        /* Apply overheating logic immediately using recovered FRAM temperature */
        processTemperatureFromFRAM(&recovered_rec);
        updateLCD();

        /* Persist incremented boot_count while preserving last temperature reading */
        recovered_rec.boot_count = g_boot_count;
        framUpdateRecord(&recovered_rec);
    } else {
        g_has_recovered = 0U;
        g_seq = 0UL;
        g_boot_count = 1U;
        g_threshold_c_x10 = DEFAULT_THRESHOLD_X10;
        g_unit_f = 0U;
        g_is_overheat = 0U;
        g_in_recovery_hold = 0U;
        boardSetOverheatLED(0U);
        updateLCD();
    }

    /*
     * Hold and announce recovered state briefly (~3 s) so a reconnecting USB serial
     * monitor and viewer looking at the LCD catch the recovered state right after power-on.
     */
    printRecoveryBanner(recovered, &g_recovered_rec);
    if (recovered) {
        for (hold_ticks = 0U; hold_ticks < 3U; hold_ticks++) {
            uint8_t step;
            for (step = 0U; step < 20U; step++) {
                boardDelayMs(50U);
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
        g_seq++;
        framSaveSample(g_seq, raw, temp_c_x10, g_threshold_c_x10, g_boot_count, g_unit_f);

        /* Retrieve latest valid data back from FRAM and run application logic */
        is_overheat = processTemperatureFromFRAM(&verified);
        g_current_temp_c_x10 = verified.temp_c_x10;
        g_has_current = 1U;
        updateLCD();

        /* Report status over backchannel UART */
        uartPrint("[SAMPLE] boot=#"); uartPrintU32(verified.boot_count);
        uartPrint(" | seq=#"); uartPrintU32(verified.seq);
        uartPrint(" | slot="); uartPutChar(framGetActiveSlot() ? 'B' : 'A');
        uartPrint(" | raw="); uartPrintU32(verified.raw_adc);
        uartPrint(" | temp="); uartPrintTempUnit(verified.temp_c_x10, g_unit_f);
        uartPrint(" | thr="); uartPrintTempUnit(verified.threshold_c_x10, g_unit_f);
        uartPrint(" | mode="); uartPrint(displayModeName(g_display_mode));
        uartPrint(is_overheat ? " | OVERHEAT (LED2=ON)\n" : " | NORMAL (LED2=OFF)\n");

        /* Wait ~1 second while remaining responsive to UART commands & buttons */
        {
            uint8_t step;
            for (step = 0U; step < 20U; step++) {
                boardDelayMs(50U);
                handleInput();
            }
        }
    }
}
