#include "temp_sensor.h"

#include <msp430.h>

#include "board.h"

/* Factory TLV calibration addresses for MSP430FR4133 10-bit ADC @ 1.5V ref */
#define TLV_CAL_ADC_15V_30C (*(volatile uint16_t *)(uintptr_t)0x1A1AU)
#define TLV_CAL_ADC_15V_85C (*(volatile uint16_t *)(uintptr_t)0x1A1CU)

/* Fallback typical values if TLV is unreadable/blank (10-bit @ 1.5V) */
#define FALLBACK_CAL_30C    493U
#define FALLBACK_CAL_85C    588U

static uint16_t s_cal30 = FALLBACK_CAL_30C;
static uint16_t s_cal85 = FALLBACK_CAL_85C;
static uint8_t  s_tlv_valid = 0U;

static int32_t divRound(int32_t num, int32_t den) {
    if (den <= 0L) {
        return 0L;
    }
    return (num >= 0L) ? ((num + den / 2L) / den) : ((num - den / 2L) / den);
}

void initTemperatureSensor(void) {
    /* Read factory TLV temperature calibration constants */
    uint16_t c30 = TLV_CAL_ADC_15V_30C;
    uint16_t c85 = TLV_CAL_ADC_15V_85C;
    if (c30 != 0xFFFFU && c85 != 0xFFFFU && c30 > 100U && c85 > c30 && c85 < 1024U) {
        s_cal30 = c30;
        s_cal85 = c85;
        s_tlv_valid = 1U;
    } else {
        s_cal30 = FALLBACK_CAL_30C;
        s_cal85 = FALLBACK_CAL_85C;
        s_tlv_valid = 0U;
    }

    /* Enable internal 1.5V reference and internal temperature sensor */
    PMMCTL0_H = PMMPW_H;
    PMMCTL2 |= INTREFEN | TSENSOREN;
    PMMCTL0_H = 0x00;

    /* Wait for internal reference to stabilize (datasheet minimum is ~30 us) */
    boardDelayMs(2U);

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
uint16_t readTemperatureFiltered(void) {
    uint16_t sum = 0U;
    uint8_t i;
    for (i = 0U; i < 4U; i++) {
        sum += (uint16_t)readTemperature();
    }
    return (uint16_t)((sum + 2U) >> 2);
}

/* Convert raw 10-bit ADC code to temperature in 0.1 deg C using TLV two-point calibration */
int16_t rawToCelsiusX10(uint16_t raw) {
    int32_t diff = (int32_t)raw - (int32_t)s_cal30;
    int32_t span = (int32_t)s_cal85 - (int32_t)s_cal30;
    return (int16_t)(300L + divRound(diff * 550L, span));
}

int16_t celsiusX10ToUnitX10(int16_t c_x10, uint8_t use_f) {
    if (!use_f) {
        return c_x10;
    }
    return (int16_t)(divRound((int32_t)c_x10 * 9L, 5L) + 320L);
}

void tempSensorGetCalibration(uint16_t *cal30, uint16_t *cal85, uint8_t *tlv_valid) {
    if (cal30) {
        *cal30 = s_cal30;
    }
    if (cal85) {
        *cal85 = s_cal85;
    }
    if (tlv_valid) {
        *tlv_valid = s_tlv_valid;
    }
}
