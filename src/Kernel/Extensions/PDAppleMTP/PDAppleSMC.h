// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * Just enough of the System Management Controller to drive one of its GPIOs: the trackpad
 * chip's reset line hangs off it, and to read keys, for the battery. The SMC runs power and
 * thermals, so this wakes it, does what it was asked and puts it back to rest, and never writes
 * any key but a GPIO and the one that turns the Mac off.
 * tools/j713/test_smc.cpp runs it against a model.
 */
#ifndef PD_APPLE_SMC_H
#define PD_APPLE_SMC_H

#include <stdint.h>

#define kPDSMCMailboxPhys   0x38c608000ULL      /* asc-mailbox-v4 */
#define kPDSMCMailboxSize   0x4000
#define kPDSMCSRAMPhys      0x38de00000ULL
#define kPDSMCSRAMSize      0x100000

class PDSMCBus {
public:
    virtual uint32_t mbox32(uint32_t offset) = 0;
    virtual uint64_t mbox64(uint32_t offset) = 0;
    virtual void mboxWrite64(uint32_t offset, uint64_t value) = 0;
    virtual void sramWrite32(uint32_t offset, uint32_t value) = 0;
    virtual void delayUS(uint32_t us) = 0;
    virtual void log(const char *what, uint64_t value) = 0;

protected:
    ~PDSMCBus() {}
};

class PDAppleSMC {
public:
    bool open(PDSMCBus *bus);
    /* the PMU GPIO "gP<number>", driven as an output */
    bool setGPIO(uint8_t number, bool high);
    bool getGPIO(uint8_t number, bool *high);
    /* a key of up to four bytes, as a little-endian number; false when the SMC has no such key */
    bool readKey(const char key[4], uint32_t size, uint32_t *value);
    /* MBSE, what the Mac does next: "offw" says it is about to turn off, "off1" turns it off */
    bool setPower(const char what[4]);
    /* answers what the SMC sent on its own, for a user that keeps it open; false once it failed */
    bool pump(void);
    void close(void);

private:
    PDSMCBus *fBus;
    uint32_t fEndpoints, fIOPState, fAPState;
    uint32_t fShared, fReplyData, fID;
    uint64_t fReply;
    bool fMapped, fIOPAck, fAPAck, fReady, fReplied, fFailed, fCrashBuffer, fOpen, fQuiet;

    bool send(uint8_t endpoint, uint64_t message);
    void management(uint8_t type, uint64_t payload) { send(0, ((uint64_t)type << 52) | payload); }
    void receive(uint8_t endpoint, uint64_t message);
    bool drain(void);
    bool wait(const bool *flag, uint32_t ms);
    bool command(uint8_t type, uint32_t key, uint32_t size, uint32_t writeSize);
};

#endif
