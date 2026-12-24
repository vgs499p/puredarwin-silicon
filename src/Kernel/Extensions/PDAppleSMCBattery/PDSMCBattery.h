// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * What the SMC's keys say about the battery, no kernel headers so tools/j713/test_smc.cpp can run
 * it. Names and units were compared with what macOS shows on the same Mac.
 */
#ifndef PD_SMC_BATTERY_H
#define PD_SMC_BATTERY_H

#include "../PDAppleMTP/PDAppleSMC.h"

#define kPDBatteryNoTime 65535

struct PDBatteryState {
    bool external, charging, full;
    uint32_t percent;                   /* the number macOS shows */
    uint32_t remaining, capacity, design; /* mAh */
    uint32_t voltage;                   /* mV */
    int32_t current;                    /* mA, negative while it discharges */
    uint32_t cycles;
    uint32_t toEmpty, toFull;           /* minutes, or kPDBatteryNoTime */
};

/* older SMC firmware passes B0RM on in the gauge's big-endian order; the percentage tells which it is */
static inline uint32_t
PDBatteryRemaining(uint32_t raw, uint32_t percent, uint32_t capacity)
{
    uint32_t swapped = ((raw & 0xff) << 8) | ((raw >> 8) & 0xff), want = capacity * percent / 100;
    uint32_t off = raw > want ? raw - want : want - raw;
    uint32_t offSwapped = swapped > want ? swapped - want : want - swapped;

    return offSwapped < off ? swapped : raw;
}

/* false without a battery that answers, state is then left alone */
static inline bool
PDSMCReadBattery(PDAppleSMC *smc, PDBatteryState *state)
{
    PDBatteryState s = {};
    uint32_t value;

    if (!smc->readKey("BUIC", 1, &s.percent) || s.percent > 100 || !smc->readKey("B0AV", 2, &s.voltage) ||
        s.voltage == 0 || !smc->readKey("B0FC", 2, &s.capacity) || s.capacity == 0) {
        return false;
    }
    if (smc->readKey("B0AC", 2, &value)) {
        s.current = (int16_t)value;
    }
    s.remaining = smc->readKey("B0RM", 2, &value) ? PDBatteryRemaining(value, s.percent, s.capacity) :
        s.capacity * s.percent / 100;
    smc->readKey("B0DC", 2, &s.design);
    smc->readKey("B0CT", 2, &s.cycles);
    if (!smc->readKey("B0TE", 2, &s.toEmpty)) s.toEmpty = kPDBatteryNoTime;
    if (!smc->readKey("B0TF", 2, &s.toFull)) s.toFull = kPDBatteryNoTime;
    /* a charger is there (CHCE), or lets current in (CHIS) */
    if (smc->readKey("CHCE", 1, &value) && value != 0) s.external = true;
    if (smc->readKey("CHIS", 4, &value) && value != 0) s.external = true;
    if (s.current > 0) s.external = true;
    s.charging = s.current > 0;
    s.full = s.external && smc->readKey("BSFC", 1, &value) && value != 0;
    if (s.full) s.toFull = 0;
    *state = s;
    return true;
}

#endif
