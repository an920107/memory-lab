#ifndef FRAM_STORE_H
#define FRAM_STORE_H

#include <stdint.h>

#define FRAM_MAGIC              0x5445U     /* "TE" marker for valid FRAM record */
#define FRAM_VERSION            0x0003U     /* v3 adds monotonic commit_gen for atomic tie-breaking */
#define FRAM_HISTORY_LEN        8U

/* Default overheat threshold in tenths of deg C (e.g., 240 = 24.0 C) */
#define DEFAULT_THRESHOLD_X10   240
#define MIN_THRESHOLD_X10       120
#define MAX_THRESHOLD_X10       280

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

uint8_t framRecover(FramRecord *out);
void framSaveSample(uint32_t seq, uint16_t raw_adc, int16_t temp_c_x10,
                    int16_t threshold_c_x10, uint16_t boot_count, uint8_t unit_f);
void framUpdateRecord(const FramRecord *rec);
void framPersistSettings(int16_t threshold_c_x10, uint8_t unit_f);
void framClear(void);
uint8_t framGetActiveSlot(void);
uint8_t framIsRecordValid(const FramRecord *r);
void framReadSlot(uint8_t slot, FramRecord *dst);
uint16_t framGetHistoryCount(void);
uint8_t framReadHistoryEntry(uint16_t oldest_index, FramHistoryEntry *dst);

#endif /* FRAM_STORE_H */
