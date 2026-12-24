// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
#include "PDAGXFirmware.h"

#include <stdarg.h>
#ifdef KERNEL
#include <IOKit/IOLib.h>
#else
#include <stdio.h>
#endif

/* the GPU's processor and its mailbox */
#define kASCControl         0x44
#define kASCRun             (1u << 4)
#define kMboxOutControl     0x8110
#define kMboxInControl      0x8114
#define kMboxOut0           0x8800
#define kMboxOut1           0x8808
#define kMboxIn0            0x8830
#define kMboxIn1            0x8838
#define kMboxFull           (1u << 16)
#define kMboxEmpty          (1u << 17)

/* the GPU proper */
#define kSKSMGate           0xd06030
#define kSKSMGateStart      6u
#define kPowerEnable0       0x1000104
#define kPowerEnable1       0x1000108

/* RTKit */
enum { kEPMgmt = 0, kEPCrashlog = 1, kEPSyslog = 2, kEPDebug = 3, kEPIOReport = 4, kEPSystem7 = 7, kEPOSLog = 8 };
enum { kHello = 1, kHelloReply = 2, kStartEP = 5, kIOPPowerAck = 7, kEPMap = 8, kSetAPPower = 0xb };
enum { kEPFirmware = 0x20, kEPDoorbell = 0x21 };
#define kType(m)            (((m) >> 52) & 0xff)
#define kMessage(type)      ((uint64_t)(type) << 52)
#define kPowerOn            0x20u
#define kMinVersion         11u
#define kMaxVersion         12u

/* page tables: 16 KB pages, three levels, 64 entries in the first and 2048 in the others */
#define kPage               0x4000u
#define kEntryAddress       0x3ffffffc000ULL
#define kEntryTable         3u
#define kEntryValid         1u
#define kContexts           64u

/* the shared page both sides use as a lock over the page tables */
#define kHandoffMagic       0x4b1d000000000002ULL
#define kHandoffContext     0x18
#define kHandoffFlush       0x640

#define kMaxLines           40u

void
PDAGXFirmware::say(const char *format, ...)
{
    char text[192];
    va_list args;

    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    fBus->log(text);
}

bool
PDAGXFirmware::inside(uint32_t region, uint64_t address, uint64_t size) const
{
    uint64_t base = fHandoff->regions[region].base, length = fHandoff->regions[region].size;

    return address >= base && address - base < length && size <= length - (address - base);
}

/* ---- memory ------------------------------------------------------------ */

bool
PDAGXFirmware::isTable(uint64_t address) const
{
    return (address & (kPage - 1)) == 0 &&
        (inside(AGXHandoff::kPageTables, address, kPage) || inside(AGXHandoff::kL2, address, kPage));
}

bool
PDAGXFirmware::walk(uint64_t table, uint32_t level)
{
    uint32_t count = level == 0 ? kContexts : kPage / 8;

    /* many more tables than the regions hold means they point at each other */
    if (++fTables > 4 * (fHandoff->regions[AGXHandoff::kPageTables].size + fHandoff->regions[AGXHandoff::kL2].size) / kPage) {
        say("the firmware's page tables loop");
        return false;
    }
    for (uint32_t i = 0; i < count; i++) {
        uint64_t entry = fMemory->read64(table + i * 8);

        if (level == 2) {
            fPages += entry & kEntryValid;
            continue;
        }
        if (entry == 0) {
            continue;
        }
        if ((entry & kEntryTable) != kEntryTable) {
            say("level %u page table entry %u is 0x%llx", level, i, (unsigned long long)entry);
            return false;
        }
        /* some lead to tables outside the shared regions; those are the firmware's own business */
        if (isTable(entry & kEntryAddress) && !walk(entry & kEntryAddress, level + 1)) {
            return false;
        }
    }
    return true;
}

