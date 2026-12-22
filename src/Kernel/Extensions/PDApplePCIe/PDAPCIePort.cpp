// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * Registers and ordering follow m1n1's pcie.c and Linux's pcie-apple.c and pinctrl-apple-gpio.c;
 * the pins, delays and BAR addresses were checked against macOS's own device tree on a J713.
 */
#include "PDAPCIePort.h"

/* PMGR words, actual power state in [7:4] */
static const uint16_t kPowerStates[] = { 0x4d0, 0x4d8, 0x540, 0x548, 0x550 };   /* apcie gp, sys_gp, st, sys_st, phy_sw */
#define kPSActual(v)        (((v) >> 4) & 0xf)

/* port */
#define kLTSSMControl       0x080
#define kLTSSMStart         (1u << 0)
#define kLinkStatus         0x208
#define kLinkUp             (1u << 0)
#define kAppClock           0x800
#define kAppClockEnable     (1u << 0)
#define kAppClockGateOff    (1u << 8)
#define kPortStatus         0x804
#define kPortReady          (1u << 0)
#define kPortPERST          0x82c
#define kPortPERSTOff       (1u << 0)

/* the port's PHY: two reference clock requests, each with its acknowledgement two bits up */
#define kLaneConfig         0x000
#define kClockRequest0      (1u << 0)
#define kClockRequest1      (1u << 1)
#define kClockEnable        (3u << 9)
#define kClockAutoGate      (3u << 30)

/* AP GPIO: one word a pin, data [0], mode [3:1] (1 is output), peripheral [6:5] */
#define kPERSTPin           163
#define kPinFields          0x6fu
#define kPinOutput          (1u << 1)

/* config space */
#define kPCICommand         0x04
#define kPCICommandMemory   (1u << 1)
#define kPCICommandMaster   (1u << 2)
#define kPCIStatusBits      0xffff0000u     /* write 1 to clear, so write 0 */
#define kPCIBAR0            0x10
#define kPCIBAR2            0x18
#define kPCIBusNumbers      0x18
#define kPCIMemoryWindow    0x20
#define kPCISubsystem       0x2c
#define kRootLinkControl    0x80            /* PCIe capability 0x70, link control and status */
#define kBroadcom           0x14e4
#define kApple              0x106b
#define kBackplaneWindow    0x80            /* Broadcom: what BAR0 shows */
#define kChipCommon         0x18000000u     /* its first word is the chip's identity */

uint32_t
PDAPCIePort::config(uint32_t bus, uint32_t function, uint32_t offset)
{
    return fBus->read32(PDAPCIeBus::kConfig, (bus << 20) | (function << 12) | offset);
}

void
PDAPCIePort::setConfig(uint32_t bus, uint32_t function, uint32_t offset, uint32_t value)
{
    fBus->write32(PDAPCIeBus::kConfig, (bus << 20) | (function << 12) | offset, value);
}

bool
PDAPCIePort::poll(Region region, uint32_t offset, uint32_t mask, uint32_t value, uint32_t ms)
{
    for (uint32_t i = 0; i <= ms * 10; i++) {
        if ((fBus->read32(region, offset) & mask) == value) {
            return true;
        }
        fBus->delayUS(100);
    }
    return false;
}

void
PDAPCIePort::setBits(Region region, uint32_t offset, uint32_t bits)
{
    fBus->write32(region, offset, fBus->read32(region, offset) | bits);
}

bool
PDAPCIePort::startClock(void)
{
    static const uint32_t requests[] = { kClockRequest0, kClockRequest1 };

    for (uint32_t request : requests) {
        setBits(PDAPCIeBus::kPHY, kLaneConfig, request);
        if (!poll(PDAPCIeBus::kPHY, kLaneConfig, request << 2, request << 2, 50)) {
            fBus->log("no reference clock, lane", fBus->read32(PDAPCIeBus::kPHY, kLaneConfig));
            return false;
        }
    }
    setBits(PDAPCIeBus::kPHY, kLaneConfig, kClockEnable);
    return true;
}

/* active low */
void
PDAPCIePort::setPERST(bool asserted)
{
    uint32_t pin = fBus->read32(PDAPCIeBus::kGPIO, 4 * kPERSTPin);

    fBus->write32(PDAPCIeBus::kGPIO, 4 * kPERSTPin, (pin & ~kPinFields) | kPinOutput | (asserted ? 0 : 1));
}

