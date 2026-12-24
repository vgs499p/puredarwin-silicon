// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * Register layout and ordering follow Linux's drivers/nvme/host/apple.c, drivers/soc/apple/
 * {rtkit,sart}.c and drivers/pmdomain/apple/pmgr-pwrstate.c as Gravity Linux runs them on t8132.
 */
#include "PDAppleANS.h"

#include <stdarg.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#include <string.h>
#else
#include <stdio.h>
#include <string.h>
#endif

/* PMGR words: target state [3:0], actual [7:4], write-1-to-clear flags [9:8] */
#define kPSANS              0x538
#define kPSAPCIE            0x540
#define kPSAPCIESys         0x548
#define kPSFlags            0x300u
#define kPSActive           0xfu
#define kPSActual(v)        (((v) >> 4) & 0xf)
#define kPSDisable          (1u << 10)
#define kPSReset            (1u << 31)

/* coprocessor */
#define kCPUControl         0x44
#define kCPURun             (1u << 4)
#define kMboxOutControl     0x8110
#define kMboxInControl      0x8114
#define kMboxOut0           0x8800
#define kMboxOut1           0x8808
#define kMboxIn0            0x8830
#define kMboxIn1            0x8838
#define kMboxFull           (1u << 16)
#define kMboxEmpty          (1u << 17)

/* RTKit */
enum { kEPMgmt = 0, kEPCrashlog = 1, kEPSyslog = 2, kEPDebug = 3, kEPIOReport = 4, kEPSystem7 = 7, kEPOSLog = 8 };
enum { kHello = 1, kHelloReply = 2, kStartEP = 5, kSetIOPPower = 6, kIOPPowerAck = 7, kEPMap = 8, kSetAPPower = 0xb };
#define kPowerOn            0x20u
#define kPowerInit          0x220u
#define kMinVersion         11u
#define kMaxVersion         12u
#define kType(m)            (((m) >> 52) & 0xff)

/* NVMe, standard */
#define kCAP                0x00
#define kCC                 0x14
#define kCCEnable           1u
#define kCCEntrySizes       ((6u << 16) | (4u << 20))
#define kCSTS               0x1c
#define kCSTSReady          1u
#define kCSTSFatal          2u
#define kCCStop             (1u << 14)      /* a normal shutdown */
#define kCSTSStop           (3u << 2)
#define kCSTSStopped        (2u << 2)
#define kAQA                0x24
#define kASQ                0x28
#define kACQ                0x30
/* NVMe, Apple's */
#define kAdminCQDoorbell    0x1004
#define kIOCQDoorbell       0x100c
#define kIOQCommands        0x1200
#define kIOQCompletions     0x1208
#define kIOQSize            0x1210
#define kBootStatus         0x1300
#define kBootStatusOK       0xde71ce55u
#define kLinearSQControl    0x24908
#define kLinearASQDoorbell  0x2490c
#define kLinearIOSQDoorbell 0x24910
#define kNVMMUCount         0x28100
#define kNVMMUAdminBase     0x28108
#define kNVMMUIOBase        0x28110
#define kNVMMUInvalidate    0x28118
#define kNVMMUStatus        0x28120

#define kSlots              64u
#define kAdminDepth         2u
#define kPage               4096u
#define kTCBSize            128u
#define kTCBFromDevice      1u
#define kTCBToDevice        2u

enum { kCreateSQ = 0x01, kCreateCQ = 0x05, kIdentify = 0x06, kSetFeatures = 0x09, kFlush = 0x00, kWrite = 0x01, kRead = 0x02 };

template <typename T> static inline void
put(const ANSMemory &memory, uint32_t offset, T value)
{
    *(volatile T *)(memory.va + offset) = value;
}

template <typename T> static inline T
get(const ANSMemory &memory, uint32_t offset)
{
    return *(volatile T *)(memory.va + offset);
}

void
PDAppleANS::say(const char *format, ...)
{
    char text[160];
    va_list args;

    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    fBus->log(text);
}

/* ---- power, idle gating, DMA firewall ---------------------------------- */