/* the M4's are empty until the firmware runs: it connects its own tables as it starts */
bool
PDAGXFirmware::checkTables(const char *when)
{
    uint64_t root = fHandoff->regions[AGXHandoff::kPageTables].base;

    fTables = fPages = 0;
    if (!walk(root, 0)) {
        return false;
    }
    say("the firmware's page tables %s: %u tables, %u pages", when, fTables, fPages);
    for (uint32_t i = 0, shown = 0; i < kContexts && shown < 8; i++) {
        uint64_t entry = fMemory->read64(root + i * 8);

        if (entry != 0) {
            say("page table root entry %u: 0x%llx", i, (unsigned long long)entry);
            shown++;
        }
    }
    return true;
}

/* what the boot stages left, for when the start fails */
void
PDAGXFirmware::describeMemory(void)
{
    static const struct { uint32_t region; const char *name; } kinds[] = {
        { AGXHandoff::kTTBs, "contexts" }, { AGXHandoff::kL2, "l2" }, { AGXHandoff::kMailbox, "handoff" },
        { AGXHandoff::kFirmware, "firmware" },
    };

    for (uint32_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        uint64_t base = fHandoff->regions[kinds[i].region].base, size = fHandoff->regions[kinds[i].region].size;
        uint32_t used = 0;

        for (uint64_t at = 0; at < size; at += 64) {
            used += fMemory->read64(base + at) != 0;
        }
        say("found %s: %016llx %016llx %016llx %016llx, %u of %u samples set", kinds[i].name,
            (unsigned long long)fMemory->read64(base), (unsigned long long)fMemory->read64(base + 8),
            (unsigned long long)fMemory->read64(base + 16), (unsigned long long)fMemory->read64(base + 24), used,
            (uint32_t)(size / 64));
    }
}

void
PDAGXFirmware::prepare(void)
{
    uint64_t handoff = fHandoff->regions[AGXHandoff::kMailbox].base;
    uint64_t contexts = fHandoff->regions[AGXHandoff::kTTBs].base;

    fBus->write32(AGXBus::kSGX, kPowerEnable0, fBus->read32(AGXBus::kSGX, kPowerEnable0) | 1);
    fBus->write32(AGXBus::kSGX, kPowerEnable1, fBus->read32(AGXBus::kSGX, kPowerEnable1) | 1);
    fBus->write32(AGXBus::kSGX, kSKSMGate, kSKSMGateStart);

    fMemory->write64(handoff, kHandoffMagic);
    fMemory->write64(handoff + kHandoffContext,
        (fMemory->read64(handoff + kHandoffContext) & ~0xffffffffULL) | 0xffffffffULL);
    fMemory->write64(handoff + kHandoffFlush, 0);
    /* no program has GPU memory yet */
    for (uint32_t i = 0; i < kContexts * 2; i++) {
        fMemory->write64(contexts + i * 8, 0);
    }
    fMemory->publish();
}

/* ---- RTKit ------------------------------------------------------------- */

bool
PDAGXFirmware::send(uint8_t endpoint, uint64_t message)
{
    for (int i = 0; fBus->read32(AGXBus::kASC, kMboxOutControl) & kMboxFull; i++) {
        if (i > 1000) {
            say("the firmware does not read its mailbox");
            fDead = true;
            return false;
        }
        fBus->delayUS(1000);
    }
    fBus->write64(AGXBus::kASC, kMboxOut0, message);
    fBus->write64(AGXBus::kASC, kMboxOut1, endpoint);
    return true;
}

void
PDAGXFirmware::poll(void)
{
    for (int i = 0; i < 64 && !fDead && !(fBus->read32(AGXBus::kASC, kMboxInControl) & kMboxEmpty); i++) {
        uint64_t message = fBus->read64(AGXBus::kASC, kMboxIn0);
        uint8_t endpoint = (uint8_t)fBus->read64(AGXBus::kASC, kMboxIn1);

        receive(endpoint, message);
    }
}

bool
PDAGXFirmware::waitFor(const bool *flag, uint32_t ms)
{
    for (uint32_t i = 0; i < ms && !*flag && !fDead; i++) {
        poll();
        if (!*flag) {
            fBus->delayUS(1000);
        }
    }
    return *flag && !fDead;
}

