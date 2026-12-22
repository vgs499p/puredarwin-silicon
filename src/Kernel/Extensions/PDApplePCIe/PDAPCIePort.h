// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * Port 0 of the t8132 PCIe controller, the one the MacBook Air's Wi-Fi and Bluetooth chip is on:
 * power the chip, bring its link up and identify it. m1n1 has already set up the controller and
 * its PHY. No DMA here: bus mastering stays off. tools/j713/test_pcie.cpp runs it against a model.
 */
#ifndef PD_APCIE_PORT_H
#define PD_APCIE_PORT_H

#include <stdint.h>

#define kPDAPCIeConfigPhys  0x1cb0000000ULL     /* ECAM, 1 MB a bus */
#define kPDAPCIeConfigSize  0x200000            /* buses 0 and 1 */
#define kPDAPCIePortPhys    0x490028000ULL
#define kPDAPCIePortSize    0x4000
#define kPDAPCIeDARTPhys    0x490000000ULL
#define kPDAPCIeDARTSize    0x4000
#define kPDAPCIePHYPhys     0x497020000ULL
#define kPDAPCIePHYSize     0x4000
#define kPDAPCIePMGRPhys    0x380700000ULL
#define kPDAPCIePMGRSize    0x4000
#define kPDAPCIeGPIOPhys    0x39a000000ULL
#define kPDAPCIeGPIOSize    0x4000
/* PCI 0x80000000 is CPU 0xb80000000. The chip's BARs go where macOS puts them */
#define kPDWLANBAR0         0x82000000U         /* 64 KB, a window on its backplane */
#define kPDWLANBAR2         0x81000000U         /* 16 MB, its memory */
#define kPDAPCIeChipPhys    (0xb80000000ULL + (kPDWLANBAR0 - 0x80000000U))
#define kPDAPCIeChipSize    0x4000
#define kPDAPCIeChipRAMPhys (0xb80000000ULL + (kPDWLANBAR2 - 0x80000000U))
#define kPDAPCIeChipRAMSize 0x1000000

class PDAPCIeBus {
public:
    enum Region { kConfig, kPort, kPHY, kPMGR, kGPIO, kChip, kChipRAM, kDART };

    virtual uint32_t read32(Region region, uint32_t offset) = 0;
    virtual void write32(Region region, uint32_t offset, uint32_t value) = 0;
    virtual void delayUS(uint32_t us) = 0;
    /* the chip's power switch, a GPIO of the SMC */
    virtual bool chipPower(bool *wasOn) = 0;
    virtual void log(const char *what, uint32_t value) = 0;

protected:
    ~PDAPCIeBus() {}
};

struct PDWLANIdentity {
    uint16_t vendor, device, subsystem, chip;
    uint8_t revision, chipRevision, linkSpeed, linkWidth;
    uint32_t bluetooth;     /* function 1: device << 16 | vendor */
};

class PDAPCIePort {
public:
    void init(PDAPCIeBus *bus) { fBus = bus; }
    bool linkUp(void);
    bool identify(PDWLANIdentity *id);

private:
    typedef PDAPCIeBus::Region Region;
    PDAPCIeBus *fBus;

    bool poll(Region region, uint32_t offset, uint32_t mask, uint32_t value, uint32_t ms);
    void setBits(Region region, uint32_t offset, uint32_t bits);
    bool startClock(void);
    void setPERST(bool asserted);
    uint32_t config(uint32_t bus, uint32_t function, uint32_t offset);
    void setConfig(uint32_t bus, uint32_t function, uint32_t offset, uint32_t value);
};

#endif
