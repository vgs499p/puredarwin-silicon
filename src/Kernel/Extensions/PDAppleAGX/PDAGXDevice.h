// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * PDAGXDevice - what the boot loader says about the M4's GPU (G16G, t8132), and what the GPU says
 * about itself. Its firmware is not started here. Runs in the kernel over PDAppleAGX's bus, and on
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
    virtual void delayUS(uint32_t us) = 0;
    virtual void log(const char *text) = 0;
};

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
    } states[kMaxStates];
    uint32_t stateCount;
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
