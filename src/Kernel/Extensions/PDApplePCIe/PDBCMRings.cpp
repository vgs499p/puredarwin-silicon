// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/* Message and structure layouts follow brcmfmac's pcie.c and msgbuf.h (ISC). */
#include "PDBCMRings.h"

#include <string.h>

/* the structure the firmware publishes */
#define kFlagIndexInHost    0x10000u
#define kFlagIndex16        0x100000u
#define kFlagHostReady      0x10000000u
#define kFlagNewDoorbell    0x80000000u
#define kSharedReceiveMax   32              /* the count is the upper half */
#define kSharedDataOffset   36
#define kSharedRingInfo     48
#define kSharedScratch      52              /* length, address */
#define kSharedRingUpdate   64
#define kSharedHostCaps     84
#define kSharedHostCaps2    112
#define kHostCapReady       0x400u
#define kHostCapNoSleepPin  0x1000u
#define kHostCapDoorbell    0x10000u

/* the ring list it points to */
#define kInfoDescriptors    0
#define kInfoIndices        4               /* in the chip: submit write, read, complete write, read */
#define kInfoHostIndices    20              /* the same in the Mac's memory */
#define kInfoFlowRings      52              /* and the count of submission rings */
#define kInfoComplete       56

/* messages */
enum { kMsgFlowCreate = 0x3, kMsgFlowCreated = 0x4, kMsgFlowDelete = 0x5, kMsgFlowDeleted = 0x6, kMsgSend = 0xf,
    kMsgSent = 0x10, kMsgReceived = 0x12, kMsgCommand = 0x9, kMsgCommandTaken = 0xa, kMsgAnswerBuffer = 0xb, kMsgAnswer = 0xc, kMsgEventBuffer = 0xd, kMsgEvent = 0xe,
    kMsgReceiveBuffer = 0x11, kMsgToFirmware = 0x23, kMsgFromFirmware = 0x24 };
/* what those two carry */
#define kNoteSleep          0x2u            /* may I sleep; the same bit back is yes */
#define kNoteHalted         0x10000000u
#define kCommandID          0xfffeu
#define kEventID            0x100u
#define kAnswerID           0x200u
#define kReceiveID          0x1000u
#define kGetVariable        262u
#define kSetVariable        263u
#define kFlowRing           2u              /* the first after the two fixed ones */
#define kSendEthernet       1u

/* the shared memory */
#define kIndices            0x0u
#define kRingMemory         0x4000u
#define kScratch            0x38000u
#define kRingUpdate         0x39000u
#define kRequest            0x3a000u
#define kRequestSize        1500u           /* Linux stops at one Ethernet frame */
#define kControlBuffers     8u
#define kControlBufferSize  0x2000u
#define kEventBuffers       0x3c000u
#define kAnswerBuffers      0x4c000u
#define kReceiveBuffers     0x5c000u
#define kReceiveSize        0x800u
#define kReceiveMax         256u
#define kSendRing           0xdc000u
#define kSendItems          512u
#define kSendItemSize       48u
#define kFrameBuffers       0xe4000u
#define kFrameSize          0x800u

static_assert(kReceiveBuffers + kReceiveMax * kReceiveSize == kSendRing &&
    kSendRing + ((kSendItems * kSendItemSize + 0x3fff) & ~0x3fffu) == kFrameBuffers &&
    kFrameBuffers + 256 * kFrameSize == kPDRingsSize && kPDFrameMax <= kFrameSize, "shared memory layout");

static inline void
barrier(void)
{
#if defined(__arm64__) || defined(__aarch64__)
    __asm__ volatile ("dsb sy" ::: "memory");
#else
    __sync_synchronize();
#endif
}

static uint32_t get16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

uint32_t
PDBCMRings::readIndex(uint32_t at)
{
    return fIndexSize != 0 ? *(volatile uint16_t *)(fMemory + at) : fChip->ram(at) & 0xffff;
}

void
PDBCMRings::writeIndex(uint32_t at, uint32_t value)
{
    barrier();
    if (fIndexSize != 0) {
        *(volatile uint16_t *)(fMemory + at) = (uint16_t)value;
        barrier();
    } else {
        fChip->setRAM(at, value);
    }
}

void
PDBCMRings::doorbell(uint32_t which)
{
    fChip->writePCIe(((fFlags & kFlagNewDoorbell) ? 0xa20 : 0x140) + 4 * which, 1);
}

