// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * PDAGXFirmware - starts the M4 GPU's own processor. iBoot has loaded its firmware and set
 * aside its page tables, which it fills in itself; this starts it, checks those, and goes through the RTKit greeting up to its two
 * application endpoints. It then waits for its settings, which are not sent yet, so nothing renders.
 * Runs in the kernel and over a model: tools/j713/test_agxfw.cpp.
 */
#ifndef PDAGXFIRMWARE_H
#define PDAGXFIRMWARE_H

#include "PDAGXDevice.h"

/* the memory the loader hands over and what was added since, by physical address. Aligned accesses only, never cached */
class AGXMemory
{
public:
    virtual uint64_t read64(uint64_t address) = 0;
    virtual void write64(uint64_t address, uint64_t value) = 0;
    /* everything written so far is visible to the GPU, and old translations are gone */
    virtual void publish(void) = 0;
    /* everything written so far comes before what is written next */
    virtual void barrier(void) = 0;
    /* a zeroed 16 KB page */
    virtual bool newPage(uint64_t *address) = 0;
    /* gives one back that neither the GPU nor its firmware can reach any more */
    virtual void freePage(uint64_t address) = 0;
    /* is the whole page at this address memory that read64() and write64() take */
    virtual bool reaches(uint64_t page) = 0;
};

class PDAGXFirmware
{
public:
    /* false, with the reason logged, when it did not come up. The handoff must be one that parse() accepted */
    bool start(AGXBus *bus, AGXMemory *memory, const AGXHandoff *handoff);
    /* answer what the firmware sent; call it regularly for as long as it runs */
    void poll(void);
    bool send(uint8_t endpoint, uint64_t message);
    bool running(void) const { return fStarted && !fDead; }

private:
    enum { kSystemEndpoints = 16 };
    struct Buffer { uint64_t address; uint32_t size; };

    AGXBus *fBus;
    AGXMemory *fMemory;
    const AGXHandoff *fHandoff;
    Buffer fBuffers[kSystemEndpoints];
    uint32_t fSystem, fApplications, fTables, fPages, fLogEntries, fLogText, fLines;
    bool fStarted, fDead, fMapDone, fIOPAck, fAPAck;

    void say(const char *format, ...) __attribute__((format(printf, 2, 3)));
    bool inside(uint32_t region, uint64_t address, uint64_t size) const;
    bool isTable(uint64_t address) const;
    bool walk(uint64_t table, uint32_t level);
    bool checkTables(const char *when);
    void describeMemory(void);
    void prepare(void);
    bool waitFor(const bool *flag, uint32_t ms);
    void takeBuffer(uint8_t endpoint, uint64_t message);
    void readText(uint64_t address, uint32_t size, char *text, uint32_t limit);
    void logLine(uint32_t index);
    void crashed(uint64_t message);
    void management(uint64_t message);
    void receive(uint8_t endpoint, uint64_t message);
};

#endif
