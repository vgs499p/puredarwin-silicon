// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * The MacBook Air's Wi-Fi as a network interface: wifiutil, the Wi-Fi menu and Settings talk to it
 * through IO80211Family's requests. Its firmware speaks 802.11 itself, so net80211 is not involved.
 */
#ifndef PD_APPLE_WIFI_H
#define PD_APPLE_WIFI_H

#include "PDAPCIeDART.h"
#include "PDBCMWiFi.h"
#include "IO80211Controller.h"

class PDAppleWiFi : public IO80211Controller
{
    OSDeclareDefaultStructors(PDAppleWiFi)

public:
    bool initWithChip(PDAPCIeBus *bus, PDBCMChip *chip, PDBCMRings *rings, PDAPCIeDART *dart, UInt8 *memory);
    bool startRadio(const PDWLANFirmware &firmware);
    /* the thread that empties the chip's rings; does not return */
    void run(void);

    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;
    IOReturn enable(IONetworkInterface *interface) APPLE_KEXT_OVERRIDE;
    IOReturn disable(IONetworkInterface *interface) APPLE_KEXT_OVERRIDE;
    UInt32 outputPacket(mbuf_t m, void *param) APPLE_KEXT_OVERRIDE;
    IOReturn getHardwareAddress(IOEthernetAddress *address) APPLE_KEXT_OVERRIDE;
    SInt32 apple80211Request(bool set, int type, int value, void *data, uint32_t *length) APPLE_KEXT_OVERRIDE;

private:
    PDAPCIeBus *fBus;
    PDBCMChip *fChip;
    PDBCMRings *fRings;
    PDAPCIeDART *fDART;
    UInt8 *fMemory;
    PDBCMWiFi fWiFi;
    IOLock *fLock;              /* around fWiFi and fRings */
    mbuf_t fFirst, fLast;       /* received, on their way up */
    UInt32 fReceived;

    static void input(void *owner, const uint8_t *frame, uint32_t length);
    SInt32 set(int type, void *data, uint32_t *length);
    SInt32 get(int type, int value, void *data, uint32_t *length);
    SInt32 scanResult(int index, struct apple80211_scan_result *out);
    static uint32_t channelFlags(const PDWiFiNetwork *n);
};

#endif
