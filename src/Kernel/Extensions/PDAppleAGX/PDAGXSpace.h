// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * PDAGXSpace - the M4 GPU's address spaces: the firmware's own, whose tables iBoot built and which is
 * only ever added to, and up to 64 contexts below it. Contexts 0 to 3 are the firmware's, the rest are
 * for programs, one each. 16 KB pages, 42 bits, three levels of tables.
 * Runs in the kernel and over a model: tools/j713/test_agxspace.cpp.
 */
#ifndef PDAGXSPACE_H
#define PDAGXSPACE_H

#include "PDAGXFirmware.h"

class PDAGXSpace
{
public:
    enum Space { kFirmware, kContext0, kContext1, kProgram0 = 5, kSpaces = 65 };
    enum Kind {
        kPrivate,           /* the firmware's, cached */
        kShared,            /* the CPU's and the firmware's */
        kSharedReadOnly,    /* the CPU's, the firmware only reads it */
        kDevice,            /* registers */
        kDeviceReadOnly,
        kGPU,               /* a context's */
        kGPUReadOnly        /* a context's, may hold programs */
    };
    static const uint32_t kPage = 0x4000;

    bool open(AGXBus *bus, AGXMemory *memory, const AGXHandoff *handoff);
    /*
     * All of these want whole pages, and refuse one that is already mapped. When one fails, nothing
     * of the range stays mapped.
     */
    bool map(Space space, uint64_t address, uint64_t physical, uint64_t size, Kind kind);
    /* with new, zeroed memory */
    bool back(Space space, uint64_t address, uint64_t size, Kind kind);
    /* pages of the firmware's space, seen from a context too */
    bool alias(Space space, uint64_t address, uint64_t firmware, uint64_t size, Kind kind);

    /*
     * Takes a range away again, and with freeing also the pages back() put there. All of it must be
     * mapped, or nothing changes. Whoever used it must be done with it.
     */
    bool unmap(Space space, uint64_t address, uint64_t size, bool freeing);
    /* a program's context, with nothing left in it that needs freeing */
    bool release(Space program);

    bool translate(Space space, uint64_t address, uint64_t *physical) const;
    /* any alignment and length, but all of it mapped to memory from back() */
    bool write(Space space, uint64_t address, const void *data, uint32_t length);
    bool read(Space space, uint64_t address, void *data, uint32_t length) const;

    /* let the GPU use a context */
    bool install(Space context);
    /* maps 1 MB where nothing else is and reads it back through both views */
    bool check(void);
    uint32_t tables(void) const { return fTables; }
    uint32_t pages(void) const { return fPages; }

private:
    AGXBus *fBus;
    AGXMemory *fMemory;
    const AGXHandoff *fHandoff;
    uint64_t fRoots[kSpaces], fEmpty;
    uint32_t fTables, fPages;

    void say(const char *format, ...) const __attribute__((format(printf, 2, 3)));
    static bool program(Space space) { return space >= kProgram0 && space < kSpaces; }
    bool valid(Space space, uint64_t address, uint64_t size) const;
    /* where the entry for a page is; makes the tables on the way when asked to. 0 when there is none */
    uint64_t entry(Space space, uint64_t address, bool make);
    uint64_t find(Space space, uint64_t address) const;
    bool put(Space space, uint64_t address, uint64_t physical, Kind kind);
};

#endif
