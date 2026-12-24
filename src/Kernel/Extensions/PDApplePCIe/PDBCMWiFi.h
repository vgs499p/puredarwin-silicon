// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * A Wi-Fi station on PDBCMRings: radio rules and start, scanning, joining an open or WPA2 network
 * (the firmware does the key handshake) and leaving it. The caller lets in one thread at a time.
 * tools/j713/test_wifi.cpp runs it against a model of the firmware.
 */
#ifndef PD_BCM_WIFI_H
#define PD_BCM_WIFI_H

#include "PDBCMRings.h"

struct PDWiFiNetwork {
    uint8_t bssid[6], ssid[32], ssidLength, channel;
    uint16_t chanspec, beacon, capability;
    int16_t rssi;
    uint8_t security, rateCount;
    uint8_t rates[16];          /* 500 kb/s */
    bool tkipGroup, pskOffered, seen;
};

enum { kPDSecurityOpen, kPDSecurityWEP, kPDSecurityWPA, kPDSecurityWPA2 };

class PDBCMWiFi : public PDBCMReceiver {
public:
    enum State { kIdle, kSearching, kAuthenticating, kAssociated, kRunning };     /* apple80211's */
    enum { kMaxNetworks = 96 };

    void init(PDAPCIeBus *bus, PDBCMRings *rings);
    /* a frame from the network, an Ethernet one */
    void (*input)(void *owner, const uint8_t *frame, uint32_t length);
    void *owner;

    /* after PDBCMRings::start() */
    bool start(const PDWLANFirmware &firmware);
    bool setPower(bool on);
    bool power(void) const { return fPower; }
    /* call every few milliseconds, with how many it has been */
    void poll(uint32_t elapsed);

    bool scan(const uint8_t *ssid, uint32_t length);
    bool scanning(void) const { return fScanning; }
    uint32_t networkCount(void) const { return fNetworkCount; }
    const PDWiFiNetwork *network(uint32_t i) const { return i < fNetworkCount ? &fNetworks[i] : nullptr; }

    /* bssid may be zero for any; key is the 32-byte WPA2 key, null for an open network */
    bool join(const uint8_t *ssid, uint32_t length, const uint8_t bssid[6], const uint8_t *key);
    bool leave(void);
    /* running only once packets can be sent */
    State state(void) const;
    const PDWiFiNetwork *joined(void) const { return state() == kRunning ? &fJoined : nullptr; }
    int signal(void);

    uint8_t address[6];
    char version[128];

    void event(const uint8_t *packet, uint32_t length) override;
    void received(const uint8_t *frame, uint32_t length) override;

private:
    PDAPCIeBus *fBus;
    PDBCMRings *fRings;
    PDWiFiNetwork fNetworks[kMaxNetworks], fJoined;
    uint32_t fNetworkCount, fScanVersion, fJoinVersion, fScanTime;
    bool fPower, fScanning, fWithKey, fAssociated, fKeyed;
    bool fScanShapeShown, fScanRefusalShown;    /* each is logged once */
    State fState;

    bool check(const char *what, int result);
    bool load(const char *name, const char *status, const PDBlob &blob);
    bool configure(void);
    bool chooseEvents(void);
    void scanResult(const uint8_t *data, uint32_t length);
    void scanEnded(void);
    void linkUp(void);
    void linkDown(void);
};

#endif
