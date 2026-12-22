// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * The SN201202x USB-C power controllers of the M4 MacBook Air, one per port, behind an SPMI bus.
 * A port gives a device no power until its controller has been told that the system is on. This
 * wakes a controller, tells it that, and reads what is plugged in; it changes nothing else.
 * tools/j713/test_typec.cpp runs it against a model.
 */
#ifndef PD_TYPE_C_H
#define PD_TYPE_C_H

#include <stdint.h>

#define kPDTypeCSPMIPhys    0x388908000ULL
#define kPDTypeCSPMISize    0x4000              /* the registers are the first 0x100 */

class PDTypeCBus {
public:
    virtual uint32_t read32(uint32_t offset) = 0;
    virtual void write32(uint32_t offset, uint32_t value) = 0;
    virtual void delayMS(uint32_t ms) = 0;
    virtual void log(const char *what, uint64_t value) = 0;

protected:
    ~PDTypeCBus() {}
};

class PDTypeC {
public:
    /* wakes the controller at this SPMI address and puts it in the system-on state */
    bool open(PDTypeCBus *bus, uint8_t address);
    /* bit 0: something is plugged in; bit 5: this side supplies power */
    bool status(uint32_t *value);

private:
    PDTypeCBus *fBus;
    uint8_t fAddress;

    bool transfer(uint8_t opcode, uint16_t extra, const uint8_t *out, uint32_t outLength,
        uint8_t *in, uint32_t inLength);
    bool select(uint8_t reg);
    bool readReg(uint8_t reg, uint8_t *data, uint32_t length);
    bool writeReg(uint8_t reg, const uint8_t *data, uint32_t length);
    bool commandDone(uint32_t ms);
};

#endif
