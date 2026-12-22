// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
#include "PDAGXSpace.h"

#include <stdarg.h>
#ifdef KERNEL
#include <IOKit/IOLib.h>
#else
#include <stdio.h>
#endif

#define kAddressBits        42
#define kLowMask            ((1ULL << kAddressBits) - 1)
#define kEntryAddress       0x3ffffffc000ULL
#define kEntryTable         3u
#define kEntryValid         1u

/* a page's entry: ARM's stage 1 format, and two bits the GPU gives its own meaning */
#define kMemoryNormal       (0ULL << 2)
#define kMemoryDevice       (1ULL << 2)
#define kMemoryShared       (2ULL << 2)
#define kForFirmware        (1ULL << 6)
#define kForContext         (2ULL << 6)
#define kAccessed           (1ULL << 10)
#define kPerContext         (1ULL << 11)
#define kWritable           (1ULL << 54)
#define kPresent            (1ULL << 55)

static const uint32_t kShift[3] = { 36, 25, 14 };

static uint64_t
attributes(PDAGXSpace::Kind kind)
{
    const uint64_t base = kPresent | kAccessed | kEntryTable;

    switch (kind) {
    case PDAGXSpace::kPrivate:          return base | kForFirmware | kMemoryNormal | kWritable;
    case PDAGXSpace::kShared:           return base | kForFirmware | kMemoryShared | kWritable;
    case PDAGXSpace::kSharedReadOnly:   return base | kForFirmware | kMemoryShared;
    case PDAGXSpace::kDevice:           return base | kForFirmware | kMemoryDevice | kWritable;
    case PDAGXSpace::kDeviceReadOnly:   return base | kForFirmware | kMemoryDevice;
    case PDAGXSpace::kGPU:              return base | kForContext | kPerContext | kMemoryShared | kWritable;
    case PDAGXSpace::kGPUReadOnly:      return base | kForContext | kPerContext | kMemoryShared;
    }
    return 0;
}

void
PDAGXSpace::say(const char *format, ...) const
{
    char text[192];
    va_list args;

    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    fBus->log(text);
}

bool
PDAGXSpace::open(AGXBus *bus, AGXMemory *memory, const AGXHandoff *handoff)
{
    *this = PDAGXSpace();
    fBus = bus;
    fMemory = memory;
    fHandoff = handoff;
    fRoots[kFirmware] = handoff->regions[AGXHandoff::kPageTables].base;
    if (!fMemory->newPage(&fRoots[kContext0]) || !fMemory->newPage(&fRoots[kContext1]) ||
        !fMemory->newPage(&fEmpty)) {
        say("no memory for the GPU's page tables");
        return false;
    }
    fTables = 3;
    return true;
}

/* the firmware's space is the top of the 64 bits, a context's the bottom */
bool
PDAGXSpace::valid(Space space, uint64_t address, uint64_t size) const
{
    uint64_t base = space == kFirmware ? ~kLowMask : 0;

    return (space <= kContext1 || program(space)) && size != 0 && ((address | size) & (kPage - 1)) == 0 && (address & ~kLowMask) == base &&
        size <= (1ULL << kAddressBits) - (address & kLowMask);
}

uint64_t
PDAGXSpace::entry(Space space, uint64_t address, bool make)
{
    uint64_t table = fRoots[space];

    if (table == 0) {       /* a program's first page */
        if (!make || !fMemory->newPage(&table)) {
            return 0;
        }
        fTables++;
        fRoots[space] = table;
    }
    for (uint32_t level = 0; level < 2; level++) {
        uint64_t at = table + ((address & kLowMask) >> kShift[level] & (kPage / 8 - 1)) * 8;
        uint64_t value = fMemory->read64(at);

        if (value == 0) {
            uint64_t fresh;

            if (!make || !fMemory->newPage(&fresh)) {
                return 0;
            }
            fTables++;
            fMemory->barrier();         /* the empty table before what points to it */
            fMemory->write64(at, fresh | kEntryTable);
            table = fresh;
            continue;
        }
        table = value & kEntryAddress;
        if ((value & kEntryTable) != kEntryTable || !fMemory->reaches(table)) {
            say("0x%llx: level %u entry 0x%llx is not ours to follow", (unsigned long long)address, level,
                (unsigned long long)value);
            return 0;
        }
    }
    return table + ((address & kLowMask) >> kShift[2] & (kPage / 8 - 1)) * 8;
}

uint64_t
PDAGXSpace::find(Space space, uint64_t address) const
{
    uint64_t at = const_cast<PDAGXSpace *>(this)->entry(space, address, false);

    return at != 0 ? fMemory->read64(at) : 0;
}

