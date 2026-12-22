// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
#include "PDAPCIeDART.h"

#define kStream             0u              /* the device tree's iommu-map */
#define kRequester          0x100u          /* bus 1, device 0, function 0: not Bluetooth */

#define kTLBCommand         0x80
#define kTLBBusy            (1u << 31)
#define kTLBFlushStream     (1u << 8)
#define kError              0x100
#define kErrorFlag          (1u << 31)
#define kErrorAddressLow    0x170
#define kErrorAddressHigh   0x174
#define kProtect            0x200
#define kProtectTables      1u
#define kEnableStreams      0xc00
#define kControl            0x1000
#define kControlTranslate   1u
#define kRoot               0x1400

#define kEntryValid         1ULL
#define kEntryWholePage     (0xfffULL << 40)
#define kEntryAddress       0x3ffffffc00ULL     /* physical address bits 41..14, four places down */

/* port register: which stream a requester's traffic belongs to */
#define kPortStreams        0x3000
#define kPortStreamValid    (1u << 31)

/* the root port's command register: until it may master the bus, it refuses what the chip asks of memory */
#define kRootCommand        0x04
#define kRootMaster         (1u << 2)

void
PDAPCIeDART::init(PDAPCIeBus *bus, uint64_t *root, uint64_t rootPhys, uint64_t *leaf, uint64_t leafPhys)
{
    fBus = bus;
    fRoot = root;
    fRootPhys = rootPhys;
    fLeaf = leaf;
    fLeafPhys = leafPhys;
    fBlock = ~0u;
}

bool
PDAPCIeDART::map(uint32_t address, uint64_t phys)
{
    uint32_t block = address >> 25;

    if (((address | phys) & (kPDDARTPageSize - 1)) != 0 || (phys >> 42) != 0 || phys == 0 ||
        (fBlock != ~0u && fBlock != block)) {
        fBus->log("this memory cannot be given to the chip, at", address);
        return false;
    }
    fBlock = block;
    fLeaf[(address >> 14) & 0x7ff] = ((phys >> 4) & kEntryAddress) | kEntryWholePage | kEntryValid;
    return true;
}

bool
PDAPCIeDART::enable(void)
{
    uint32_t root = (uint32_t)(fRootPhys >> 14) << 2 | 1, entry = kPortStreamValid | kStream << 16 | kRequester;
    uint32_t control = kControl + 4 * kStream, busy = kTLBBusy;

    if (fBlock == ~0u || ((fRootPhys | fLeafPhys) & (kPDDARTPageSize - 1)) != 0 || (fRootPhys >> 42) != 0 ||
        (fLeafPhys >> 42) != 0) {
        fBus->log("the DART's tables are misplaced", 0);
        return false;
    }
    if (fBus->read32(PDAPCIeBus::kDART, kProtect) & kProtectTables) {
        fBus->log("the DART is locked, control", fBus->read32(PDAPCIeBus::kDART, control));
        return false;
    }
    fRoot[fBlock] = ((fLeafPhys >> 4) & kEntryAddress) | kEntryValid;

    fBus->write32(PDAPCIeBus::kDART, control, 0);       /* neither translate nor bypass: blocked */
    fBus->write32(PDAPCIeBus::kDART, kRoot + 4 * kStream, root);
    fBus->write32(PDAPCIeBus::kDART, kTLBCommand, kTLBFlushStream | kStream);
    for (int i = 0; i < 1000 && (busy = fBus->read32(PDAPCIeBus::kDART, kTLBCommand) & kTLBBusy) != 0; i++) {
        fBus->delayUS(1);
    }
    if (busy != 0) {
        fBus->log("the DART does not flush", busy);
        return false;
    }
    fBus->write32(PDAPCIeBus::kDART, kError, fBus->read32(PDAPCIeBus::kDART, kError));
    fBus->write32(PDAPCIeBus::kDART, kEnableStreams, 1u << kStream);
    fBus->write32(PDAPCIeBus::kDART, control, kControlTranslate);
    if (fBus->read32(PDAPCIeBus::kDART, control) != kControlTranslate ||
        fBus->read32(PDAPCIeBus::kDART, kRoot + 4 * kStream) != root) {
        fBus->log("the DART does not take its settings, control", fBus->read32(PDAPCIeBus::kDART, control));
        fBus->write32(PDAPCIeBus::kDART, control, 0);
        return false;
    }
    fBus->write32(PDAPCIeBus::kPort, kPortStreams, entry);
    if (fBus->read32(PDAPCIeBus::kPort, kPortStreams) != entry) {
        fBus->log("the port does not take the chip's stream", fBus->read32(PDAPCIeBus::kPort, kPortStreams));
        return false;
    }
    /* the upper half is status, cleared by writing ones */
    fBus->write32(PDAPCIeBus::kConfig, kRootCommand,
        (fBus->read32(PDAPCIeBus::kConfig, kRootCommand) & 0xffff) | kRootMaster);
    if (!(fBus->read32(PDAPCIeBus::kConfig, kRootCommand) & kRootMaster)) {
        fBus->log("the root port does not let the chip reach memory", fBus->read32(PDAPCIeBus::kConfig, kRootCommand));
        return false;
    }
    return true;
}

bool
PDAPCIeDART::fault(uint32_t *error, uint64_t *address)
{
    *error = fBus->read32(PDAPCIeBus::kDART, kError);
    if (!(*error & kErrorFlag)) {
        return false;
    }
    *address = (uint64_t)fBus->read32(PDAPCIeBus::kDART, kErrorAddressHigh) << 32 |
        fBus->read32(PDAPCIeBus::kDART, kErrorAddressLow);
    fBus->write32(PDAPCIeBus::kDART, kError, *error);
    return true;
}