/* the GPU's firmware brings its own buffers, inside its own memory, and wants no answer */
void
PDAGXFirmware::takeBuffer(uint8_t endpoint, uint64_t message)
{
    uint64_t address;
    uint32_t size;

    if (endpoint == kEPOSLog) {
        size = (uint32_t)((message >> 36) & 0xfffff);
        address = (message & 0xfffffffffULL) << 12;
    } else {
        size = (uint32_t)((message >> 44) & 0xff) << 12;
        address = message & ((1ULL << 44) - 1);
    }
    if (size == 0 || (address & 7) != 0 || !inside(AGXHandoff::kFirmware, address, size)) {
        say("endpoint %u: buffer 0x%llx+0x%x is not in the firmware's memory", endpoint, (unsigned long long)address,
            size);
        return;
    }
    fBuffers[endpoint].address = address;
    fBuffers[endpoint].size = size;
}

void
PDAGXFirmware::readText(uint64_t address, uint32_t size, char *text, uint32_t limit)
{
    uint32_t n = 0;

    for (; n < size && n < limit - 1; n++) {
        uint64_t at = address + n;
        char c = (char)(fMemory->read64(at & ~7ULL) >> ((at & 7) * 8));

        if (c == 0 || c == '\n') {
            break;
        }
        text[n] = c >= ' ' && c <= '~' ? c : '?';
    }
    text[n] = 0;
}

/* an entry: 8 bytes of header, 24 of context name, then the text */
void
PDAGXFirmware::logLine(uint32_t index)
{
    const Buffer &b = fBuffers[kEPSyslog];
    uint64_t entry = 32 + (uint64_t)fLogText;
    char context[25], text[128];

    if (index >= fLogEntries || b.size == 0 || (index + 1) * entry > b.size || fLines >= kMaxLines) {
        return;
    }
    fLines++;
    readText(b.address + index * entry + 8, 24, context, sizeof(context));
    readText(b.address + index * entry + 32, fLogText, text, sizeof(text));
    say("firmware: %s: %s", context, text);
}

void
PDAGXFirmware::crashed(uint64_t message)
{
    const Buffer &b = fBuffers[kEPCrashlog];

    say("the GPU firmware crashed (0x%llx)", (unsigned long long)message);
    for (uint32_t at = 0; at < 0x80 && at + 32 <= b.size; at += 32) {
        say("crash log +0x%02x: %016llx %016llx %016llx %016llx", at,
            (unsigned long long)fMemory->read64(b.address + at), (unsigned long long)fMemory->read64(b.address + at + 8),
            (unsigned long long)fMemory->read64(b.address + at + 16),
            (unsigned long long)fMemory->read64(b.address + at + 24));
    }
    fDead = true;
}

void
PDAGXFirmware::management(uint64_t message)
{
    switch (kType(message)) {
    case kHello: {
        uint32_t low = message & 0xffff, high = (message >> 16) & 0xffff;
        uint32_t want = high < kMaxVersion ? high : kMaxVersion;

        if (low > kMaxVersion || high < kMinVersion) {
            say("unsupported RTKit versions %u-%u", low, high);
            fDead = true;
            return;
        }
        say("the GPU firmware says hello, RTKit version %u", want);
        send(kEPMgmt, kMessage(kHelloReply) | want | (want << 16));
        break;
    }
    case kEPMap: {
        uint32_t bitmap = (uint32_t)message, base = (message >> 32) & 7;
        bool last = (message >> 51) & 1;

        send(kEPMgmt, kMessage(kEPMap) | ((uint64_t)base << 32) | (last ? 1ULL << 51 : 1));
        if (base == 0) {
            fSystem = bitmap;
        } else if (base == 1) {
            fApplications = bitmap;
        }
        if (last) {
            static const uint8_t system[] = { kEPCrashlog, kEPSyslog, kEPDebug, kEPIOReport, kEPSystem7, kEPOSLog };

            for (uint32_t i = 0; i < sizeof(system); i++) {
                if (fSystem & (1u << system[i])) {
                    send(kEPMgmt, kMessage(kStartEP) | ((uint64_t)system[i] << 32) | 2);
                }
            }
            fMapDone = true;
        }
        break;
    }
    case kIOPPowerAck:
        fIOPAck = true;
        break;
    case kSetAPPower:
        fAPAck = (message & 0xff) == kPowerOn;
        break;
    default:
        say("unknown management message 0x%llx", (unsigned long long)message);
    }
}

