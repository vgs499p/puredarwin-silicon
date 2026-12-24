// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/* PDApplePMU's bus on the real hardware, for the kexts that use it. */
#ifndef PD_APPLE_PMU_BUS_H
#define PD_APPLE_PMU_BUS_H

#include "PDApplePMU.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>

class PDPMUHardwareBus : public PDPMUBus {
public:
    PDPMUHardwareBus() : fRegisters(NULL) {}

    /* false when the bus has no power: reading it then would stop the Mac */
    bool map(void)
    {
        volatile UInt8 *power = mapRegion(kPDPMUPowerPhys, kPDPMUPowerSize);

        if (power == NULL || (*(volatile UInt32 *)(power + kPDPMUPowerOffset) & kPDPMUPowerOn) != kPDPMUPowerOn) {
            return false;
        }
        fRegisters = mapRegion(kPDPMUBusPhys, kPDPMUBusSize);
        return fRegisters != NULL;
    }
    uint32_t read32(uint32_t offset) override { return *(volatile UInt32 *)(fRegisters + offset); }
    void write32(uint32_t offset, uint32_t value) override
    {
        *(volatile UInt32 *)(fRegisters + offset) = value;
        __asm__ volatile ("dsb sy" ::: "memory");
    }
    /* never sleeps: the Mac is also turned off through it */
    void delayUS(uint32_t us) override { IODelay(us); }

private:
    volatile UInt8 *fRegisters;

    static volatile UInt8 *mapRegion(UInt64 phys, UInt32 size)
    {
        IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(phys, size, kIODirectionInOut);
        IOMemoryMap *map = md != NULL ? md->map(kIOMapInhibitCache) : NULL;     /* kept for good */

        OSSafeReleaseNULL(md);
        return map != NULL ? (volatile UInt8 *)map->getVirtualAddress() : NULL;
    }
};

#endif
