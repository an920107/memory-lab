#include "fram_store.h"

#include <msp430.h>

/*
 * Data FRAM Persistent Layout (INFOMEM: 0x1800 - 0x19FF, 512 bytes)
 * Placed in .infoA (NOLOAD) so it survives resets, power loss, and code reflashes.
 */
typedef struct {
    FramRecord       slots[2];                  /* Atomic A/B ping-pong slots */
    uint16_t         history_head;              /* Next index to write in ring buffer */
    uint16_t         history_count;             /* Number of valid entries (0..FRAM_HISTORY_LEN) */
    FramHistoryEntry history[FRAM_HISTORY_LEN]; /* Recent persisted samples */
} FramStorage;

__attribute__((section(".infoA"), used))
static volatile FramStorage g_fram;

static uint8_t  s_active_slot = 0U;
static uint32_t s_commit_gen = 0UL;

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
    uint8_t next_slot = (s_active_slot == 0U) ? 1U : 0U;
    FramRecord staged = *rec;
    uint16_t cs;

    s_commit_gen++;
    staged.commit_gen = s_commit_gen;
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
    s_active_slot = next_slot;
}

void framReadSlot(uint8_t slot, FramRecord *dst) {
    if (slot >= 2U) {
        return;
    }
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

uint8_t framIsRecordValid(const FramRecord *r) {
    if (r->magic != FRAM_MAGIC || r->version != FRAM_VERSION) {
        return 0U;
    }
    return (computeChecksum(r) == r->checksum) ? 1U : 0U;
}

/*
 * Recover the latest valid temperature record from Data FRAM on boot.
 * Returns 1 if a valid record was recovered, 0 if FRAM has no valid data (fresh boot).
 */
uint8_t framRecover(FramRecord *out) {
    FramRecord r0, r1;
    uint8_t v0, v1;

    framReadSlot(0U, &r0);
    framReadSlot(1U, &r1);
    v0 = framIsRecordValid(&r0);
    v1 = framIsRecordValid(&r1);

    if (v0 && v1) {
        if (r1.commit_gen > r0.commit_gen) {
            *out = r1;
            s_active_slot = 1U;
        } else {
            *out = r0;
            s_active_slot = 0U;
        }
        s_commit_gen = out->commit_gen;
        return 1U;
    } else if (v0) {
        *out = r0;
        s_active_slot = 0U;
        s_commit_gen = out->commit_gen;
        return 1U;
    } else if (v1) {
        *out = r1;
        s_active_slot = 1U;
        s_commit_gen = out->commit_gen;
        return 1U;
    }

    /* Fresh FRAM: ensure history counters are cleanly zeroed */
    unlockDataFRAM();
    g_fram.history_head = 0U;
    g_fram.history_count = 0U;
    lockDataFRAM();
    s_active_slot = 0U;
    s_commit_gen = 0UL;
    return 0U;
}

void framSaveSample(uint32_t seq, uint16_t raw_adc, int16_t temp_c_x10,
                    int16_t threshold_c_x10, uint16_t boot_count, uint8_t unit_f) {
    FramRecord rec;
    rec.magic           = FRAM_MAGIC;
    rec.version         = FRAM_VERSION;
    rec.seq             = seq;
    rec.commit_gen      = 0UL;
    rec.raw_adc         = raw_adc;
    rec.temp_c_x10      = temp_c_x10;
    rec.threshold_c_x10 = threshold_c_x10;
    rec.boot_count      = boot_count;
    rec.overheat        = (temp_c_x10 >= threshold_c_x10) ? 1U : 0U;
    rec.unit_f          = unit_f ? 1U : 0U;
    rec.checksum        = 0U;

    writeRecordToFRAM(&rec, 1U);
}

void framUpdateRecord(const FramRecord *rec) {
    writeRecordToFRAM(rec, 0U);
}

/* Persist updated threshold and C/F unit preference without advancing seq or history */
void framPersistSettings(int16_t threshold_c_x10, uint8_t unit_f) {
    FramRecord rec;
    if (framRecover(&rec)) {
        rec.threshold_c_x10 = threshold_c_x10;
        rec.unit_f          = unit_f ? 1U : 0U;
        rec.overheat        = (rec.temp_c_x10 >= threshold_c_x10) ? 1U : 0U;
        writeRecordToFRAM(&rec, 0U);
    }
}

void framClear(void) {
    uint8_t i;
    unlockDataFRAM();
    g_fram.slots[0].magic = 0U;
    g_fram.slots[0].checksum = 0U;
    g_fram.slots[1].magic = 0U;
    g_fram.slots[1].checksum = 0U;
    g_fram.history_head = 0U;
    g_fram.history_count = 0U;
    for (i = 0U; i < FRAM_HISTORY_LEN; i++) {
        g_fram.history[i].seq = 0UL;
        g_fram.history[i].raw_adc = 0U;
        g_fram.history[i].temp_c_x10 = 0;
        g_fram.history[i].boot_count = 0U;
        g_fram.history[i].overheat = 0U;
    }
    lockDataFRAM();

    s_active_slot = 0U;
    s_commit_gen = 0UL;
}

uint8_t framGetActiveSlot(void) {
    return s_active_slot;
}

uint16_t framGetHistoryCount(void) {
    uint16_t count = g_fram.history_count;
    return (count > FRAM_HISTORY_LEN) ? FRAM_HISTORY_LEN : count;
}

uint8_t framReadHistoryEntry(uint16_t oldest_index, FramHistoryEntry *dst) {
    uint16_t count = framGetHistoryCount();
    uint16_t head = g_fram.history_head;
    uint16_t idx;

    if (oldest_index >= count) {
        return 0U;
    }
    if (head >= FRAM_HISTORY_LEN) {
        head = 0U;
    }

    idx = (uint16_t)((head + FRAM_HISTORY_LEN - count + oldest_index) % FRAM_HISTORY_LEN);
    dst->seq        = g_fram.history[idx].seq;
    dst->raw_adc    = g_fram.history[idx].raw_adc;
    dst->temp_c_x10 = g_fram.history[idx].temp_c_x10;
    dst->boot_count = g_fram.history[idx].boot_count;
    dst->overheat   = g_fram.history[idx].overheat;
    return 1U;
}
