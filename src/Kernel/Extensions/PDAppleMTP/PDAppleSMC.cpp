// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/* Follows Linux's drivers/mfd/macsmc.c, drivers/gpio/gpio-macsmc.c and drivers/soc/apple/rtkit.c. */
#include "PDAppleSMC.h"

#include <string.h>

#define kOutControl     0x110
#define kInControl      0x114
#define kOut0           0x800
#define kOut1           0x808
#define kIn0            0x830
#define kIn1            0x838
#define kFull           (1u << 16)
#define kEmpty          (1u << 17)

enum { kHello = 1, kHelloReply = 2, kStartEP = 5, kSetIOPPower = 6, kIOPPowerAck = 7, kEPMap = 8, kSetAPPower = 0xb };
#define kPowerQuiesced  0x10u
#define kPowerOn        0x20u
#define kPowerInit      0x220u

#define kSMCEndpoint    0x20
enum { kReadKey = 0x10, kWriteKey = 0x11, kInitialize = 0x17, kNotification = 0x18, kReadWriteKey = 0x20 };
#define kGPIOOutput     (1u << 24)

#define TYPE(m)         (((m) >> 52) & 0xff)

static uint32_t
gpioKey(uint8_t number)
{
    static const char hex[] = "0123456789abcdef";

    return ((uint32_t)'g' << 24) | ((uint32_t)'P' << 16) | ((uint32_t)hex[number >> 4] << 8) | (uint32_t)hex[number & 15];
}

bool
PDAppleSMC::send(uint8_t endpoint, uint64_t message)
{
    for (int i = 0; fBus->mbox32(kOutControl) & kFull; i++) {
        if (i > 5000) {
            fBus->log("the mailbox stays full", 0);
            fFailed = true;
            return false;
        }
        fBus->delayUS(100);
    }
    fBus->mboxWrite64(kOut0, message);
    fBus->mboxWrite64(kOut1, endpoint);
    return true;
}

void
PDAppleSMC::receive(uint8_t endpoint, uint64_t message)
{
    uint32_t type = (uint32_t)TYPE(message);

    switch (endpoint) {
    case 0:
        if (type == kHello) {
            uint32_t low = message & 0xffff, high = (message >> 16) & 0xffff, want = high < 12 ? high : 12;

            if (low > 12 || high < 11) {
                fBus->log("unsupported firmware protocol", message);
                fFailed = true;
                return;
            }
            management(kHelloReply, want | (want << 16));
        } else if (type == kEPMap) {
            uint32_t base = (message >> 32) & 7;
            bool last = (message >> 51) & 1;

            if (base == 0) {
                fEndpoints = (uint32_t)message;
            }
            management(kEPMap, ((uint64_t)base << 32) | (last ? 1ULL << 51 : 1));
            for (uint32_t ep = 1; last && ep <= 8; ep++) {
                if ((fEndpoints & (1u << ep)) && ep != 5 && ep != 6) {
                    management(kStartEP, ((uint64_t)ep << 32) | 2);
                }
            }
            fMapped = fMapped || last;
        } else if (type == kIOPPowerAck) {
            fIOPState = message & 0xffff;
            fIOPAck = true;
        } else if (type == kSetAPPower) {
            fAPState = message & 0xffff;
            fAPAck = true;
        }
        break;
    case 1:
        /* the SMC's buffers are in its own SRAM: naming them needs no answer */
        if (!fCrashBuffer) {
            fCrashBuffer = true;
        } else {
            fBus->log("the SMC firmware crashed", message);
            fFailed = true;
        }
        break;
    case 2:
        if (type == 5) {
            send(endpoint, message);
        }
        break;
    case 4:
    case 7:
        if (type == 8 || type == 0xc) {
            send(endpoint, message);
        }
        break;
    case 8:
        if ((message >> 56) == 2) {
            send(endpoint, message);
        }
        break;
    case kSMCEndpoint:
        if (!fReady) {
            /* the answer to kInitialize: where the shared memory is */
            if (message < kPDSMCSRAMPhys || message > kPDSMCSRAMPhys + kPDSMCSRAMSize - 0x1000 || (message & 3)) {
                fBus->log("shared memory outside the SRAM", message);
                fFailed = true;
                return;
            }
            fShared = (uint32_t)(message - kPDSMCSRAMPhys);
            fReady = true;
        } else if ((message & 0xff) != kNotification) {
            fReply = message;
            fReplied = true;
        }
        break;
    default:
        break;
    }
}

bool
PDAppleSMC::drain(void)
{
    bool any = false;

    for (int n = 0; n < 64 && !fFailed && !(fBus->mbox32(kInControl) & kEmpty); n++) {
        uint64_t message = fBus->mbox64(kIn0);

        receive((uint8_t)fBus->mbox64(kIn1), message);
        any = true;
    }
    return any;
}

