// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * The DART (Apple's IOMMU) between PCIe port 0 and the Mac's memory: the Wi-Fi chip reaches the
 * pages given to map() and nothing else. Two table levels of 2048 entries, 16 KB pages.
 */
#ifndef PD_APCIE_DART_H
#define PD_APCIE_DART_H

#include "PDAPCIePort.h"

#define kPDDARTPageSize     0x4000u
#define kPDDARTTables       2               /* pages it needs for itself */

class PDAPCIeDART {
public:
    /* one zeroed page for each table; everything mapped has to lie in the same 32 MB of addresses */
    void init(PDAPCIeBus *bus, uint64_t *root, uint64_t rootPhys, uint64_t *leaf, uint64_t leafPhys);
    bool map(uint32_t address, uint64_t phys);
    /* translate for the chip's Wi-Fi function; nothing gets through before this */
    bool enable(void);
    /* a blocked access since the last call */
    bool fault(uint32_t *error, uint64_t *address);

private:
    PDAPCIeBus *fBus;
    uint64_t *fRoot, *fLeaf;
    uint64_t fRootPhys, fLeafPhys;
    uint32_t fBlock;
};

#endif
