// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * Register and command layout from Linux's drivers/spmi/spmi-apple-controller.c and
 * drivers/usb/typec/tipd/{core,spmi}.c. Polled: the controllers' interrupts are not used.
 */
#include "PDTypeC.h"

/* SPMI controller */
#define kStatus             0x00
#define kStatusRxEmpty      (1u << 24)
#define kCommand            0x04
#define kCommandActive      (1u << 15)
#define kReply              0x08
#define kReplyAck           (1u << 15)
#define kFifoWords          64

#define kOpExtWrite         0x00
#define kOpWakeup           0x13
#define kOpExtRead          0x20
#define kOpZeroWrite        0x80

/* the controller's registers are reached by selecting one, then through these windows */
#define kWindowSelect       0x00
#define kWindowRead         0x20
#define kWindowWrite        0xa0
#define kSelectBusy         0x80

#define kRegVendor          0x00
#define kRegCommand         0x08
#define kRegData            0x09
#define kRegStatus          0x1a
#define kRegSystemPower     0x20
#define kSystemPowerS0      0
#define kCommandRejected    0x444d4321u         /* "!CMD" */
#define kTaskTimeout        1
#define kTaskRejected       3

bool
PDTypeC::transfer(uint8_t opcode, uint16_t extra, const uint8_t *out, uint32_t outLength,
    uint8_t *in, uint32_t inLength)
{
    uint32_t reply = 0;
    bool answered = false;

    /* anything left from an earlier command would be taken for this one's answer */
    for (uint32_t i = 0; !(fBus->read32(kStatus) & kStatusRxEmpty); i++) {
        if (i == kFifoWords) {
            fBus->log("SPMI replies never drain", 0);
            return false;
        }
        (void)fBus->read32(kReply);
    }
    fBus->write32(kCommand, opcode | ((uint32_t)fAddress << 8) | kCommandActive | ((uint32_t)extra << 16));
    for (uint32_t i = 0; i < outLength; i += 4) {
        uint32_t word = 0;

        for (uint32_t b = 0; b < 4 && i + b < outLength; b++) {
            word |= (uint32_t)out[i + b] << (8 * b);
        }
        fBus->write32(kCommand, word);
    }
    for (uint32_t ms = 0; ms < 50 && !answered; ms++) {
        answered = !(fBus->read32(kStatus) & kStatusRxEmpty);
        if (!answered) {
            fBus->delayMS(1);
        }
    }
    if (!answered) {
        fBus->log("SPMI command got no reply", opcode);
        return false;
    }
    reply = fBus->read32(kReply);
    if ((reply & 0xff) != opcode || ((reply >> 8) & 0x7f) != fAddress) {
        fBus->log("SPMI reply is for something else", reply);
        return false;
    }
    for (uint32_t i = 0; i < inLength; i += 4) {
        if (fBus->read32(kStatus) & kStatusRxEmpty) {
            fBus->log("SPMI reply is short", reply);
            return false;
        }
        uint32_t word = fBus->read32(kReply);

        for (uint32_t b = 0; b < 4 && i + b < inLength; b++) {
            in[i + b] = (uint8_t)(word >> (8 * b));
        }
    }
    /* a read reports each byte's parity, a write only that it was taken */
    if (inLength != 0 ? (reply >> 16) != (1u << inLength) - 1 : !(reply & kReplyAck)) {
        fBus->log("SPMI command failed", reply);
        return false;
    }
    return true;
}

bool
PDTypeC::select(uint8_t reg)
{
    if (!transfer(kOpZeroWrite | reg, (uint16_t)(reg << 8), 0, 0, 0, 0)) {
        return false;
    }
    for (uint32_t ms = 0; ms < 100; ms++) {
        uint8_t now;

        if (!transfer(kOpExtRead, kWindowSelect, 0, 0, &now, 1)) {
            return false;
        }
        if (now == reg) {
            return true;
        }
        if (now != (reg | kSelectBusy)) {
            fBus->log("wrong register selected", now);
            return false;
        }
        fBus->delayMS(1);
    }
    fBus->log("register selection timed out", reg);
    return false;
}

/* length is at most 16, one SPMI transfer */
bool
PDTypeC::readReg(uint8_t reg, uint8_t *data, uint32_t length)
{
    return select(reg) && transfer((uint8_t)(kOpExtRead | (length - 1)), kWindowRead, 0, 0, data, length);
}

bool
PDTypeC::writeReg(uint8_t reg, const uint8_t *data, uint32_t length)
{
    return select(reg) && transfer((uint8_t)(kOpExtWrite | (length - 1)), kWindowWrite, data, length, 0, 0);
}

static uint32_t
le32(const uint8_t *b)
{
    return b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

bool
PDTypeC::commandDone(uint32_t ms)
{
    uint8_t b[4];

    for (uint32_t i = 0; i <= ms; i += 5) {
        if (!readReg(kRegCommand, b, 4)) {
            return false;
        }
        if (le32(b) == 0) {
            return true;
        }
        if (le32(b) == kCommandRejected) {
            fBus->log("controller does not know the command", 0);
            return false;
        }
        fBus->delayMS(5);
    }
    fBus->log("controller stays busy", le32(b));
    return false;
}

bool
PDTypeC::open(PDTypeCBus *bus, uint8_t address)
{
    static const uint8_t setPower[4] = { 'S', 'S', 'P', 'S' };
    static const uint8_t on = kSystemPowerS0;
    uint8_t b[4], state, result;

    fBus = bus;
    fAddress = address;
    if (!transfer(kOpWakeup, 0, 0, 0, 0, 0)) {
        return false;
    }
    fBus->delayMS(10);
    if (!readReg(kRegVendor, b, 4) || le32(b) == 0 || le32(b) == 0xffffffff) {
        fBus->log("controller has no vendor id", 0);
        return false;
    }
    if (!readReg(kRegSystemPower, &state, 1)) {
        return false;
    }
    fBus->log("system power state", state);
    if (state == kSystemPowerS0) {
        return true;
    }
    if (!commandDone(0) || !writeReg(kRegData, &on, 1) || !writeReg(kRegCommand, setPower, 4) ||
        !commandDone(1000) || !readReg(kRegData, &result, 1)) {
        return false;
    }
    if (result == kTaskTimeout || result == kTaskRejected || !readReg(kRegSystemPower, &state, 1) ||
        state != kSystemPowerS0) {
        fBus->log("controller refused the system-on state", result);
        return false;
    }
    fBus->log("now in the system-on state", state);
    return true;
}

bool
PDTypeC::status(uint32_t *value)
{
    uint8_t b[4];

    if (!readReg(kRegStatus, b, 4)) {
        return false;
    }
    *value = le32(b);
    return true;
}