/* the next free message of a ring to the chip, cleared; one always stays free */
uint8_t *
PDBCMRings::next(Ring *ring)
{
    uint32_t read = readIndex(ring->readIndex), after = (ring->write + 1) % ring->items;
    uint8_t *message = fMemory + ring->offset + ring->write * ring->itemSize;

    if (read >= ring->items || after == read) {
        fBus->log("a ring to the chip is full, read index", read);
        return nullptr;
    }
    ring->write = after;
    memset(message, 0, ring->itemSize);
    return message;
}

void
PDBCMRings::submit(Ring *ring)
{
    writeIndex(ring->writeIndex, ring->write);
    doorbell(0);
}

/* hands the chip a buffer for an event, an answer or a received packet */
bool
PDBCMRings::post(uint32_t type, uint32_t id, uint32_t offset)
{
    uint8_t *m = next(&fRing[type == kMsgReceiveBuffer ? kReceiveSubmit : kControlSubmit]);

    if (m == nullptr) {
        return false;
    }
    m[0] = (uint8_t)type;
    put32(m + 4, id);
    if (type == kMsgReceiveBuffer) {
        put16(m + 10, kReceiveSize);
        put32(m + 24, kPDRingsAddress + offset);
    } else {
        put16(m + 8, kControlBufferSize);
        put32(m + 16, kPDRingsAddress + offset);
    }
    return true;
}

bool
PDBCMRings::start(PDAPCIeBus *bus, PDBCMChip *chip, uint8_t *memory, PDBCMReceiver *receiver)
{
    /* items and their size; version 7 grew the last two */
    static const uint16_t shape[kRings][3] = {
        { 64, 40, 40 }, { 2048, 32, 32 }, { 64, 24, 24 }, { 1024, 16, 24 }, { 2048, 32, 40 } };
    uint32_t shared = chip->sharedAddress, info, descriptors, submit, receive, version, caps, at = kRingMemory;
    uint32_t index[4];

    memset((void *)this, 0, sizeof(*this));
    fBus = bus;
    fChip = chip;
    fMemory = memory;
    fReceiver = receiver;
    fFlags = chip->ram(shared);
    version = fFlags & 0xff;
    if (version < 6 || version > 7) {
        bus->log("unknown firmware interface version", version);
        return false;
    }
    if (fFlags & kFlagIndexInHost) {
        fIndexSize = (fFlags & kFlagIndex16) ? 2 : 4;
    }
    receive = chip->ram(shared + kSharedReceiveMax) >> 16;
    receive = receive == 0 ? 255 : receive > kReceiveMax ? kReceiveMax : receive;
    fMessageOffset = chip->ram(shared + kSharedDataOffset);
    info = chip->ram(shared + kSharedRingInfo);
    if (fMessageOffset > 0 || !chip->inRAM(info, 60)) {
        bus->log("unexpected ring list or message offset", fMessageOffset > 0 ? fMessageOffset : info);
        return false;
    }
    descriptors = chip->ram(info + kInfoDescriptors);
    submit = chip->ram(info + kInfoFlowRings) >> 16;
    uint32_t completeRings = chip->ram(info + kInfoComplete) & 0xffff;
    if (!chip->inRAM(descriptors, 16 * kRings) || submit < 3 || completeRings < 3 ||
        submit > 600 || completeRings > 600) {
        bus->log("implausible ring list, submission rings", submit);
        return false;
    }

    /* what this side can do, before anything else, as Linux does */
    caps = version | kHostCapNoSleepPin;
    caps |= (fFlags & kFlagHostReady) ? kHostCapReady : 0;
    caps |= (fFlags & kFlagNewDoorbell) ? kHostCapDoorbell : 0;
    chip->setRAM(shared + kSharedHostCaps, caps);
    chip->setRAM(shared + kSharedHostCaps2, 0);

    uint32_t counts[4] = { submit, submit, completeRings, completeRings }, offset = kIndices;
    for (uint32_t i = 0; i < 4; i++) {
        if (fIndexSize != 0) {
            index[i] = offset;
            chip->setRAM(info + kInfoHostIndices + 8 * i, kPDRingsAddress + offset);
            chip->setRAM(info + kInfoHostIndices + 8 * i + 4, 0);
            offset += counts[i] * fIndexSize;
        } else {
            index[i] = chip->ram(info + kInfoIndices + 4 * i);
            if (!chip->inRAM(index[i], 4 * counts[i])) {
                bus->log("a ring index is nowhere, at", index[i]);
                return false;
            }
        }
    }

    for (uint32_t i = 0; i < kRings; i++) {
        Ring *ring = &fRing[i];
        bool toChip = i < kControlComplete;
        uint32_t slot = (toChip ? i : i - kControlComplete) * (fIndexSize != 0 ? fIndexSize : 4);

        ring->offset = at;
        ring->items = shape[i][0];
        ring->itemSize = shape[i][version >= 7 ? 2 : 1];
        ring->writeIndex = index[toChip ? 0 : 2] + slot;
        ring->readIndex = index[toChip ? 1 : 3] + slot;
        writeIndex(ring->writeIndex, 0);
        writeIndex(ring->readIndex, 0);
        chip->setRAM(descriptors + 16 * i + 8, kPDRingsAddress + at);
        chip->setRAM(descriptors + 16 * i + 12, 0);
        chip->setRAM(descriptors + 16 * i + 4, ring->items | ring->itemSize << 16);
        at += (ring->items * ring->itemSize + 0x3fff) & ~0x3fffu;
    }
    if (at > kScratch) {
        bus->log("the rings do not fit", at);
        return false;
    }

    /* the packet ring's place in the index lists; its description goes along when it is opened */
    fSend.offset = kSendRing;
    fSend.items = kSendItems;
    fSend.itemSize = kSendItemSize;
    fSend.writeIndex = index[0] + kFlowRing * (fIndexSize != 0 ? fIndexSize : 4);
    fSend.readIndex = index[1] + kFlowRing * (fIndexSize != 0 ? fIndexSize : 4);

    chip->setRAM(shared + kSharedScratch + 4, kPDRingsAddress + kScratch);
    chip->setRAM(shared + kSharedScratch + 8, 0);
    chip->setRAM(shared + kSharedScratch, 8);
    chip->setRAM(shared + kSharedRingUpdate + 4, kPDRingsAddress + kRingUpdate);
    chip->setRAM(shared + kSharedRingUpdate + 8, 0);
    chip->setRAM(shared + kSharedRingUpdate, 1024);

    for (uint32_t i = 0; i < receive; i++) {
        if (!post(kMsgReceiveBuffer, kReceiveID + i, kReceiveBuffers + i * kReceiveSize)) {
            return false;
        }
    }
    this->submit(&fRing[kReceiveSubmit]);
    for (uint32_t i = 0; i < kControlBuffers; i++) {
        if (!post(kMsgEventBuffer, kEventID + i, kEventBuffers + i * kControlBufferSize)) {
            return false;
        }
    }
    for (uint32_t i = 0; i < kControlBuffers; i++) {
        if (!post(kMsgAnswerBuffer, kAnswerID + i, kAnswerBuffers + i * kControlBufferSize)) {
            return false;
        }
    }
    this->submit(&fRing[kControlSubmit]);
    if (fFlags & kFlagHostReady) {
        doorbell(1);
    }
    return true;
}