bool
PDAGXSpace::put(Space space, uint64_t address, uint64_t physical, Kind kind)
{
    uint64_t at = entry(space, address, true);

    if (at == 0) {
        say("no table for 0x%llx", (unsigned long long)address);
        return false;
    }
    if ((fMemory->read64(at) & kEntryValid) != 0) {
        say("0x%llx is already mapped", (unsigned long long)address);
        return false;
    }
    fMemory->write64(at, physical | attributes(kind));
    fPages++;
    return true;
}

bool
PDAGXSpace::map(Space space, uint64_t address, uint64_t physical, uint64_t size, Kind kind)
{
    bool ok = valid(space, address, size) && (physical & (kPage - 1)) == 0 && physical <= kLowMask &&
        size <= kLowMask + 1 - physical && (kind >= kGPU) == (space != kFirmware);

    if (!ok) {
        say("cannot map 0x%llx+0x%llx at 0x%llx", (unsigned long long)physical, (unsigned long long)size,
            (unsigned long long)address);
    }
    uint64_t done = 0;

    for (; ok && done < size; done += kPage) {
        ok = put(space, address + done, physical + done, kind);
    }
    fMemory->barrier();
    if (!ok && done > kPage) {
        unmap(space, address, done - kPage, false);
    }
    return ok;
}

bool
PDAGXSpace::back(Space space, uint64_t address, uint64_t size, Kind kind)
{
    if (!valid(space, address, size) || (kind >= kGPU) != (space != kFirmware) || kind == kDevice ||
        kind == kDeviceReadOnly) {
        say("cannot back 0x%llx+0x%llx", (unsigned long long)address, (unsigned long long)size);
        return false;
    }
    bool ok = true;

    for (uint64_t done = 0; ok && done < size; done += kPage) {
        uint64_t page;

        ok = fMemory->newPage(&page);
        if (!ok) {
            say("no memory to back 0x%llx", (unsigned long long)(address + done));
        } else {
            fMemory->barrier();
            if (!(ok = put(space, address + done, page, kind))) {
                fMemory->freePage(page);
            }
        }
        if (!ok && done != 0) {
            unmap(space, address, done, true);
        }
    }
    fMemory->barrier();
    return ok;
}

bool
PDAGXSpace::alias(Space space, uint64_t address, uint64_t firmware, uint64_t size, Kind kind)
{
    if (space == kFirmware || !valid(kFirmware, firmware, size)) {
        say("cannot show 0x%llx+0x%llx to a context", (unsigned long long)firmware, (unsigned long long)size);
        return false;
    }
    for (uint64_t done = 0; done < size; done += kPage) {
        uint64_t physical;

        if (!translate(kFirmware, firmware + done, &physical) ||
            !map(space, address + done, physical, kPage, kind)) {
            if (done != 0) {
                unmap(space, address, done, false);
            }
            return false;
        }
    }
    return true;
}

bool
PDAGXSpace::unmap(Space space, uint64_t address, uint64_t size, bool freeing)
{
    uint64_t pages[64];

    for (uint64_t done = 0; done < size || size == 0; done += kPage) {
        if (!valid(space, address, size) || (find(space, address + done) & kEntryValid) == 0) {
            say("cannot unmap 0x%llx+0x%llx", (unsigned long long)address, (unsigned long long)size);
            return false;
        }
    }
    for (uint64_t done = 0; done < size;) {
        uint32_t count = 0;

        for (; count < 64 && done < size; count++, done += kPage) {
            uint64_t at = entry(space, address + done, false);

            pages[count] = fMemory->read64(at) & kEntryAddress;
            fMemory->write64(at, 0);
            fPages--;
        }
        fMemory->publish();     /* the GPU forgets them before they go to anyone else */
        for (uint32_t i = 0; freeing && i < count; i++) {
            if (fMemory->reaches(pages[i])) {
                fMemory->freePage(pages[i]);
            }
        }
    }
    return true;
}

bool
PDAGXSpace::release(Space space)
{
    if (!program(space)) {
        return false;
    }
    uint64_t at = fHandoff->regions[AGXHandoff::kTTBs].base + (space - kContext0) * 16, root = fRoots[space];

    fMemory->write64(at, 0);
    fMemory->write64(at + 8, 0);
    fMemory->publish();
    fRoots[space] = 0;
    for (uint32_t i = 0; root != 0 && i < kPage / 8; i++) {
        uint64_t table = fMemory->read64(root + i * 8) & kEntryAddress;

        for (uint32_t j = 0; table != 0 && j < kPage / 8; j++) {
            uint64_t last = fMemory->read64(table + j * 8) & kEntryAddress;

            if (last != 0) {
                fMemory->freePage(last);
                fTables--;
            }
        }
        if (table != 0) {
            fMemory->freePage(table);
            fTables--;
        }
    }
    if (root != 0) {
        fMemory->freePage(root);
        fTables--;
    }
    return true;
}