bool
PDAPCIePort::linkUp(void)
{
    bool wasOn = false;

    /* the port's registers fault without power, and power alone would not bring m1n1's setup back */
    for (uint32_t i = 0; i < sizeof(kPowerStates) / sizeof(kPowerStates[0]); i++) {
        uint32_t state = fBus->read32(PDAPCIeBus::kPMGR, kPowerStates[i]);

        if (kPSActual(state) != 0xf) {
            fBus->log("the controller is not powered, state", state);
            return false;
        }
    }
    if (fBus->read32(PDAPCIeBus::kPort, kLinkStatus) & kLinkUp) {
        fBus->log("the link was already up", 1);
        return true;
    }

    setBits(PDAPCIeBus::kPort, kAppClock, kAppClockEnable);
    setPERST(true);
    if (!fBus->chipPower(&wasOn)) {
        fBus->log("cannot switch the chip on", 0);
        return false;
    }
    fBus->delayUS(wasOn ? 1000 : 100000);       /* the supply settles */
    if (!startClock()) {
        return false;
    }
    fBus->delayUS(200);         /* the clock runs 100 us or more before reset ends */
    setBits(PDAPCIeBus::kPort, kPortPERST, kPortPERSTOff);
    setPERST(false);
    fBus->delayUS(100000);
    if (!poll(PDAPCIeBus::kPort, kPortStatus, kPortReady, kPortReady, 250)) {
        fBus->log("the port does not get ready, status", fBus->read32(PDAPCIeBus::kPort, kPortStatus));
        return false;
    }
    setBits(PDAPCIeBus::kPHY, kLaneConfig, kClockAutoGate);
    fBus->write32(PDAPCIeBus::kPort, kAppClock, fBus->read32(PDAPCIeBus::kPort, kAppClock) & ~kAppClockGateOff);
    fBus->write32(PDAPCIeBus::kPort, kLTSSMControl, kLTSSMStart);
    if (!poll(PDAPCIeBus::kPort, kLinkStatus, kLinkUp, kLinkUp, 500)) {
        fBus->log("no link, status", fBus->read32(PDAPCIeBus::kPort, kLinkStatus));
        return false;
    }
    fBus->delayUS(100000);      /* a device may refuse config reads this long after its link is up */
    return true;
}

bool
PDAPCIePort::identify(PDWLANIdentity *id)
{
    uint32_t root = config(0, 0, 0), ids = 0xffffffff, command, chip;

    if ((root & 0xffff) != kApple) {
        fBus->log("not Apple's root port", root);
        return false;
    }
    /* bus 1 behind the bridge, and memory 0x81000000 to 0x820fffff */
    setConfig(0, 0, kPCIBusNumbers, (config(0, 0, kPCIBusNumbers) & 0xff000000) | 0x010100);
    setConfig(0, 0, kPCIMemoryWindow, 0x82008100);
    command = config(0, 0, kPCICommand) & ~kPCIStatusBits;
    setConfig(0, 0, kPCICommand, (command & ~kPCICommandMaster) | kPCICommandMemory);

    for (uint32_t i = 0; i < 100; i++) {
        ids = config(1, 0, 0);
        if (ids != 0xffffffff && (ids & 0xffff) != 0x0001) {    /* 0001 asks for a retry */
            break;
        }
        fBus->delayUS(10000);
    }
    if ((ids & 0xffff) != kBroadcom) {
        fBus->log("no Broadcom chip on the link", ids);
        return false;
    }
    id->vendor = ids & 0xffff;
    id->device = ids >> 16;
    id->revision = config(1, 0, 8) & 0xff;
    id->subsystem = config(1, 0, kPCISubsystem) >> 16;
    id->bluetooth = config(1, 1, 0);
    id->linkSpeed = (config(0, 0, kRootLinkControl) >> 16) & 0xf;
    id->linkWidth = (config(0, 0, kRootLinkControl) >> 20) & 0x3f;

    setConfig(1, 0, kPCIBAR0, kPDWLANBAR0);
    setConfig(1, 0, kPCIBAR0 + 4, 0);
    setConfig(1, 0, kPCIBAR2, kPDWLANBAR2);
    setConfig(1, 0, kPCIBAR2 + 4, 0);
    if ((config(1, 0, kPCIBAR0) & ~0xfu) != kPDWLANBAR0) {
        fBus->log("the chip does not take its address", config(1, 0, kPCIBAR0));
        return false;
    }
    command = config(1, 0, kPCICommand) & ~kPCIStatusBits;
    setConfig(1, 0, kPCICommand, (command & ~kPCICommandMaster) | kPCICommandMemory);
    setConfig(1, 0, kBackplaneWindow, kChipCommon);
    if (config(1, 0, kBackplaneWindow) != kChipCommon) {
        fBus->log("the chip's window does not move", config(1, 0, kBackplaneWindow));
        return false;
    }
    chip = fBus->read32(PDAPCIeBus::kChip, 0);
    if (chip == 0xffffffff || chip == 0) {
        fBus->log("the chip does not answer", chip);
        return false;
    }
    id->chip = chip & 0xffff;
    id->chipRevision = (chip >> 16) & 0xf;
    return true;
}
