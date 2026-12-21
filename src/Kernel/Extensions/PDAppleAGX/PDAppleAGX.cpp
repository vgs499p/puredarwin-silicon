// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * PDAppleAGX - the GPU of the M4 MacBook Air (j713, t8132), first step: with pdgpu=1, check what
 * the boot loader hands over, power the GPU on and identify it. Its firmware is not started and
 * nothing renders. The loader puts its device tree in /chosen as pd-fdt.
 */
#include "PDAGXDevice.h"

#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

#define LOG(fmt, ...) IOLog("PDAppleAGX: " fmt "\n", ##__VA_ARGS__)

/* Only the pages that are used: most of the GPU's 64 MB window faults when read. */
static const struct { AGXBus::Region region; UInt32 offset; UInt64 phys; } kWindows[] = {
    { AGXBus::kPMGR, 0, 0x380700000ULL },
    { AGXBus::kASC, 0, 0x302600000ULL },
    { AGXBus::kSGX, 0xd04000, 0x300d04000ULL },
    { AGXBus::kSGX, 0xe00000, 0x300e00000ULL },
};
#define kWindowCount    (sizeof(kWindows) / sizeof(kWindows[0]))
#define kWindowSize     0x4000

class PDKernelAGXBus : public AGXBus
{
public:
    IOMemoryMap *maps[kWindowCount];

    bool map(void)
    {
        for (UInt32 i = 0; i < kWindowCount; i++) {
            IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(kWindows[i].phys, kWindowSize,
                kIODirectionInOut);

            maps[i] = md != NULL ? md->map(kIOMapInhibitCache) : NULL;
            OSSafeReleaseNULL(md);
            if (maps[i] == NULL) {
                LOG("cannot map 0x%llx", kWindows[i].phys);
                return false;
            }
        }
        return true;
    }
    volatile UInt32 *address(Region region, uint32_t offset)
    {
        for (UInt32 i = 0; i < kWindowCount; i++) {
            if (kWindows[i].region == region && offset >= kWindows[i].offset &&
                offset - kWindows[i].offset < kWindowSize) {
                return (volatile UInt32 *)(maps[i]->getVirtualAddress() + (offset - kWindows[i].offset));
            }
        }
        panic("PDAppleAGX: register %d+0x%x is not mapped", region, offset);
    }
    uint32_t read32(Region region, uint32_t offset) override
    {
        uint32_t value = *address(region, offset);

        __asm__ volatile("dsb sy" ::: "memory");
        return value;
    }
    void write32(Region region, uint32_t offset, uint32_t value) override
    {
        __asm__ volatile("dsb sy" ::: "memory");
        *address(region, offset) = value;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    void delayUS(uint32_t us) override { IODelay(us); }
    void log(const char *text) override { LOG("%s", text); }
};

class PDAppleAGX : public IOService
{
    OSDeclareDefaultStructors(PDAppleAGX);

public:
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;

private:
    PDKernelAGXBus fBus;
    PDAGXDevice fDevice;
    AGXHandoff fHandoff;
    AGXIdentity fIdentity;

    static void threadMain(void *arg, wait_result_t);
    void run(void);
    bool readHandoff(void);
};

#define super IOService
OSDefineMetaClassAndStructors(PDAppleAGX, IOService);

bool
PDAppleAGX::readHandoff(void)
{
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *blob = chosen != NULL ? OSDynamicCast(OSData, chosen->getProperty("pd-fdt")) : NULL;
    PDFDT tree;
    bool ok = false;

    if (blob == NULL) {
        LOG("the boot loader passed no device tree; it needs a newer BOOTAA64.EFI");
    } else if (!tree.open(blob->getBytesNoCopy(), blob->getLength())) {
        LOG("the boot loader's device tree is damaged (%u bytes)", blob->getLength());
    } else {
        ok = fDevice.parse(tree, &fHandoff);
    }
    OSSafeReleaseNULL(chosen);
    return ok;
}

void
PDAppleAGX::run(void)
{
    /* mapping device memory before the platform expert is up deadlocks with it */
    OSDictionary *match = serviceMatching("IOPlatformExpert");
    IOService *platform = match != NULL ? waitForMatchingService(match, 30ULL * NSEC_PER_SEC) : NULL;

    OSSafeReleaseNULL(match);
    if (platform == NULL) {
        LOG("the platform expert never came up");
        return;
    }
    platform->release();
    fDevice.init(&fBus);

    bool handoff = readHandoff();

    if (!fBus.map() || !fDevice.identify(&fIdentity)) {
        return;
    }
    setProperty("gpu-id", fIdentity.version, 32);
    setProperty("gpu-core-mask", fIdentity.coreMask, 32);
    LOG("identified; %s", handoff ? "the handoff is complete, its firmware is not started yet" :
        "without a complete handoff its firmware cannot be started");
}

void
PDAppleAGX::threadMain(void *arg, wait_result_t)
{
    PDAppleAGX *self = (PDAppleAGX *)arg;

    self->run();
    self->release();
    thread_terminate(current_thread());
}

bool
PDAppleAGX::start(IOService *provider)
{
    UInt32 enable = 0;
    thread_t thread;

    if (!super::start(provider)) {
        return false;
    }
    if (!PE_parse_boot_argn("pdgpu", &enable, sizeof(enable)) || enable == 0) {
        LOG("present; boot with pdgpu=1 to identify the GPU");
        return false;
    }
    retain();       /* for the thread */
    if (kernel_thread_start(&PDAppleAGX::threadMain, this, &thread) != KERN_SUCCESS) {
        release();
        return false;
    }
    thread_deallocate(thread);
    return true;
}
