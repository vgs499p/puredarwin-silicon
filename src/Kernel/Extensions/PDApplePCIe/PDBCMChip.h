// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * The Broadcom Wi-Fi chip behind PDAPCIePort: find its cores, halt its CPU, load the firmware into
 * its own memory and start it, all through its two BARs. It reaches the Mac's memory only after
 * allowDMA(), and then what PDAPCIeDART lets it. tools/j713/test_bcm.cpp runs it against a model.
 */
#ifndef PD_BCM_CHIP_H
#define PD_BCM_CHIP_H

#include "PDAPCIePort.h"

/* a part of wififw.bin (tools/j713/wififw.py) */
struct PDBlob {
    const uint8_t *data;
    uint32_t length;
};

struct PDWLANFirmware {
    PDBlob code, signature, settings, regulatory, txCap;

    bool parse(const uint8_t *file, uint32_t length);
};

#define kPDSeedLength   256

class PDBCMChip {
public:
    /* halts and resets the chip and measures its memory; the port has identified it already */
    bool attach(PDAPCIeBus *bus);
    bool boot(const PDWLANFirmware &firmware, const uint8_t seed[kPDSeedLength]);
    /* the newest part of the firmware's own log, NUL-terminated */
    uint32_t console(char *text, uint32_t size);

    /* between attach() and boot(), with the DART on */
    void allowDMA(bool allow);

    /* for PDBCMRings, with the firmware running */
    uint32_t ram(uint32_t address) { return fBus->read32(PDAPCIeBus::kChipRAM, address); }
    void setRAM(uint32_t address, uint32_t value) { fBus->write32(PDAPCIeBus::kChipRAM, address, value); }
    bool inRAM(uint32_t address, uint32_t length) const;
    void writePCIe(uint32_t offset, uint32_t value);

    uint32_t ramBase, ramSize, sharedAddress, sharedFlags;

private:
    struct Core { uint32_t id, revision, base, wrapper; };
    enum { kMaxCores = 24 };

    PDAPCIeBus *fBus;
    Core fCores[kMaxCores];
    uint32_t fCoreCount, fWindow;

    uint32_t config(uint32_t offset) { return fBus->read32(PDAPCIeBus::kConfig, (1 << 20) | offset); }
    void setConfig(uint32_t offset, uint32_t value) { fBus->write32(PDAPCIeBus::kConfig, (1 << 20) | offset, value); }
    uint32_t select(uint32_t address);
    uint32_t read(uint32_t address) { return fBus->read32(PDAPCIeBus::kChip, select(address)); }
    void write(uint32_t address, uint32_t value) { fBus->write32(PDAPCIeBus::kChip, select(address), value); }

    const Core *core(uint32_t id) const;
    const Core *cpu(void) const;
    bool scan(void);
    void disableCore(const Core *c, uint32_t before, uint32_t during);
    bool resetCore(const Core *c, uint32_t before, uint32_t during, uint32_t after);
    bool halt(void);
    bool resetChip(void);
    bool measureRAM(void);
    void copyToRAM(uint32_t address, const uint8_t *data, uint32_t length);
    uint32_t record(uint32_t top, uint32_t type, uint32_t length, bool checked);
};

#endif