void
PDAGXFirmware::receive(uint8_t endpoint, uint64_t message)
{
    uint32_t type = (uint32_t)kType(message);

    switch (endpoint) {
    case kEPMgmt:
        management(message);
        break;
    case kEPCrashlog:
        if (type == 1 && fBuffers[kEPCrashlog].size == 0) {
            takeBuffer(endpoint, message);
        } else {
            crashed(message);
        }
        break;
    case kEPSyslog:
        if (type == 1) {
            takeBuffer(endpoint, message);
        } else if (type == 8) {
            fLogEntries = message & 0xff;
            fLogText = (message >> 24) & 0xff;
        } else if (type == 5) {
            logLine(message & 0xff);
            send(endpoint, message);    /* it waits for this */
        }
        break;
    case kEPIOReport:
    case kEPSystem7:
        if (type == 1) {
            takeBuffer(endpoint, message);
        } else if (type == 8 || type == 0xc) {
            send(endpoint, message);
        }
        break;
    case kEPOSLog:
        if ((message >> 56) == 1) {
            takeBuffer(endpoint, message);
        } else if ((message >> 56) == 2) {
            send(endpoint, message);
        }
        break;
    default:
        if (fLines < kMaxLines) {
            fLines++;
            say("endpoint 0x%x says 0x%llx", endpoint, (unsigned long long)message);
        }
    }
}

bool
PDAGXFirmware::start(AGXBus *bus, AGXMemory *memory, const AGXHandoff *handoff)
{
    *this = PDAGXFirmware();
    fBus = bus;
    fMemory = memory;
    fHandoff = handoff;

    if (handoff->compat[0] != 26 || handoff->compat[1] != 6 || handoff->compat[2] != 2) {
        say("not starting a firmware whose interface is not known");
        return false;
    }
    if (handoff->regions[AGXHandoff::kMailbox].size < kPage || handoff->regions[AGXHandoff::kTTBs].size < kPage) {
        say("the shared memory is too small");
        return false;
    }
    uint32_t control = fBus->read32(AGXBus::kASC, kASCControl);

    if ((control & kASCRun) != 0) {
        say("the GPU's processor already runs (0x%x); not starting it twice", control);
        return false;
    }
    if (!checkTables("before the start")) {
        return false;
    }
    describeMemory();
    prepare();
    say("starting the GPU's processor");
    fBus->write32(AGXBus::kASC, kASCControl, control | kASCRun);
    if (!waitFor(&fMapDone, 5000) || !waitFor(&fIOPAck, 2000)) {
        say("the GPU firmware did not start (endpoint map %d, power ack %d, control 0x%x, status 0x%x)", fMapDone,
            fIOPAck, fBus->read32(AGXBus::kASC, kASCControl), fBus->read32(AGXBus::kASC, 0x48));
        checkTables("after it failed");
        describeMemory();
        return false;
    }
    send(kEPMgmt, kMessage(kSetAPPower) | kPowerOn);
    if (!waitFor(&fAPAck, 2000)) {
        say("the GPU firmware did not take the power state");
        return false;
    }
    if ((fApplications & 3) != 3) {
        say("the firmware lacks its GPU endpoints (0x%x)", fApplications);
        return false;
    }
    send(kEPMgmt, kMessage(kStartEP) | ((uint64_t)kEPFirmware << 32) | 2);
    send(kEPMgmt, kMessage(kStartEP) | ((uint64_t)kEPDoorbell << 32) | 2);
    /* a firmware that dislikes something so far says so at once */
    for (int i = 0; i < 200 && !fDead; i++) {
        poll();
        fBus->delayUS(1000);
    }
    /* the rest of the driver adds to these, so they must make sense */
    fStarted = !fDead && checkTables("now that it runs");
    if (fStarted) {
        say("the GPU firmware is running (endpoints 0x%x, 0x%x) and waits for its settings", fSystem, fApplications);
    }
    return fStarted;
}
