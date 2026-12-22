// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * How the Mac talks to the running Wi-Fi firmware: five message rings in the Mac's memory, buffers
 * the chip fills, and a doorbell. Polled for now, no interrupts. One more ring carries the packets
 * out while a network is joined. The caller lets in one thread at a time.
 * tools/j713/test_rings.cpp runs it against a model.
 */
#ifndef PD_BCM_RINGS_H
#define PD_BCM_RINGS_H

#include "PDBCMChip.h"

#define kPDRingsAddress     0x10000000u     /* what the chip calls the start of the memory */
#define kPDFrameMax         1536u
#define kPDRingsSize        0x164000u        /* 16 KB pages, zeroed */

/* called from inside poll() and command(): must not send commands itself */
class PDBCMReceiver {
public:
    virtual void event(const uint8_t *packet, uint32_t length) = 0;
    virtual void received(const uint8_t *frame, uint32_t length) = 0;

protected:
    ~PDBCMReceiver() {}
};

class PDBCMRings {
public:
    /* the chip's firmware runs and the DART shows it `memory` at kPDRingsAddress */
    bool start(PDAPCIeBus *bus, PDBCMChip *chip, uint8_t *memory, PDBCMReceiver *receiver);
    /* asks the firmware for a named value; the length of the answer, or a negative error */
    int getVariable(const char *name, void *value, uint32_t size);
    /* the same for a value that must be asked for with some details; the answer replaces them */
    int askVariable(const char *name, void *value, uint32_t size);
    int setVariable(const char *name, const void *value, uint32_t length);
    int setVariable(const char *name, uint32_t value);
    int command(uint32_t number, const void *in, uint32_t inLength, void *out, uint32_t outSize);
    int command(uint32_t number, uint32_t value);
    void poll(void);

    /* the packet ring exists only while a network is joined */
    void openPackets(const uint8_t station[6], const uint8_t accessPoint[6]);
    void closePackets(void);
    bool packetsOpen(void) const { return fPackets == kOpen; }
    /* where to put the next Ethernet frame, up to kPDFrameMax bytes; null while all are under way */
    uint8_t *frame(void);
    void sendFrame(uint32_t length);

    uint32_t eventCount, sentCount, droppedCount;

private:
    enum { kControlSubmit, kReceiveSubmit, kControlComplete, kTransmitComplete, kReceiveComplete, kRings };
    enum { kClosed, kOpening, kOpen, kClosing, kBroken };
    enum { kFrames = 256 };
    struct Ring { uint32_t offset, items, itemSize, write, read, writeIndex, readIndex; };

    PDAPCIeBus *fBus;
    PDBCMChip *fChip;
    uint8_t *fMemory;
    PDBCMReceiver *fReceiver;
    Ring fRing[kRings], fSend;
    uint32_t fIndexSize, fFlags, fMessageOffset, fTransaction;
    bool fDone;
    int fStatus;
    uint32_t fAnswerLength, fAnswerBuffer;
    uint32_t fPackets;
    bool fWanted;
    uint8_t fStation[6], fAccessPoint[6], fFrameBusy[kFrames];
    uint32_t fNextFrame, fRefusals;

    uint32_t readIndex(uint32_t at);
    void writeIndex(uint32_t at, uint32_t value);
    void doorbell(uint32_t which);
    uint8_t *next(Ring *ring);
    void submit(Ring *ring);
    bool post(uint32_t type, uint32_t id, uint32_t offset);
    void complete(const uint8_t *message);
    void drain(uint32_t which);
    void stepPackets(void);
    int transact(uint32_t number, const char *name, const void *in, uint32_t inLength, void *out, uint32_t outSize);
};

#endif
