// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * PDAGXDevice - what the boot loader says about the M4's GPU (G16G, t8132), and what the GPU says
 * about itself. PDAGXFirmware starts its firmware. Runs in the kernel over PDAppleAGX's bus, and on
 * the build machine over a model: tools/j713/test_agx.cpp.
 */
#ifndef PDAGXDEVICE_H
#define PDAGXDEVICE_H

#include "PDFDT.h"

class AGXBus
{
public:
    enum Region { kPMGR, kASC, kSGX };

    virtual uint32_t read32(Region region, uint32_t offset) = 0;
    virtual void write32(Region region, uint32_t offset, uint32_t value) = 0;
    virtual uint64_t read64(Region region, uint32_t offset) = 0;
    virtual void write64(Region region, uint32_t offset, uint64_t value) = 0;
    virtual void delayUS(uint32_t us) = 0;
    virtual void log(const char *text) = 0;
};

/* The register pages the kernel maps, and so all that anything here may touch: most of the GPU's 64 MB
 * window faults when read. The tests hold every access to this list. */
#define kAGXWindowSize      0x4000u
static const struct { AGXBus::Region region; uint32_t offset; uint64_t phys; } kAGXWindows[] = {
    { AGXBus::kPMGR, 0, 0x380700000ULL },
    { AGXBus::kASC, 0, 0x302600000ULL },
    { AGXBus::kASC, 0x8000, 0x302608000ULL },
    { AGXBus::kSGX, 0xd04000, 0x300d04000ULL },
    { AGXBus::kSGX, 0xd60000, 0x300d60000ULL },     /* what we asked of the firmware */
    { AGXBus::kSGX, 0xd64000, 0x300d64000ULL },     /* what it has read and done */
    { AGXBus::kSGX, 0xe00000, 0x300e00000ULL },
    { AGXBus::kSGX, 0x1000000, 0x301000000ULL },
};
#define kAGXWindowCount     (sizeof(kAGXWindows) / sizeof(kAGXWindows[0]))

static inline bool
AGXWindowHas(AGXBus::Region region, uint32_t offset, uint32_t length)
{
    for (uint32_t i = 0; i < kAGXWindowCount; i++) {
        if (kAGXWindows[i].region == region && offset >= kAGXWindows[i].offset &&
            offset - kAGXWindows[i].offset <= kAGXWindowSize - length) {
            return true;
        }
    }
    return false;
}

/* m1n1's handoff: memory the GPU's firmware already lives in, and the chip's own calibration */
struct AGXHandoff {
    enum { kTTBs, kPageTables, kL2, kMailbox, kFirmware, kRegions };
    enum { kMaxStates = 16 };

    struct { uint64_t base, size; } regions[kRegions];
    uint32_t compat[3];
    char build[48];
    struct State {
        uint64_t hz, alternateHz;
        uint32_t coreUV, sramUV;
        uint32_t index[2];          /* what the firmware calls it, for each clock */
    } states[kMaxStates];
    uint32_t stateCount;
    uint32_t memoryChannels;        /* a bit each; 0 when the loader does not say */
};

struct AGXIdentity {
    uint32_t version, counts1, counts2, clusters, coreMask;
};

class PDAGXDevice
{
public:
    void init(AGXBus *bus) { fBus = bus; }
    /* false, with the reason logged, unless all of it is there and makes sense */
    bool parse(const PDFDT &tree, AGXHandoff *handoff);
    /* powers the GPU and reads who it is. Touches GPU registers only once its power is confirmed on */
    bool identify(AGXIdentity *identity);

private:
    AGXBus *fBus;

    void say(const char *format, ...) __attribute__((format(printf, 2, 3)));
    bool parseRegions(const PDFDT &tree, uint32_t gpu, AGXHandoff *handoff);
    bool parseStates(const PDFDT &tree, uint32_t gpu, AGXHandoff *handoff);
    bool powerOn(void);
};

#endif