void
PDBCMRings::complete(const uint8_t *m)
{
    uint32_t id = get32(m + 4);

    if (m[0] == kMsgAnswer && id - kAnswerID < kControlBuffers) {
        if (!fDone && get16(m + 14) == (fTransaction & 0xffff)) {
            fStatus = (int16_t)get16(m + 8);
            fAnswerLength = get16(m + 12);
            fAnswerBuffer = kAnswerBuffers + (id - kAnswerID) * kControlBufferSize;
            fDone = true;       /* its buffer goes back once it is read */
        } else if (post(kMsgAnswerBuffer, id, kAnswerBuffers + (id - kAnswerID) * kControlBufferSize)) {
            submit(&fRing[kControlSubmit]);
        }
    } else if (m[0] == kMsgCommandTaken) {
        /* it has read a command; the answer comes by itself */
        if (get16(m + 8) != 0) {
            fBus->log("the firmware did not take a command, status", get16(m + 8));
        }
    } else if (m[0] == kMsgEvent && id - kEventID < kControlBuffers) {
        uint32_t length = get16(m + 12);

        eventCount++;
        if (length <= kControlBufferSize && fReceiver != nullptr) {
            barrier();
            fReceiver->event(fMemory + kEventBuffers + (id - kEventID) * kControlBufferSize, length);
        }
        if (post(kMsgEventBuffer, id, kEventBuffers + (id - kEventID) * kControlBufferSize)) {
            submit(&fRing[kControlSubmit]);
        }
    } else if (m[0] == kMsgReceived && id - kReceiveID < kReceiveMax) {
        uint32_t length = get16(m + 14), skip = get16(m + 16), at = kReceiveBuffers + (id - kReceiveID) * kReceiveSize;

        /* format 2 is a raw radio frame, which nobody asked for */
        if (length >= 14 && skip + length <= kReceiveSize && (get16(m + 18) & 7) != 2 && fReceiver != nullptr) {
            fReceiver->received(fMemory + at + skip, length);
        }
        post(kMsgReceiveBuffer, id, at);        /* submitted once for all, in drain() */
    } else if (m[0] == kMsgSent && id - 1 < kFrames) {
        fFrameBusy[id - 1] = 0;
    } else if (m[0] == kMsgFlowCreated) {
        if (fPackets == kOpening) {
            fPackets = get16(m + 8) == 0 ? kOpen : kBroken;
            if (fPackets == kBroken) {
                fBus->log("the firmware refuses a packet ring, status", get16(m + 8));
            }
        }
    } else if (m[0] == kMsgFlowDeleted) {
        if (fPackets == kClosing) {
            fPackets = kClosed;
            memset(fFrameBusy, 0, sizeof(fFrameBusy));
        }
    } else if (m[0] == kMsgFromFirmware) {
        uint32_t note = get32(m + 12);
        uint8_t *reply;

        if (note & kNoteHalted) {
            fBus->log("the firmware has stopped, note", note);
        } else if ((note & kNoteSleep) && (reply = next(&fRing[kControlSubmit])) != nullptr) {
            reply[0] = kMsgToFirmware;
            reply[1] = 0xff;        /* about no interface in particular */
            put32(reply + 8, kNoteSleep);
            submit(&fRing[kControlSubmit]);
        }
    } else if (m[0] != 0x1 && m[0] != 0x2) {
        fBus->log("unknown message", (uint32_t)m[0] << 24 | (id & 0xffffff));
    } else {
        fBus->log("the firmware reports a problem, status", get16(m + 8));
    }
}

