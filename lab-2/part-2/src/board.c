#include "board.h"

#include <msp430.h>

void boardInitGPIO(void) {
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

void boardSetOverheatLED(uint8_t on) {
    if (on) {
        P4OUT |= BIT0;
    } else {
        P4OUT &= ~BIT0;
    }
}

uint8_t boardIsButtonS1Pressed(void) {
    return (!(P1IN & BIT2)) ? 1U : 0U;
}

uint8_t boardIsButtonS2Pressed(void) {
    return (!(P2IN & BIT6)) ? 1U : 0U;
}

/* Blocking delay in milliseconds using Timer0_A sourced by 32768 Hz ACLK */
void boardDelayMs(uint16_t ms) {
    /* 32768 Hz / 8 = 4096 Hz (~4.096 ticks/ms). Loop in 100 ms chunks to avoid 16-bit overflow. */
    while (ms > 0U) {
        uint16_t chunk = (ms > 100U) ? 100U : ms;
        uint16_t ticks = (uint16_t)(((uint32_t)chunk << 2) + (chunk >> 3)); /* ~4.125 ticks/ms */
        if (ticks == 0U) {
            ticks = 1U;
        }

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

void boardTriggerBOR(void) {
    PMMCTL0 = PMMPW | PMMSWBOR;
}