bool
PDAppleANS::powerOn(uint32_t offset, const char *name)
{
    uint32_t before = fBus->read32(ANSBus::kPMGR, offset);

    if ((before & kPSActive) != kPSActive || (before & (kPSDisable | kPSReset)) != 0) {
        fBus->write32(ANSBus::kPMGR, offset, (before & ~(kPSFlags | kPSDisable | kPSReset)) | kPSActive);
    }
    for (int i = 0; i < 1000 && kPSActual(fBus->read32(ANSBus::kPMGR, offset)) != kPSActive; i++) {
        fBus->delayUS(10);
    }
    uint32_t after = fBus->read32(ANSBus::kPMGR, offset);
    say("power %s 0x%08x -> 0x%08x", name, before, after);
    return kPSActual(after) == kPSActive;
}

/*
 * Bit 0 lets the ANS power-gate itself. Set while the ANS CPU is stopped, it makes the CPU start
 * hang the machine; set while it runs, polling the mailbox could touch a gated block. It costs
 * some battery, but it stays off.
 */
void
PDAppleANS::forbidIdleGating(void)
{
    fBus->write32(ANSBus::kIdle, 0, fBus->read32(ANSBus::kIdle, 0) & ~1u);
    fBus->read32(ANSBus::kIdle, 0);
}

/* entries the boot firmware set are never touched */
void
PDAppleANS::readSART(void)
{
    for (uint32_t i = 0; i < 16; i++) {
        if ((fBus->read32(ANSBus::kSART, 4 * i) & 0xff) != 0) {
            fSARTProtected |= 1u << i;
        }
    }
}

bool
PDAppleANS::allowSART(uint64_t phys, uint32_t size)
{
    for (uint32_t i = 0; i < 16; i++) {
        if ((fSARTProtected | fSARTUsed) & (1u << i)) {
            continue;
        }
        fSARTUsed |= 1u << i;
        fBus->write32(ANSBus::kSART, 0x40 + 4 * i, (uint32_t)(phys >> 12));
        fBus->write32(ANSBus::kSART, 0x80 + 4 * i, size >> 12);
        fBus->write32(ANSBus::kSART, 4 * i, 0xff);
        return true;
    }
    say("no free DMA firewall entry (firmware holds 0x%x)", fSARTProtected);
    return false;
}

/* ---- RTKit ------------------------------------------------------------- */

bool
PDAppleANS::send(uint8_t endpoint, uint64_t message)
{
    for (int i = 0; fBus->read32(ANSBus::kCoproc, kMboxOutControl) & kMboxFull; i++) {
        if (i > 5000) {
            say("mailbox stays full");
            return false;
        }
        fBus->delayUS(100);
    }
    fBus->write64(ANSBus::kCoproc, kMboxOut0, message);
    fBus->write64(ANSBus::kCoproc, kMboxOut1, endpoint);
    return true;
}

void
PDAppleANS::poll(void)
{
    if (fDead) {
        return;
    }
    for (int i = 0; i < 64 && !(fBus->read32(ANSBus::kCoproc, kMboxInControl) & kMboxEmpty); i++) {
        uint64_t message = fBus->read64(ANSBus::kCoproc, kMboxIn0);
        uint8_t endpoint = (uint8_t)fBus->read64(ANSBus::kCoproc, kMboxIn1);

        receive(endpoint, message);
    }
}

bool
PDAppleANS::waitFlag(const bool *flag, uint32_t ms)
{
    for (uint32_t i = 0; i < ms * 10 && !*flag && !fDead; i++) {
        poll();
        if (!*flag) {
            fBus->delayUS(100);
        }
    }
    return *flag && !fDead;
}

void
PDAppleANS::giveBuffer(uint8_t endpoint, uint64_t message)
{
    ANSMemory *memory = &fShared[endpoint & 15];
    uint32_t size;
    uint64_t address, reply;

    if (endpoint == kEPOSLog) {
        size = (uint32_t)((message >> 36) & 0xfffff);
        address = (message & 0xfffffffffULL) << 12;
    } else {
        size = (uint32_t)((message >> 44) & 0xff) << 12;
        address = message & ((1ULL << 44) - 1);
    }
    if (address != 0 || size == 0) {
        say("endpoint %u asks for a buffer we cannot give (0x%llx, 0x%x)", endpoint,
            (unsigned long long)address, size);
        return;
    }
    if (memory->va == NULL) {
        if (!fBus->allocate(memory, size) || !allowSART(memory->phys, (size + 0xfff) & ~0xfffu)) {
            say("endpoint %u: no 0x%x byte buffer", endpoint, size);
            fDead = true;
            return;
        }
    }
    if (endpoint == kEPOSLog) {
        reply = (1ULL << 56) | ((uint64_t)size << 36) | ((memory->phys >> 12) & 0xfffffffffULL);
    } else {
        reply = ((uint64_t)(endpoint == kEPSystem7 ? 5 : 1) << 52) | ((uint64_t)(size >> 12) << 44) |
            (memory->phys & ((1ULL << 44) - 1));
    }
    send(endpoint, reply);
}