bool
PDAppleSMC::wait(const bool *flag, uint32_t ms)
{
    for (uint32_t i = 0; i <= ms && !*flag && !fFailed; i++) {
        if (!drain()) {
            fBus->delayUS(1000);
        }
    }
    return *flag && !fFailed;
}

bool
PDAppleSMC::pump(void)
{
    if (fOpen) {
        drain();
    }
    return fOpen && !fFailed;
}

bool
PDAppleSMC::open(PDSMCBus *bus)
{
    memset((void *)this, 0, sizeof(*this));
    fBus = bus;
    /* its CPU always runs; the boot stages leave the firmware at rest */
    management(kSetIOPPower, kPowerInit);
    if (!wait(&fMapped, 2000) || !wait(&fIOPAck, 1000)) {
        fBus->log("the SMC does not wake", fIOPState);
        return false;
    }
    fOpen = true;
    management(kSetAPPower, kPowerOn);
    if (!wait(&fAPAck, 1000)) {
        fBus->log("no power acknowledgement", fAPState);
        return false;
    }
    management(kStartEP, ((uint64_t)kSMCEndpoint << 32) | 2);
    send(kSMCEndpoint, kInitialize);
    if (!wait(&fReady, 1000)) {
        fBus->log("the SMC's key interface does not start", 0);
        return false;
    }
    return true;
}

bool
PDAppleSMC::command(uint8_t type, uint32_t key, uint32_t size, uint32_t writeSize)
{
    fID = (fID + 1) & 15;
    fReplied = false;
    if (!fReady || fFailed || !send(kSMCEndpoint, ((uint64_t)key << 32) | ((uint64_t)writeSize << 24) |
        (size << 16) | (fID << 12) | type) || !wait(&fReplied, 500)) {
        fBus->log("a key request got no answer", key);
        return false;
    }
    if (((fReply >> 12) & 15) != fID || (fReply & 0xff) != 0) {
        if (!fQuiet) {
            fBus->log("a key request was refused", fReply);
        }
        return false;
    }
    fReplyData = (uint32_t)(fReply >> 32);
    return true;
}

bool
PDAppleSMC::setGPIO(uint8_t number, bool high)
{
    if (!fReady) {
        return false;
    }
    fBus->sramWrite32(fShared, kGPIOOutput | (high ? 1 : 0));
    return command(kWriteKey, gpioKey(number), 4, 0);
}

bool
PDAppleSMC::getGPIO(uint8_t number, bool *high)
{
    if (!fReady) {
        return false;
    }
    fBus->sramWrite32(fShared, kGPIOOutput);
    if (!command(kReadWriteKey, gpioKey(number), 4, 4)) {
        return false;
    }
    *high = fReplyData != 0;
    return true;
}

bool
PDAppleSMC::setPower(const char what[4])
{
    const uint32_t key = ((uint32_t)'M' << 24) | ((uint32_t)'B' << 16) | ((uint32_t)'S' << 8) | (uint32_t)'E';

    if (!fReady) {
        return false;
    }
    fBus->sramWrite32(fShared, ((uint32_t)(uint8_t)what[0] << 24) | ((uint32_t)(uint8_t)what[1] << 16) |
        ((uint32_t)(uint8_t)what[2] << 8) | (uint8_t)what[3]);
    return command(kWriteKey, key, 4, 0);
}

bool
PDAppleSMC::readKey(const char key[4], uint32_t size, uint32_t *value)
{
    uint32_t code = ((uint32_t)(uint8_t)key[0] << 24) | ((uint32_t)(uint8_t)key[1] << 16) |
        ((uint32_t)(uint8_t)key[2] << 8) | (uint8_t)key[3];

    if (!fReady || size == 0 || size > 4) {
        return false;
    }
    /* which keys there are differs between firmware versions, so a refusal is no news */
    fQuiet = true;
    bool ok = command(kReadKey, code, size, 0);
    fQuiet = false;
    if (!ok) {
        return false;
    }
    *value = size == 4 ? fReplyData : fReplyData & ((1u << (size * 8)) - 1);
    return true;
}

/* back to the state the boot stages left it in; GPIOs keep their level */
void
PDAppleSMC::close(void)
{
    if (!fOpen || fFailed) {
        return;
    }
    fOpen = fReady = false;
    fAPAck = false;
    management(kSetAPPower, kPowerQuiesced);
    if (!wait(&fAPAck, 1000)) {
        return;
    }
    fIOPAck = false;
    management(kSetIOPPower, kPowerQuiesced);
    if (!wait(&fIOPAck, 1000)) {
        fBus->log("the SMC does not go back to rest", fIOPState);
    }
}
