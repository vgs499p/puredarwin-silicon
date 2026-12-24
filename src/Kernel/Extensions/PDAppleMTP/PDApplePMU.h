// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * The two things needed from the M4 MacBook Air's power chip (ADT nub-spmi0/pmu-main): the clock that runs
 * while the Mac is off, and the flag that makes it stay off. It hangs off an SPMI bus whose controller has a
 * status, a command and a reply register; the addresses are the ones this Mac's own device tree names.
 *
 * The clock is macOS's: a counter at 32768 Hz (info-rtc, kept as twice the count) that nothing sets, and what to
 * add to it for UTC (info-rtc_scrpad). Both are only read, so macOS keeps its time.
 * tools/j713/test_pmu.cpp runs it against a model.
 */
#ifndef PD_APPLE_PMU_H
#define PD_APPLE_PMU_H

#include <stdint.h>

#define kPDPMUBusPhys       0x388714000ULL
#define kPDPMUBusSize       0x4000
#define kPDPMUPowerPhys     0x388280000ULL      /* pmgr_mini, which powers the bus */
#define kPDPMUPowerSize     0x4000
#define kPDPMUPowerOffset   0x58
#define kPDPMUPowerOn       0xf0u               /* the state it is in; 0xf is the one asked for */

#define kPDPMUAddress       0xe
#define kPDPMUClock         0x2002              /* 6 bytes */
#define kPDPMUClockOffset   0x2100              /* 6 bytes */
#define kPDPMUBootStage     0xf801
#define kPDPMUShutdown      0xf80f
#define kPDPMUShutdownStay  0x08

class PDPMUBus {
public:
    virtual uint32_t read32(uint32_t offset) = 0;
    virtual void write32(uint32_t offset, uint32_t value) = 0;
    virtual void delayUS(uint32_t us) = 0;

protected:
    ~PDPMUBus() {}
};

class PDApplePMU {
public:
    explicit PDApplePMU(PDPMUBus *bus) : fBus(bus) {}

    /* seconds since 1970, false when the chip does not answer or says something no clock would */
    bool readClock(uint64_t *seconds)
    {
        const uint64_t mask = (1ULL << 48) - 1;
        uint64_t offset, first, second;

        for (int i = 0; i < 4; i++) {
            /* the counter runs on while its bytes are read */
            if (!read48(kPDPMUClockOffset, &offset) || !read48(kPDPMUClock, &first) || !read48(kPDPMUClock, &second)) {
                continue;
            }
            if (((second - first) & mask) > 65536) {
                continue;
            }
            /* half ticks: macOS logs 122133b6ccc for the bytes 98 d9 76 26 44 02 */
            second >>= 1;
            *seconds = ((second + offset) & mask) >> 15;
            /* 2026 to 2100: a power chip that lost its battery starts from nothing */
            return *seconds >= 1767225600ULL && *seconds < 4102444800ULL;
        }
        return false;
    }

    /* what the next loss of power means: the Mac stays off instead of starting again */
    bool stayOff(void)
    {
        uint8_t flag = 0, stage = 0;

        return write(kPDPMUBootStage, &stage, 1) && read(kPDPMUShutdown, &flag, 1) &&
            (flag |= kPDPMUShutdownStay, write(kPDPMUShutdown, &flag, 1)) &&
            read(kPDPMUShutdown, &flag, 1) && (flag & kPDPMUShutdownStay) != 0;
    }

private:
    enum { kStatus = 0x00, kCommand = 0x04, kReply = 0x08 };
    enum { kReplyEmpty = 1u << 24, kCommandsSent = 1u << 8, kAcknowledged = 1u << 15 };
    enum { kWriteLong = 0x30, kReadLong = 0x38 };

    PDPMUBus *fBus;

    bool waitFor(uint32_t bit, bool set)
    {
        for (int i = 0; i < 1000; i++) {
            if (((fBus->read32(kStatus) & bit) != 0) == set) {
                return true;
            }
            fBus->delayUS(10);
        }
        return false;
    }

    /* up to 8 bytes from or to a register of the chip */
    bool transfer(uint8_t opcode, uint16_t address, const uint8_t *in, uint8_t *out, uint32_t size)
    {
        uint32_t reply;

        opcode |= (uint8_t)(size - 1);
        if (!waitFor(kCommandsSent, true)) {
            return false;
        }
        for (int i = 0; i < 64 && !(fBus->read32(kStatus) & kReplyEmpty); i++) {
            (void)fBus->read32(kReply);         /* left from before us */
        }
        fBus->write32(kCommand, ((uint32_t)address << 16) | kAcknowledged | (kPDPMUAddress << 8) | opcode);
        for (uint32_t at = 0; in != 0 && at < size; at += 4) {
            uint32_t word = 0;

            for (uint32_t b = at; b < size && b < at + 4; b++) {
                word |= (uint32_t)in[b] << ((b - at) * 8);
            }
            fBus->write32(kCommand, word);
        }
        if (!waitFor(kReplyEmpty, false)) {
            return false;
        }
        reply = fBus->read32(kReply);
        if ((reply & 0x7fff) != (((uint32_t)kPDPMUAddress << 8) | opcode)) {
            return false;
        }
        for (uint32_t at = 0; out != 0 && at < size; at += 4) {
            uint32_t word;

            if (!waitFor(kReplyEmpty, false)) {
                return false;
            }
            word = fBus->read32(kReply);
            for (uint32_t b = at; b < size && b < at + 4; b++) {
                out[b] = (uint8_t)(word >> ((b - at) * 8));
            }
        }
        /* one bit a byte that arrived whole, or that the write was taken */
        return out != 0 ? (reply >> 16) == (1u << size) - 1 : (reply & kAcknowledged) != 0;
    }

    bool read(uint16_t address, uint8_t *to, uint32_t size) { return transfer(kReadLong, address, 0, to, size); }
    bool write(uint16_t address, const uint8_t *from, uint32_t size)
    {
        return transfer(kWriteLong, address, from, 0, size);
    }
    bool read48(uint16_t address, uint64_t *value)
    {
        uint8_t bytes[6];

        if (!read(address, bytes, 6)) {
            return false;
        }
        *value = 0;
        for (int i = 5; i >= 0; i--) {
            *value = *value << 8 | bytes[i];
        }
        return true;
    }
};

#endif