void
PDAppleANS::management(uint64_t message)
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
        send(kEPMgmt, ((uint64_t)kHelloReply << 52) | want | (want << 16));
        break;
    }
    case kEPMap: {
        uint32_t bitmap = (uint32_t)message, base = (message >> 32) & 7;
        bool last = (message >> 51) & 1;

        send(kEPMgmt, ((uint64_t)kEPMap << 52) | ((uint64_t)base << 32) | (last ? 1ULL << 51 : 1));
        if (base == 0) {
            fEndpoints = bitmap;        /* the system endpoints; the ANS has no others we need */
        }
        if (last) {
            static const uint8_t system[] = { kEPCrashlog, kEPSyslog, kEPDebug, kEPIOReport, kEPSystem7, kEPOSLog };

            for (size_t i = 0; i < sizeof(system); i++) {
                if (fEndpoints & (1u << system[i])) {
                    send(kEPMgmt, ((uint64_t)kStartEP << 52) | ((uint64_t)system[i] << 32) | 2);
                }
            }
            fEPMapDone = true;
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
PDAppleANS::receive(uint8_t endpoint, uint64_t message)
{
    uint32_t type = (uint32_t)kType(message);

    switch (endpoint) {
    case kEPMgmt:
        management(message);
        break;
    case kEPCrashlog:
        if (fShared[kEPCrashlog].va == NULL) {
            giveBuffer(endpoint, message);
        } else {
            say("the SSD firmware crashed (0x%llx); no more disk access", (unsigned long long)message);
            fDead = true;
        }
        break;
    case kEPSyslog:
        if (type == 1) {
            giveBuffer(endpoint, message);
        } else if (type == 5) {
            send(endpoint, message);    /* a log line; it waits for this */
        }
        break;
    case kEPIOReport:
    case kEPSystem7:
        if (type == 1) {
            giveBuffer(endpoint, message);
        } else if (type == 8 || type == 0xc) {
            send(endpoint, message);
        }
        break;
    case kEPOSLog:
        if ((message >> 56) == 1) {
            giveBuffer(endpoint, message);
        } else if ((message >> 56) == 2) {
            send(endpoint, message);
        }
        break;
    default:
        break;
    }
}

bool
PDAppleANS::bootCoprocessor(void)
{
    uint32_t control;

    forbidIdleGating();
    readSART();
    control = fBus->read32(ANSBus::kCoproc, kCPUControl);
    say("ANS cpu control 0x%x, firmware's DMA firewall entries 0x%x", control, fSARTProtected);
    if (!(control & kCPURun)) {
        /* U-Boot shut the firmware down: reset, then a cold start, which says hello by itself */
        uint32_t ps = fBus->read32(ANSBus::kPMGR, kPSANS) & ~kPSFlags;

        fBus->write32(ANSBus::kPMGR, kPSANS, ps | kPSDisable);
        fBus->write32(ANSBus::kPMGR, kPSANS, ps | kPSDisable | kPSReset);
        fBus->delayUS(10);
        fBus->write32(ANSBus::kPMGR, kPSANS, (ps & ~kPSReset) | kPSDisable);
        fBus->write32(ANSBus::kPMGR, kPSANS, ps & ~(kPSReset | kPSDisable));
        fBus->delayUS(10);
        fBus->write32(ANSBus::kCoproc, kCPUControl, kCPURun);
    } else {
        send(kEPMgmt, ((uint64_t)kSetIOPPower << 52) | kPowerInit);
    }
    if (!waitFlag(&fEPMapDone, 5000) || !waitFlag(&fIOPAck, 5000)) {
        say("the SSD firmware did not start (endpoint map %d, power ack %d)", fEPMapDone, fIOPAck);
        return false;
    }
    send(kEPMgmt, ((uint64_t)kSetAPPower << 52) | kPowerOn);
    if (!waitFlag(&fAPAck, 2000)) {
        say("the SSD firmware did not take the power state");
        return false;
    }
    for (int i = 0; i < 2000 && fBus->read32(ANSBus::kNVMe, kBootStatus) != kBootStatusOK; i++) {
        poll();
        fBus->delayUS(1000);
    }
    if (fDead || fBus->read32(ANSBus::kNVMe, kBootStatus) != kBootStatusOK) {
        say("the SSD controller is not ready (0x%x)", fBus->read32(ANSBus::kNVMe, kBootStatus));
        return false;
    }
    return true;
}

/* ---- NVMe -------------------------------------------------------------- */

bool
PDAppleANS::allocateQueues(void)
{
    /* both queues share one tag space: the admin queue uses tag 0, tags below its depth are its own */
    fAdmin.depth = kAdminDepth;
    fAdmin.tag = 0;
    fAdmin.sqDoorbell = kLinearASQDoorbell;
    fAdmin.cqDoorbell = kAdminCQDoorbell;
    fIO.depth = kSlots;
    fIO.tag = kAdminDepth;
    fIO.sqDoorbell = kLinearIOSQDoorbell;
    fIO.cqDoorbell = kIOCQDoorbell;

    Queue *queues[] = { &fAdmin, &fIO };
    for (Queue *q : queues) {
        q->head = 0;
        q->phase = 1;
        if (!fBus->allocate(&q->sq, kSlots * 64) || !fBus->allocate(&q->cq, kSlots * 16) ||
            !fBus->allocate(&q->tcb, kSlots * kTCBSize)) {
            return false;
        }
    }
    return fBus->allocate(&fData, kMaxTransfer) && fBus->allocate(&fPRPList, kPage);
}

bool
PDAppleANS::enableController(void)
{
    uint64_t cap;
    uint32_t csts = 0, limit;

    fBus->write32(ANSBus::kNVMe, kLinearSQControl, 1);
    fBus->write32(ANSBus::kNVMe, kNVMMUCount, kSlots - 1);
    fBus->write32(ANSBus::kNVMe, kAQA, (kAdminDepth - 1) | ((kAdminDepth - 1) << 16));
    fBus->write64(ANSBus::kNVMe, kASQ, fAdmin.sq.phys);
    fBus->write64(ANSBus::kNVMe, kACQ, fAdmin.cq.phys);
    fBus->write64(ANSBus::kNVMe, kNVMMUAdminBase, fAdmin.tcb.phys);
    fBus->write64(ANSBus::kNVMe, kNVMMUIOBase, fIO.tcb.phys);

    cap = fBus->read64(ANSBus::kNVMe, kCAP);
    limit = ((uint32_t)(cap >> 24) & 0xff) * 500 + 500;
    if (((cap >> 48) & 0xf) != 0) {
        say("the controller does not take 4 KiB pages (CAP 0x%llx)", (unsigned long long)cap);
        return false;
    }
    fBus->barrier();
    fBus->write32(ANSBus::kNVMe, kCC, kCCEntrySizes);
    fBus->write32(ANSBus::kNVMe, kCC, kCCEntrySizes | kCCEnable);
    for (uint32_t ms = 0; ms < limit; ms++) {
        csts = fBus->read32(ANSBus::kNVMe, kCSTS);
        if (csts & (kCSTSReady | kCSTSFatal)) {
            break;
        }
        poll();
        fBus->delayUS(1000);
    }
    if ((csts & (kCSTSReady | kCSTSFatal)) != kCSTSReady) {
        say("the controller did not become ready (CSTS 0x%x)", csts);
        return false;
    }
    return true;
}

bool
PDAppleANS::writable(uint64_t block, uint64_t blocks) const
{
    return fWriteBlocks != 0 && blocks != 0 && block >= fWriteStart && block - fWriteStart < fWriteBlocks &&
        blocks <= fWriteBlocks - (block - fWriteStart);
}

/* the last word on what reaches the disk: judged from the command itself, just before it is issued */
bool
PDAppleANS::mayIssue(const Command &command) const
{
    switch (command.opcode) {
    case kRead:
        return true;
    case kFlush:
        return fWriteBlocks != 0;
    case kWrite:
        return (command.cdw12 >> 16) == 0 && writable(command.lba, (uint64_t)command.cdw12 + 1);
    default:
        return false;
    }
}

/*
 * The submission "queue" is an array indexed by tag, and each tag has an entry in the NVMMU's
 * table that says what the command may touch. A doorbell write names the tag.
 */
bool
PDAppleANS::execute(Queue *queue, const Command &command)
{
    uint32_t sq = queue->tag * 64, tcb = queue->tag * kTCBSize, cq = queue->head * 16;
    uint32_t direction = command.prp1 == 0 ? 0 : (command.opcode & 1) ? kTCBToDevice : kTCBFromDevice;
    uint32_t status = 0;
    bool done = false;

    if (fDead || (queue == &fIO && !mayIssue(command))) {
        return false;
    }
    for (uint32_t i = 0; i < 64; i += 8) {
        put<uint64_t>(queue->sq, sq + i, 0);
    }
    put<uint32_t>(queue->sq, sq + 0, command.opcode | (queue->tag << 16));
    put<uint32_t>(queue->sq, sq + 4, command.nsid);
    put<uint64_t>(queue->sq, sq + 24, command.prp1);
    put<uint64_t>(queue->sq, sq + 32, command.prp2);
    put<uint64_t>(queue->sq, sq + 40, command.lba);
    put<uint32_t>(queue->sq, sq + 48, command.cdw12);

    for (uint32_t i = 0; i < kTCBSize; i += 8) {
        put<uint64_t>(queue->tcb, tcb + i, 0);
    }
    put<uint32_t>(queue->tcb, tcb + 0, (direction << 8) | (queue->tag << 16));
    put<uint16_t>(queue->tcb, tcb + 4, (uint16_t)command.cdw12);
    put<uint64_t>(queue->tcb, tcb + 24, command.prp1);
    put<uint64_t>(queue->tcb, tcb + 32, command.prp2);
    fBus->barrier();
    fBus->write32(ANSBus::kNVMe, queue->sqDoorbell, queue->tag);

    /* 10 s, polling fast at first: most reads finish well inside a millisecond */
    for (uint32_t i = 0, waited = 0; waited < 10000000 && !fDead; i++) {
        status = get<uint16_t>(queue->cq, cq + 14);
        if ((status & 1) == queue->phase) {
            done = true;
            break;
        }
        uint32_t step = i < 200 ? 10 : 1000;
        if ((i & 63) == 63) {
            poll();
        }
        fBus->delayUS(step);
        waited += step;
    }
    if (!done) {
        say("command 0x%x timed out, CSTS 0x%x; no more disk access", command.opcode,
            fDead ? 0 : fBus->read32(ANSBus::kNVMe, kCSTS));
        fDead = true;
        return false;
    }
    fBus->barrier();
    uint32_t tag = get<uint16_t>(queue->cq, cq + 12);
    if (++queue->head == queue->depth) {
        queue->head = 0;
        queue->phase ^= 1;
    }
    fBus->write32(ANSBus::kNVMe, kNVMMUInvalidate, queue->tag);
    if (fBus->read32(ANSBus::kNVMe, kNVMMUStatus) != 0) {
        say("the NVMMU kept tag %u", queue->tag);
    }
    fBus->write32(ANSBus::kNVMe, queue->cqDoorbell, queue->head);
    if (tag != queue->tag) {
        say("completion for tag %u, expected %u; no more disk access", tag, queue->tag);
        fDead = true;
        return false;
    }
    if ((status >> 1) != 0) {
        say("command 0x%x failed, status 0x%x", command.opcode, status >> 1);
        return false;
    }
    return true;
}

bool
PDAppleANS::identify(void)
{
    Command c = {};
    uint32_t mdts, format, shift;

    c.opcode = kIdentify;
    c.prp1 = fData.phys;
    c.lba = 1;                          /* CNS 1: the controller */
    if (!execute(&fAdmin, c)) {
        return false;
    }
    for (int i = 0; i < 40; i++) fModel[i] = (char)fData.va[24 + i];
    for (int i = 0; i < 8; i++) fFirmware[i] = (char)fData.va[64 + i];
    for (int i = 39; i >= 0 && (fModel[i] == ' ' || fModel[i] == 0); i--) fModel[i] = 0;
    for (int i = 7; i >= 0 && (fFirmware[i] == ' ' || fFirmware[i] == 0); i--) fFirmware[i] = 0;
    mdts = fData.va[77];
    fMaxTransfer = mdts != 0 && mdts < 5 ? kPage << mdts : (uint32_t)kMaxTransfer;

    c.nsid = 1;
    c.lba = 0;                          /* CNS 0: the namespace */
    if (!execute(&fAdmin, c)) {
        return false;
    }
    fBlockCount = get<uint64_t>(fData, 0);
    format = fData.va[26] & 0xf;
    shift = fData.va[128 + 4 * format + 2];
    if (fBlockCount == 0 || shift < 9 || shift > 14) {
        say("unusable namespace (%llu blocks of 2^%u)", (unsigned long long)fBlockCount, shift);
        return false;
    }
    fBlockSize = 1u << shift;
    return true;
}

bool
PDAppleANS::createIOQueues(void)
{
    Command c = {};

    c.opcode = kCreateCQ;
    c.prp1 = fIO.cq.phys;
    c.lba = 1 | ((uint64_t)(kSlots - 1) << 16) | (3ULL << 32);  /* contiguous, interrupts on */
    if (!execute(&fAdmin, c)) {
        return false;
    }
    c.opcode = kCreateSQ;
    c.prp1 = fIO.sq.phys;
    c.lba = 1 | ((uint64_t)(kSlots - 1) << 16) | (1ULL << 32) | (1ULL << 48);
    if (!execute(&fAdmin, c)) {
        return false;
    }
    /* new on t8132: the queues are also named in registers, and the size only counts here */
    fBus->write64(ANSBus::kNVMe, kIOQCompletions, fIO.cq.phys);
    fBus->write64(ANSBus::kNVMe, kIOQCommands, fIO.sq.phys);
    fBus->write32(ANSBus::kNVMe, kIOQSize, (kSlots - 1) | ((kSlots - 1) << 16));

    c = {};
    c.opcode = kSetFeatures;
    c.lba = 7;                          /* one queue pair (zero based) */
    return execute(&fAdmin, c);
}

bool
PDAppleANS::start(ANSBus *bus)
{
    memset((void *)this, 0, sizeof(*this));
    fBus = bus;
    /* a block whose domain is off takes the machine down when touched */
    if (!powerOn(kPSANS, "ans")) {
        /* asked for but off: it gated itself, which the idle register (always on) can undo */
        forbidIdleGating();
        if (!powerOn(kPSANS, "ans")) {
            return false;
        }
    }
    if (!powerOn(kPSAPCIE, "apcie_st") || !powerOn(kPSAPCIESys, "apcie_sys_st")) {
        return false;
    }
    if (!allocateQueues()) {
        say("no memory for the queues");
        return false;
    }
    if (!bootCoprocessor() || !enableController() || !identify() || !createIOQueues()) {
        fDead = true;
        return false;
    }
    return true;
}

bool
PDAppleANS::read(uint64_t block, uint32_t blocks)
{
    return transfer(kRead, block, blocks);
}

bool
PDAppleANS::write(uint64_t block, uint32_t blocks)
{
    return writable(block, blocks) && transfer(kWrite, block, blocks);
}

bool
PDAppleANS::flush(void)
{
    Command c = {};

    c.opcode = kFlush;
    c.nsid = 1;
    return execute(&fIO, c);
}

bool
PDAppleANS::stop(void)
{
    bool written = !anyWritable() || flush();
    uint32_t csts = 0;

    if (fDead) {
        return false;
    }
    fBus->write32(ANSBus::kNVMe, kCC, kCCEntrySizes | kCCEnable | kCCStop);
    for (uint32_t ms = 0; ms < 5000; ms++) {
        csts = fBus->read32(ANSBus::kNVMe, kCSTS);
        if ((csts & kCSTSStop) == kCSTSStopped) {
            break;
        }
        poll();
        fBus->delayUS(1000);
    }
    fDead = true;               /* it takes no more commands */
    if ((csts & kCSTSStop) != kCSTSStopped) {
        say("the controller did not stop (CSTS 0x%x)", csts);
        return false;
    }
    return written;
}

static uint32_t
crc32(const volatile uint8_t *p, uint32_t length, uint32_t zeroFrom)
{
    uint32_t crc = ~0u;

    for (uint32_t i = 0; i < length; i++) {
        crc ^= i - zeroFrom < 4 ? 0 : p[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ (0xedb88320u & -(crc & 1));
        }
    }
    return ~crc;
}

/* 0FC63DAF-8483-4772-8E79-3D69D8477DE4 as it is on disk */
static const uint8_t kLinuxType[16] = {
    0xaf, 0x3d, 0xc6, 0x0f, 0x83, 0x84, 0x72, 0x47, 0x8e, 0x79, 0x3d, 0x69, 0xd8, 0x47, 0x7d, 0xe4
};

/* C12A7328-F81F-11D2-BA4B-00A0C93EC93B */
static const uint8_t kEFIType[16] = {
    0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11, 0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b
};

#define kPartitionEntry     128

bool
PDAppleANS::readPartitions(void)
{
    const uint32_t entry = kPartitionEntry;
    uint64_t firstUsable, lastUsable, table;
    uint32_t count, tableCRC, headerCRC, headerSize, tableBlocks, found = 0;

    fPartitionCount = 0;
    if (!read(1, 1)) {
        return false;
    }
    headerSize = get<uint32_t>(fData, 12);
    headerCRC = get<uint32_t>(fData, 16);
    if (get<uint64_t>(fData, 0) != 0x5452415020494645ULL || headerSize < 92 || headerSize > fBlockSize ||
        crc32(fData.va, headerSize, 16) != headerCRC || get<uint64_t>(fData, 24) != 1) {
        say("partition table header is not sound; staying read-only");
        return false;
    }
    firstUsable = get<uint64_t>(fData, 40);
    lastUsable = get<uint64_t>(fData, 48);
    table = get<uint64_t>(fData, 72);
    count = get<uint32_t>(fData, 80);
    tableCRC = get<uint32_t>(fData, 88);
    if (get<uint32_t>(fData, 84) != entry || count == 0 || count > sizeof(fPartitions) / sizeof(fPartitions[0]) ||
        lastUsable >= fBlockCount || firstUsable > lastUsable || table < 2 || table >= firstUsable ||
        (count * entry + fBlockSize - 1) / fBlockSize > firstUsable - table) {
        say("unexpected partition table layout; staying read-only");
        return false;
    }
    tableBlocks = (count * entry + fBlockSize - 1) / fBlockSize;
    if (!read(table, tableBlocks) || crc32(fData.va, count * entry, ~0u - 8) != tableCRC) {
        say("partition table is not sound; staying read-only");
        return false;
    }
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t at = i * entry;
        bool isLinux = true, isEFI = true;

        if (get<uint64_t>(fData, at) == 0 && get<uint64_t>(fData, at + 8) == 0) {
            continue;
        }
        for (uint32_t b = 0; b < 16; b++) {
            isLinux = isLinux && fData.va[at + b] == kLinuxType[b];
            isEFI = isEFI && fData.va[at + b] == kEFIType[b];
        }
        Partition &p = fPartitions[found++];
        p.first = get<uint64_t>(fData, at + 32);
        p.last = get<uint64_t>(fData, at + 40);
        p.linux = isLinux;
        p.efi = isEFI;
        if (p.first < firstUsable || p.last > lastUsable || p.first > p.last) {
            say("partition %u is out of bounds; staying read-only", i + 1);
            return false;
        }
    }
    for (uint32_t i = 0; i < found; i++) {
        const Partition &p = fPartitions[i];

        for (uint32_t j = 0; j < found; j++) {
            if (i != j && p.first <= fPartitions[j].last && fPartitions[j].first <= p.last) {
                say("partitions overlap; staying read-only");
                return false;
            }
        }
    }
    fPartitionCount = found;
    fTableEntries = count;
    fTableBlocks = tableBlocks;
    fTable = table;
    fFirstUsable = firstUsable;
    return true;
}

bool
PDAppleANS::hideOthers(void)
{
    const uint32_t size = 64 * 1024;
    uint32_t bytes, headerSize;

    /* from here on nothing is in sight until the masked table is complete */
    fHiding = true;
    fHiddenCount = 0;
    if (!readPartitions()) {
        fPartitionCount = 0;
        fFirstUsable = 0;
        return false;
    }
    bytes = fTableBlocks * fBlockSize;
    if (fBlockSize + bytes > size || (fMasked.va == nullptr && !fBus->allocate(&fMasked, size))) {
        fPartitionCount = 0;
        fFirstUsable = 0;
        return false;
    }
    for (uint32_t i = 0; i < bytes; i++) {
        fMasked.va[fBlockSize + i] = fData.va[i];
    }
    for (uint32_t i = 0; i < fTableEntries; i++) {
        uint32_t at = i * kPartitionEntry;
        bool show = false, used = false;

        for (uint32_t k = 0; k < fPartitionCount; k++) {
            const Partition &p = fPartitions[k];

            if (p.first == get<uint64_t>(fData, at + 32) && p.last == get<uint64_t>(fData, at + 40)) {
                used = true;
                show = p.linux || p.efi;
            }
        }
        fHiddenCount += used && !show;
        for (uint32_t b = 0; !show && b < kPartitionEntry; b++) {
            fMasked.va[fBlockSize + at + b] = 0;
        }
    }
    if (!read(1, 1)) {
        fPartitionCount = 0;
        fFirstUsable = 0;
        return false;
    }
    for (uint32_t i = 0; i < fBlockSize; i++) {
        fMasked.va[i] = fData.va[i];
    }
    headerSize = get<uint32_t>(fMasked, 12);
    put<uint32_t>(fMasked, 88, crc32(fMasked.va + fBlockSize, fTableEntries * kPartitionEntry, ~0u - 8));
    put<uint32_t>(fMasked, 16, crc32(fMasked.va, headerSize, 16));
    return true;
}

bool
PDAppleANS::visible(uint64_t block, uint64_t blocks) const
{
    if (blocks == 0 || block >= fBlockCount || blocks > fBlockCount - block) {
        return false;
    }
    if (!fHiding || (block < fFirstUsable && blocks <= fFirstUsable - block)) {
        return true;
    }
    for (uint32_t i = 0; i < fPartitionCount; i++) {
        const Partition &p = fPartitions[i];

        if ((p.linux || p.efi) && block >= p.first && block <= p.last && blocks <= p.last - block + 1) {
            return true;
        }
    }
    return false;
}

bool
PDAppleANS::readVisible(uint64_t block, uint32_t blocks)
{
    if (!visible(block, blocks) || !read(block, blocks)) {
        return false;
    }
    for (uint32_t i = 0; fHiding && i < blocks && block + i < fFirstUsable; i++) {
        uint64_t b = block + i;
        uint32_t from;

        if (b == 1) {
            from = 0;
        } else if (b >= fTable && b < fTable + fTableBlocks) {
            from = (uint32_t)(b - fTable + 1) * fBlockSize;
        } else {
            continue;
        }
        for (uint32_t k = 0; k < fBlockSize; k++) {
            fData.va[i * fBlockSize + k] = fMasked.va[from + k];
        }
    }
    return true;
}

bool
PDAppleANS::allowWrites(const uint8_t uuid[16])
{
    uint64_t start = 0, blocks = 0;
    uint32_t matches = 0;

    fWriteStart = fWriteBlocks = 0;
    if (!readPartitions()) {
        return false;
    }
    for (uint32_t i = 0; i < fPartitionCount; i++) {
        const Partition &p = fPartitions[i];

        if (!p.linux || (p.last - p.first + 1) * fBlockSize < 1024 * 1024) {
            continue;
        }
        if (!read(p.first, (1024 + 1024 + fBlockSize - 1) / fBlockSize)) {
            return false;
        }
        bool same = get<uint16_t>(fData, 1024 + 0x38) == 0xef53;
        for (uint32_t b = 0; b < 16; b++) {
            same = same && fData.va[1024 + 0x68 + b] == uuid[b];
        }
        if (!same) {
            continue;
        }
        uint64_t size = ((uint64_t)get<uint32_t>(fData, 1024 + 0x150) << 32 | get<uint32_t>(fData, 1024 + 4)) *
            (1024ULL << (get<uint32_t>(fData, 1024 + 0x18) & 7));
        if (size > (p.last - p.first + 1) * fBlockSize) {
            say("the root file system is larger than its partition; staying read-only");
            return false;
        }
        matches++;
        start = p.first;
        blocks = p.last - p.first + 1;
    }
    if (matches != 1) {
        say("%u partitions hold the root file system; staying read-only", matches);
        return false;
    }
    fWriteStart = start;
    fWriteBlocks = blocks;
    return true;
}

bool
PDAppleANS::transfer(uint8_t opcode, uint64_t block, uint32_t blocks)
{
    uint64_t bytes = (uint64_t)blocks * fBlockSize;
    uint32_t pages;
    Command c = {};

    if (blocks == 0 || fDead || bytes > fMaxTransfer || block >= fBlockCount || blocks > fBlockCount - block) {
        return false;
    }
    pages = (uint32_t)((bytes + kPage - 1) / kPage);
    c.opcode = opcode;
    c.nsid = 1;
    c.prp1 = fData.phys;
    if (pages == 2) {
        c.prp2 = fData.phys + kPage;
    } else if (pages > 2) {
        for (uint32_t i = 1; i < pages; i++) {
            put<uint64_t>(fPRPList, 8 * (i - 1), fData.phys + (uint64_t)i * kPage);
        }
        c.prp2 = fPRPList.phys;
    }
    c.lba = block;
    c.cdw12 = blocks - 1;
    return execute(&fIO, c);
}