bool
PDAGXSpace::translate(Space space, uint64_t address, uint64_t *physical) const
{
    uint64_t page = address & ~(uint64_t)(kPage - 1), value;

    if (!valid(space, page, kPage) || ((value = find(space, page)) & kEntryValid) == 0) {
        return false;
    }
    *physical = (value & kEntryAddress) | (address & (kPage - 1));
    return true;
}

bool
PDAGXSpace::write(Space space, uint64_t address, const void *data, uint32_t length)
{
    const uint8_t *from = (const uint8_t *)data;
    uint64_t physical = 0;

    for (uint32_t done = 0; done < length;) {
        uint64_t at = address + done;
        uint32_t skip = at & 7, count = 8 - skip < length - done ? 8 - skip : length - done;

        if ((done == 0 || (at & (kPage - 1)) == 0) &&
            (!translate(space, at, &physical) || !fMemory->reaches(physical & ~(uint64_t)(kPage - 1)))) {
            say("no memory of ours at 0x%llx", (unsigned long long)at);
            return false;
        }
        uint64_t value = count == 8 ? 0 : fMemory->read64(physical & ~7ULL);

        for (uint32_t i = 0; i < count; i++) {
            uint32_t shift = (skip + i) * 8;

            value = (value & ~(0xffULL << shift)) | (uint64_t)from[done + i] << shift;
        }
        fMemory->write64(physical & ~7ULL, value);
        physical += count;
        done += count;
    }
    fMemory->barrier();
    return true;
}

bool
PDAGXSpace::read(Space space, uint64_t address, void *data, uint32_t length) const
{
    uint8_t *to = (uint8_t *)data;
    uint64_t physical = 0;

    for (uint32_t done = 0; done < length;) {
        uint64_t at = address + done;
        uint32_t skip = at & 7, count = 8 - skip < length - done ? 8 - skip : length - done;

        if ((done == 0 || (at & (kPage - 1)) == 0) &&
            (!translate(space, at, &physical) || !fMemory->reaches(physical & ~(uint64_t)(kPage - 1)))) {
            return false;
        }
        uint64_t value = fMemory->read64(physical & ~7ULL);

        for (uint32_t i = 0; i < count; i++) {
            to[done + i] = (uint8_t)(value >> ((skip + i) * 8));
        }
        physical += count;
        done += count;
    }
    return true;
}

bool
PDAGXSpace::install(Space context)
{
    if ((context != kContext0 && context != kContext1 && !program(context)) || fRoots[context] == 0) {
        return false;
    }
    /* context 0 is the firmware's own view, so it has the firmware's space on top. The others have nothing there */
    uint64_t upper = context == kContext0 ? fRoots[kFirmware] : fEmpty;
    uint32_t number = context - kContext0;
    uint64_t at = fHandoff->regions[AGXHandoff::kTTBs].base + number * 16;
    uint64_t tag = (uint64_t)number << 48 | kEntryValid;

    /* off first: the GPU must never see one new half and one old */
    fMemory->write64(at, 0);
    fMemory->write64(at + 8, 0);
    fMemory->publish();
    fMemory->write64(at, fRoots[context] | tag);
    fMemory->write64(at + 8, upper | tag);
    fMemory->publish();
    return true;
}

bool
PDAGXSpace::check(void)
{
    /* far from anything the firmware uses */
    const uint64_t firmware = 0xfffffc2f00000000ULL, context = 0x7f00000000ULL, size = 0x100000;
    static const char text[] = "written by the CPU, across two of the GPU's pages";
    const uint64_t at = firmware + 5 * kPage - 21;
    char back1[sizeof(text)] = {};
    uint64_t a = 0, b = 0;

    if (!back(kFirmware, firmware, size, kShared) || !alias(kContext0, context, firmware, size, kGPU) ||
        !write(kFirmware, at, text, sizeof(text)) || !read(kContext0, context + (at - firmware), back1, sizeof(text))) {
        return false;
    }
    for (uint32_t i = 0; i < sizeof(text); i++) {
        if (back1[i] != text[i]) {
            say("the GPU's memory came back wrong at byte %u", i);
            return false;
        }
    }
    if (!translate(kFirmware, at, &a) || !translate(kContext0, context + (at - firmware), &b) || a != b) {
        say("the two views disagree: 0x%llx and 0x%llx", (unsigned long long)a, (unsigned long long)b);
        return false;
    }
    fMemory->publish();
    say("GPU memory: %u tables added, %u pages mapped, both views agree", fTables, fPages);
    return true;
}