void
PDBCMRings::drain(uint32_t which)
{
    Ring *ring = &fRing[which];
    uint32_t write = readIndex(ring->writeIndex);

    if (write >= ring->items) {
        fBus->log("bad write index from the chip", write);
        return;
    }
    barrier();          /* the messages, only after the index that covers them */
    if (ring->read == write) {
        return;
    }
    while (ring->read != write) {
        complete(fMemory + ring->offset + ring->read * ring->itemSize);
        ring->read = (ring->read + 1) % ring->items;
    }
    writeIndex(ring->readIndex, ring->read);
    if (which == kReceiveComplete) {
        submit(&fRing[kReceiveSubmit]);
    }
}

void
PDBCMRings::poll(void)
{
    drain(kReceiveComplete);
    drain(kTransmitComplete);
    drain(kControlComplete);
    stepPackets();
}

/* one request to the firmware at a time; a new network waits for the old ring to be gone */
void
PDBCMRings::stepPackets(void)
{
    uint8_t *m;

    if (fWanted && fPackets == kClosed) {
        fSend.write = 0;
        writeIndex(fSend.writeIndex, 0);
        writeIndex(fSend.readIndex, 0);
        m = next(&fRing[kControlSubmit]);
        if (m == nullptr) {
            return;
        }
        m[0] = kMsgFlowCreate;
        memcpy(m + 8, fAccessPoint, 6);
        memcpy(m + 14, fStation, 6);
        put16(m + 22, kFlowRing);
        put16(m + 28, kSendItems);
        put16(m + 30, kSendItemSize);
        put32(m + 32, kPDRingsAddress + kSendRing);
        fPackets = kOpening;
        submit(&fRing[kControlSubmit]);
    } else if (!fWanted && fPackets == kOpen) {
        m = next(&fRing[kControlSubmit]);
        if (m == nullptr) {
            return;
        }
        m[0] = kMsgFlowDelete;
        put16(m + 8, kFlowRing);
        fPackets = kClosing;
        submit(&fRing[kControlSubmit]);
    } else if (!fWanted && fPackets == kBroken) {
        fPackets = kClosed;
    }
}

void
PDBCMRings::openPackets(const uint8_t station[6], const uint8_t accessPoint[6])
{
    memcpy(fStation, station, 6);
    memcpy(fAccessPoint, accessPoint, 6);
    fWanted = true;
}

void
PDBCMRings::closePackets(void)
{
    fWanted = false;
}

uint8_t *
PDBCMRings::frame(void)
{
    if (fPackets != kOpen || !fWanted) {
        return nullptr;
    }
    if (fFrameBusy[fNextFrame]) {
        drain(kTransmitComplete);
    }
    return fFrameBusy[fNextFrame] ? nullptr : fMemory + kFrameBuffers + fNextFrame * kFrameSize;
}

/* the chip takes the Ethernet header from the message and the rest from the buffer */
void
PDBCMRings::sendFrame(uint32_t length)
{
    uint32_t at = kFrameBuffers + fNextFrame * kFrameSize;
    uint8_t *m;

    if (length <= 14 || length > kPDFrameMax || (m = next(&fSend)) == nullptr) {
        droppedCount++;
        return;
    }
    m[0] = kMsgSend;
    put32(m + 4, fNextFrame + 1);
    memcpy(m + 8, fMemory + at, 14);
    m[22] = kSendEthernet;
    m[23] = 1;
    put32(m + 32, kPDRingsAddress + at + 14);
    put16(m + 42, length - 14);
    fFrameBusy[fNextFrame] = 1;
    fNextFrame = (fNextFrame + 1) % kFrames;
    sentCount++;
    submit(&fSend);
}

int
PDBCMRings::transact(uint32_t number, const char *name, const void *in, uint32_t inLength, void *out, uint32_t outSize)
{
    uint32_t nameLength = name != nullptr ? (uint32_t)strlen(name) + 1 : 0;
    uint8_t *m;

    if (inLength > kRequestSize || nameLength + inLength > kRequestSize || outSize > kRequestSize) {
        return -1000;
    }
    uint32_t length = nameLength + inLength > outSize ? nameLength + inLength : outSize;

    if ((m = next(&fRing[kControlSubmit])) == nullptr) {
        return -1000;
    }
    memset(fMemory + kRequest, 0, kRequestSize);
    if (name != nullptr) {
        memcpy(fMemory + kRequest, name, nameLength);
    }
    if (inLength != 0) {
        memcpy(fMemory + kRequest + nameLength, in, inLength);
    }
    fTransaction++;
    fDone = false;
    m[0] = kMsgCommand;
    put32(m + 4, kCommandID);
    put32(m + 8, number);
    put16(m + 12, fTransaction);
    put16(m + 14, length);
    put16(m + 16, length);
    put32(m + 24, kPDRingsAddress + kRequest);
    submit(&fRing[kControlSubmit]);

    for (int i = 0; i < 2000 && !fDone; i++) {
        poll();
        if (!fDone) {
            fBus->delayUS(1000);
        }
    }
    if (!fDone) {
        fDone = true;           /* a late answer is not the next one's */
        fBus->log("no answer from the firmware to command", number);
        return -1001;
    }
    uint32_t count = fAnswerLength < outSize ? fAnswerLength : outSize;

    if (fStatus != 0 && fRefusals < 64) {
        fRefusals++;
        fBus->log(name != nullptr ? name : "a command", name != nullptr ? 0u : number);
        fBus->log("  is refused by the firmware, status", (uint32_t)(fStatus < 0 ? -fStatus : fStatus));
    }
    if (fStatus == 0 && count != 0) {
        memcpy(out, fMemory + fAnswerBuffer, count);
    }
    if (post(kMsgAnswerBuffer, kAnswerID + (fAnswerBuffer - kAnswerBuffers) / kControlBufferSize, fAnswerBuffer)) {
        submit(&fRing[kControlSubmit]);
    }
    return fStatus != 0 ? (fStatus < 0 ? fStatus : -fStatus) : (int)count;
}

int
PDBCMRings::command(uint32_t number, const void *in, uint32_t inLength, void *out, uint32_t outSize)
{
    return transact(number, nullptr, in, inLength, out, outSize);
}

int
PDBCMRings::command(uint32_t number, uint32_t value)
{
    uint8_t bytes[4];

    put32(bytes, value);
    return transact(number, nullptr, bytes, 4, nullptr, 0);
}

int
PDBCMRings::getVariable(const char *name, void *value, uint32_t size)
{
    return transact(kGetVariable, name, nullptr, 0, value, size);
}

int
PDBCMRings::askVariable(const char *name, void *value, uint32_t size)
{
    return transact(kGetVariable, name, value, size, value, size);
}

int
PDBCMRings::setVariable(const char *name, const void *value, uint32_t length)
{
    return transact(kSetVariable, name, value, length, nullptr, 0);
}

int
PDBCMRings::setVariable(const char *name, uint32_t value)
{
    uint8_t bytes[4];

    put32(bytes, value);
    return transact(kSetVariable, name, bytes, 4, nullptr, 0);
}
